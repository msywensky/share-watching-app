// SPDX-License-Identifier: Apache-2.0
// SWA tests: market data, calendars and instrument master. Synthetic fixtures only (P21).
#include "test_support.hpp"


TEST_CASE("the instrument master resolves tickers and creates options from OCC symbols", "[market][master]") {
    TempStores s;
    market::InstrumentMaster master(*s.market);
    Instrument a;
    a.code = "BRK.B";
    a.name = "Synthetic Holdings Class B (synthetic test)";
    a.primary_exchange = "NYSE";
    const auto brk = master.ensure(a);
    REQUIRE(brk > 0);
    Instrument etf;
    etf.code = "VTI";
    etf.kind = InstrumentKind::Etf;
    etf.name = "Synthetic Total Market ETF (synthetic test)";
    master.ensure(etf);
    // The dot is part of the ticker: never split into code and exchange.
    auto r = master.resolve("brk.b");
    REQUIRE(r);
    CHECK(r->id == brk);
    CHECK(r->code == "BRK.B");
    CHECK(r->exchange == "US");
    CHECK(!master.resolve("NOPE"));

    // An option not stored yet is created from its OCC symbol (compact or padded), underlying first.
    auto o = master.resolve("XYZ   261218C00250000");
    REQUIRE(o);
    CHECK(o->is_option());
    CHECK(o->code == "XYZ261218C00250000");
    CHECK(o->exchange == "USOPT");
    CHECK(o->expiry == QDate(2026, 12, 18));
    CHECK(o->strike == Approx(250));
    CHECK(o->right == QChar('C'));
    CHECK(o->multiplier == Approx(100));
    REQUIRE(o->underlying > 0);
    auto u = master.by_id(o->underlying);
    REQUIRE(u);
    CHECK(u->code == "XYZ");
    CHECK(master.resolve("XYZ261218C00250000")->id == o->id);  // the same row
    CHECK(s.market->options_of(o->underlying).size() == 1);

    // Search: wildcards on symbol and name, FTS5 word prefixes, and a kind filter.
    CHECK(s.market->search("BRK?B", 10).size() == 1);
    CHECK(s.market->search("Synthetic*", 10).size() == 2);
    CHECK(s.market->search("synth total", 10).size() == 1);
    CHECK(s.market->search("*", 10, {"etf"}).size() == 1);
    CHECK(s.market->search("XYZ*", 10, {"option"}).size() == 1);
}


TEST_CASE("the US calendar knows NYSE holidays, observed days and early closes", "[market][calendar]") {
    using market::UsCalendar;
    CHECK(UsCalendar::easter(2026) == QDate(2026, 4, 5));
    CHECK(UsCalendar::easter(2027) == QDate(2027, 3, 28));
    const QVector<QDate> h2026 = {QDate(2026, 1, 1),  QDate(2026, 1, 19), QDate(2026, 2, 16), QDate(2026, 4, 3),
                                  QDate(2026, 5, 25), QDate(2026, 6, 19), QDate(2026, 7, 3),  QDate(2026, 9, 7),
                                  QDate(2026, 11, 26), QDate(2026, 12, 25)};
    CHECK(UsCalendar::holidays(2026) == h2026);  // Independence Day on a Saturday: observed Friday 3 July
    CHECK(UsCalendar::holiday(QDate(2026, 4, 3)) == QString("Good Friday"));
    CHECK(!UsCalendar::holiday(QDate(2026, 4, 6)));
    // Christmas 2027 on a Saturday: observed on Friday 24 December; New Year 2028 on a Saturday is not
    // observed on Friday 31 December.
    CHECK(UsCalendar::holiday(QDate(2027, 12, 24)));
    CHECK(!UsCalendar::holiday(QDate(2027, 12, 31)));
    // Juneteenth only from 2022; special closures are listed.
    CHECK(!UsCalendar::holiday(QDate(2021, 6, 18)));
    CHECK(UsCalendar::holiday(QDate(2022, 6, 20)));
    CHECK(UsCalendar::holiday(QDate(2012, 10, 29)));
    CHECK(UsCalendar::holiday(QDate(2025, 1, 9)));
    // Early closes at 13:00: the day after Thanksgiving and Christmas Eve.
    CHECK(UsCalendar::early_close(QDate(2026, 11, 27)) == UsCalendar::kEarlyClose);
    CHECK(UsCalendar::early_close(QDate(2026, 12, 24)) == UsCalendar::kEarlyClose);
    CHECK(!UsCalendar::early_close(QDate(2026, 12, 23)));

    TempStores s;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    CHECK(cal.is_open("US", utc_ms(2026, 11, 26, 15)) == false);    // Thanksgiving, 10:00 New York
    CHECK(cal.is_open("US", utc_ms(2026, 11, 27, 17, 30)) == true);  // 12:30, before the early close
    CHECK(cal.is_open("US", utc_ms(2026, 11, 27, 18, 30)) == false); // 13:30, after it
    CHECK(cal.is_open("US", utc_ms(2026, 11, 27, 21, 30), SessionMode::Extended) == true);  // after-hours to 17:00
    CHECK(cal.is_open("US", utc_ms(2026, 11, 27, 22, 30), SessionMode::Extended) == false);
    CHECK(cal.is_open("US", utc_ms(2026, 11, 30, 10), SessionMode::Extended) == true);  // 05:00 pre-market
    CHECK(cal.is_open("US", utc_ms(2026, 11, 30, 10)) == false);
    CHECK(cal.is_open("US", utc_ms(2026, 11, 28, 15)) == false);  // Saturday
    // Options: regular hours only.
    CHECK(cal.is_open("USOPT", utc_ms(2026, 11, 30, 15)) == true);
    CHECK(cal.is_open("USOPT", utc_ms(2026, 11, 30, 10), SessionMode::Extended) == false);
    // An unknown calendar key: never claimed open or closed.
    CHECK_FALSE(cal.is_open("XYZ", utc_ms(2026, 11, 30, 15)).has_value());
    CHECK(history::trading_time_between(cal.open_calendar("US"), utc_ms(2026, 11, 27, 14, 30), utc_ms(2026, 11, 30, 14, 30)) ==
          Millis(3.5 * 3600000));  // Friday's short session only
}

TEST_CASE("the session phase tells pre-market, regular hours, after-hours and closed apart", "[market][calendar]") {
    using market::SessionPhase;
    TempStores s;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    // Monday 30 November 2026, New York on EST (UTC-5).
    CHECK(cal.session_phase("US", utc_ms(2026, 11, 30, 8, 59)) == SessionPhase::Closed);       // 03:59
    CHECK(cal.session_phase("US", utc_ms(2026, 11, 30, 9, 0)) == SessionPhase::PreMarket);     // 04:00
    CHECK(cal.session_phase("US", utc_ms(2026, 11, 30, 14, 29)) == SessionPhase::PreMarket);   // 09:29
    CHECK(cal.session_phase("US", utc_ms(2026, 11, 30, 14, 30)) == SessionPhase::Regular);     // 09:30
    CHECK(cal.session_phase("US", utc_ms(2026, 11, 30, 20, 59)) == SessionPhase::Regular);     // 15:59
    CHECK(cal.session_phase("US", utc_ms(2026, 11, 30, 21, 0)) == SessionPhase::AfterHours);   // 16:00
    CHECK(cal.session_phase("US", utc_ms(2026, 12, 1, 0, 59)) == SessionPhase::AfterHours);    // 19:59
    CHECK(cal.session_phase("US", utc_ms(2026, 12, 1, 1, 0)) == SessionPhase::Closed);         // 20:00
    // Summer time (EDT, UTC-4) moves the hours with it.
    CHECK(cal.session_phase("US", utc_ms(2026, 7, 1, 12, 0)) == SessionPhase::PreMarket);      // 08:00
    CHECK(cal.session_phase("US", utc_ms(2026, 7, 1, 20, 30)) == SessionPhase::AfterHours);    // 16:30
    // The early close: after-hours from 13:00 to 17:00.
    CHECK(cal.session_phase("US", utc_ms(2026, 11, 27, 18, 30)) == SessionPhase::AfterHours);  // 13:30
    CHECK(cal.session_phase("US", utc_ms(2026, 11, 27, 22, 30)) == SessionPhase::Closed);      // 17:30
    // Holidays and weekends are closed all day.
    CHECK(cal.session_phase("US", utc_ms(2026, 11, 26, 15)) == SessionPhase::Closed);          // Thanksgiving, 10:00
    CHECK(cal.session_phase("US", utc_ms(2026, 11, 26, 10)) == SessionPhase::Closed);          // Thanksgiving, 05:00
    CHECK(cal.session_phase("US", utc_ms(2026, 11, 28, 15)) == SessionPhase::Closed);          // Saturday
    // Options have no extended hours.
    CHECK(cal.session_phase("USOPT", utc_ms(2026, 11, 30, 10)) == SessionPhase::Closed);
    CHECK(cal.session_phase("USOPT", utc_ms(2026, 11, 30, 15)) == SessionPhase::Regular);
    CHECK(cal.session_phase("USOPT", utc_ms(2026, 11, 30, 21, 30)) == SessionPhase::Closed);
    CHECK_FALSE(cal.session_phase("XYZ", utc_ms(2026, 11, 30, 15)).has_value());
}


TEST_CASE("NYSE holidays and early closes 2016-2027 match the published calendars", "[market][calendar]") {
    using market::UsCalendar;
    // Hand-written from the exchange's published holiday calendars (special closures included).
    const QMap<int, QVector<QDate>> holidays = {
        {2016, {{2016, 1, 1}, {2016, 1, 18}, {2016, 2, 15}, {2016, 3, 25}, {2016, 5, 30}, {2016, 7, 4}, {2016, 9, 5}, {2016, 11, 24}, {2016, 12, 26}}},
        {2017, {{2017, 1, 2}, {2017, 1, 16}, {2017, 2, 20}, {2017, 4, 14}, {2017, 5, 29}, {2017, 7, 4}, {2017, 9, 4}, {2017, 11, 23}, {2017, 12, 25}}},
        {2018, {{2018, 1, 1}, {2018, 1, 15}, {2018, 2, 19}, {2018, 3, 30}, {2018, 5, 28}, {2018, 7, 4}, {2018, 9, 3}, {2018, 11, 22}, {2018, 12, 5}, {2018, 12, 25}}},
        {2019, {{2019, 1, 1}, {2019, 1, 21}, {2019, 2, 18}, {2019, 4, 19}, {2019, 5, 27}, {2019, 7, 4}, {2019, 9, 2}, {2019, 11, 28}, {2019, 12, 25}}},
        {2020, {{2020, 1, 1}, {2020, 1, 20}, {2020, 2, 17}, {2020, 4, 10}, {2020, 5, 25}, {2020, 7, 3}, {2020, 9, 7}, {2020, 11, 26}, {2020, 12, 25}}},
        {2021, {{2021, 1, 1}, {2021, 1, 18}, {2021, 2, 15}, {2021, 4, 2}, {2021, 5, 31}, {2021, 7, 5}, {2021, 9, 6}, {2021, 11, 25}, {2021, 12, 24}}},
        {2022, {{2022, 1, 17}, {2022, 2, 21}, {2022, 4, 15}, {2022, 5, 30}, {2022, 6, 20}, {2022, 7, 4}, {2022, 9, 5}, {2022, 11, 24}, {2022, 12, 26}}},
        {2023, {{2023, 1, 2}, {2023, 1, 16}, {2023, 2, 20}, {2023, 4, 7}, {2023, 5, 29}, {2023, 6, 19}, {2023, 7, 4}, {2023, 9, 4}, {2023, 11, 23}, {2023, 12, 25}}},
        {2024, {{2024, 1, 1}, {2024, 1, 15}, {2024, 2, 19}, {2024, 3, 29}, {2024, 5, 27}, {2024, 6, 19}, {2024, 7, 4}, {2024, 9, 2}, {2024, 11, 28}, {2024, 12, 25}}},
        {2025, {{2025, 1, 1}, {2025, 1, 9}, {2025, 1, 20}, {2025, 2, 17}, {2025, 4, 18}, {2025, 5, 26}, {2025, 6, 19}, {2025, 7, 4}, {2025, 9, 1}, {2025, 11, 27}, {2025, 12, 25}}},
        {2026, {{2026, 1, 1}, {2026, 1, 19}, {2026, 2, 16}, {2026, 4, 3}, {2026, 5, 25}, {2026, 6, 19}, {2026, 7, 3}, {2026, 9, 7}, {2026, 11, 26}, {2026, 12, 25}}},
        {2027, {{2027, 1, 1}, {2027, 1, 18}, {2027, 2, 15}, {2027, 3, 26}, {2027, 5, 31}, {2027, 6, 18}, {2027, 7, 5}, {2027, 9, 6}, {2027, 11, 25}, {2027, 12, 24}}},
    };
    const QMap<int, QVector<QDate>> early = {
        {2016, {{2016, 11, 25}}},
        {2017, {{2017, 7, 3}, {2017, 11, 24}}},
        {2018, {{2018, 7, 3}, {2018, 11, 23}, {2018, 12, 24}}},
        {2019, {{2019, 7, 3}, {2019, 11, 29}, {2019, 12, 24}}},
        {2020, {{2020, 11, 27}, {2020, 12, 24}}},
        {2021, {{2021, 11, 26}}},
        {2022, {{2022, 11, 25}}},
        {2023, {{2023, 7, 3}, {2023, 11, 24}}},
        {2024, {{2024, 7, 3}, {2024, 11, 29}, {2024, 12, 24}}},
        {2025, {{2025, 7, 3}, {2025, 11, 28}, {2025, 12, 24}}},
        {2026, {{2026, 11, 27}, {2026, 12, 24}}},
        {2027, {{2027, 11, 26}}},
    };
    for (auto it = holidays.begin(); it != holidays.end(); ++it) {
        INFO("year " << it.key());
        for (const QDate& d : it.value()) {
            INFO("holiday " << d.toString(Qt::ISODate).toStdString());
            CHECK(UsCalendar::holiday(d).has_value());
        }
        // No other weekday of the year is closed.
        int closed_weekdays = 0;
        for (QDate d(it.key(), 1, 1); d.year() == it.key(); d = d.addDays(1))
            if (d.dayOfWeek() <= 5 && UsCalendar::holiday(d)) ++closed_weekdays;
        CHECK(closed_weekdays == it.value().size());
        int early_days = 0;
        for (QDate d(it.key(), 1, 1); d.year() == it.key(); d = d.addDays(1))
            if (UsCalendar::early_close(d)) {
                INFO("early close " << d.toString(Qt::ISODate).toStdString());
                CHECK(early[it.key()].contains(d));
                ++early_days;
            }
        CHECK(early_days == early[it.key()].size());
    }
}


TEST_CASE("an instrument without an underlying stores NULL, an option its underlying's id", "[market][store]") {
    TempStores s;
    market::InstrumentMaster master(*s.market);
    const auto stock_id = master.ensure(stock(0, "UND"));
    const auto opt = master.resolve("UND261218P00100000");
    REQUIRE(opt);
    s.market->writer().flush();
    auto db = store::Db::open(s.dir.path() + "/market.db", true);
    REQUIRE(db);
    auto st = db->prepare("SELECT underlying_id IS NULL FROM instrument WHERE id = ?");
    st.bind(1, qint64(stock_id));
    REQUIRE(st.step());
    CHECK(st.i64(0) == 1);
    auto st2 = db->prepare("SELECT underlying_id FROM instrument WHERE id = ?");
    st2.bind(1, qint64(opt->id));
    REQUIRE(st2.step());
    CHECK(st2.i64(0) == stock_id);
    CHECK(s.market->instrument(stock_id)->underlying == 0);
}


TEST_CASE("observed hours from a provider override the calendar rules", "[market][calendar]") {
    TempStores s;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    REQUIRE(cal.is_open("US", utc_ms(2026, 3, 10, 15)) == true);
    using D = store::CalendarDay;
    const QVector<D> days = {
        {QDate(2026, 3, 9), 570, 960, {}},    // agrees with the rules: not written
        {QDate(2026, 3, 10), -1, -1, {}},     // an unscheduled closure
        {QDate(2026, 3, 11), 570, 780, {}},   // an unscheduled early close
        {QDate(2026, 11, 26), -1, -1, {}},    // Thanksgiving: agrees
    };
    CHECK(cal.apply_overrides("alpaca", days) == 2);
    const auto stored = s.market->calendar_days();
    REQUIRE(stored.size() == 2);
    CHECK(stored[0].source == "alpaca");
    CHECK(cal.is_open("US", utc_ms(2026, 3, 10, 15)) == false);
    CHECK(cal.is_open("US", utc_ms(2026, 3, 11, 16)) == true);   // 12:00 (EDT from 8 March)
    CHECK(cal.is_open("US", utc_ms(2026, 3, 11, 18)) == false);  // 14:00, after the observed 13:00 close
    CHECK(cal.is_open("US", utc_ms(2026, 3, 9, 15)) == true);
    // A second calendar on the same store reads the overrides too.
    market::MarketCalendar again(*s.market, SWA_TEST_TZDATA);
    CHECK(again.is_open("US", utc_ms(2026, 3, 10, 15)) == false);
    CHECK(cal.apply_overrides("alpaca", days) == 2);  // idempotent
    CHECK(s.market->calendar_days().size() == 2);
}

// ================================================================ Phase 1a: shared market helpers
TEST_CASE("OCC option symbols round-trip between compact, padded and display forms", "[market][symbology]") {
    using namespace market::symbology;
    const auto o = parse_occ("AAPL261218C00250000");
    REQUIRE(o);
    CHECK(o->root == "AAPL");
    CHECK(o->expiry == QDate(2026, 12, 18));
    CHECK(o->right == QChar('C'));
    CHECK(o->strike == Approx(250.0));
    CHECK(occ_padded(*o) == "AAPL  261218C00250000");
    CHECK(occ_padded(*o).size() == 21);
    CHECK(occ_compact(*o) == "AAPL261218C00250000");
    CHECK(occ_display(*o) == "AAPL 18 Dec 26 250 C");

    const auto padded = parse_occ("SPY   270115P00512500");
    REQUIRE(padded);
    CHECK(padded->root == "SPY");
    CHECK(padded->strike == Approx(512.5));
    CHECK(occ_compact(*padded) == "SPY270115P00512500");
    CHECK(occ_display(*padded) == "SPY 15 Jan 27 512.5 P");

    const auto adjusted = parse_occ("AAPL1261218C00250000");  // adjusted root ends in a digit
    REQUIRE(adjusted);
    CHECK(adjusted->root == "AAPL1");
    CHECK(parse_occ(occ_padded(*adjusted)) == adjusted);

    CHECK_FALSE(parse_occ("AAPL"));
    CHECK_FALSE(parse_occ("AAPL261318C00250000"));  // month 13
    CHECK_FALSE(parse_occ("AAPL261218X00250000"));  // right must be C or P
    CHECK_FALSE(parse_occ("AAPL 261218C00250000")); // padded but not 21 characters
    CHECK_FALSE(looks_like_occ("BRK.B"));
}

TEST_CASE("an option's underlying is a cash-settled root's index, a stock its root names, else the root without one digit",
          "[market][symbology]") {
    // 0016 C2: the one rule the instrument master, the trade engine, the chains and the order service share.
    using market::symbology::cash_settled;
    using market::symbology::root_underlying;
    CHECK(root_underlying("SPXW") == "SPX");
    CHECK(root_underlying("spxw") == "SPX");
    CHECK(root_underlying("NDXP") == "NDX");
    CHECK(root_underlying("AAPL") == "AAPL");
    CHECK(root_underlying("AAPL1") == "AAPL");    // an adjusted class
    CHECK(root_underlying("DEMO21") == "DEMO2");  // one digit only
    CHECK(root_underlying("DEMO1") == "DEMO");    // nothing says DEMO1 is a stock
    const auto demo_stocks = [](const QString& code) { return code == "DEMO1" || code == "DEMO2"; };
    CHECK(root_underlying("DEMO1", demo_stocks) == "DEMO1");
    CHECK(root_underlying("DEMO21", demo_stocks) == "DEMO2");
    CHECK(root_underlying("AAPL1", demo_stocks) == "AAPL");
    CHECK(root_underlying("SPXW", [](const QString&) { return true; }) == "SPX");
    CHECK(root_underlying("").isEmpty());
    REQUIRE(cash_settled("SPXW"));
    CHECK_FALSE(cash_settled("SPXW")->am);
    CHECK(cash_settled("SPX")->am);
    CHECK_FALSE(cash_settled("AAPL"));
}

TEST_CASE("options stored under the stock the old rule named are repaired, and a chain's underlying is kept", "[market][master]") {
    // 0016 C2. Before it, ensure dropped every trailing digit of the root and knew no index: DEMO1's and DEMO21's options
    // went under a stock "DEMO", SPXW's under a stock "SPXW". These rows are written as it wrote them.
    TempStores s;
    market::InstrumentMaster master(*s.market);
    const auto demo = s.market->upsert_instrument(stock(0, "DEMO"));
    const auto demo1 = s.market->upsert_instrument(stock(0, "DEMO1"));
    const auto demo2 = s.market->upsert_instrument(stock(0, "DEMO2"));
    const auto aapl = s.market->upsert_instrument(stock(0, "AAPL"));
    const auto abc = s.market->upsert_instrument(stock(0, "ABC"));
    const auto qrs = s.market->upsert_instrument(stock(0, "QRS"));
    const auto spxw_stock = s.market->upsert_instrument(stock(0, "SPXW"));
    const auto spx = s.market->upsert_instrument(stock(0, "SPX"));
    const auto rutw_stock = s.market->upsert_instrument(stock(0, "RUTW"));  // RUT isn't stored
    const auto zzz = s.market->upsert_instrument(stock(0, "ZZZ"));
    const auto zzz1 = s.market->upsert_instrument(stock(0, "ZZZ1"));  // a stock named like ZZZ's adjusted class
    auto contract = [](const QString& occ, InstrumentId underlying) {
        const auto p = market::symbology::parse_occ(occ);
        REQUIRE(p);
        Instrument in;
        in.code = occ;
        in.kind = InstrumentKind::Option;
        in.exchange = "USOPT";
        in.underlying = underlying;
        in.expiry = p->expiry;
        in.strike = p->strike;
        in.right = p->right;
        in.multiplier = 100;
        in.option_root = p->root;
        return in;
    };
    auto option = [&](const QString& occ, InstrumentId underlying) { return s.market->upsert_instrument(contract(occ, underlying)); };
    // A chain's rows: upsert_chain names their underlying.
    auto chain = [&](const QString& occ, InstrumentId underlying) {
        const auto in = contract(occ, underlying);
        const auto out = s.market->upsert_chain({"demo", "", underlying, in.expiry, in.option_root}, {{in, kNaN, {}}}, 1000);
        REQUIRE(out.size() == 1);
        return out[0].id;
    };
    const auto o1 = option("DEMO1261218C00100000", demo);    // wrong: DEMO1 is a stock
    const auto o21 = option("DEMO21261218C00100000", demo);  // wrong: DEMO21 is DEMO2's class
    const auto a1 = option("AAPL1261218C00250000", aapl);    // right: an adjusted class under its stock
    const auto x1 = chain("XYZ1261218C00050000", abc);       // a chain's underlying (an adjusted option after a merger): kept
    const auto zc = chain("ZZZ1261218C00010000", zzz);       // a chain's adjusted class, though a stock ZZZ1 is stored: kept
    const auto ze = option("ZZZ1261218P00010000", zzz);      // the same root, but ensure's: the rule says ZZZ1
    const auto q12 = option("QRS12261218C00010000", qrs);    // the rule's QRS1 isn't stored: kept, and not created
    const auto o9 = option("DEMO1261218P00090000", demo1);   // already right
    const auto w = option("SPXW261218C05800000", spxw_stock);  // wrong: SPXW settles on SPX
    const auto rw = option("RUTW261218C02400000", rutw_stock); // RUT isn't stored: kept
    const int count = s.market->instrument_count();

    CHECK(master.repair_option_underlyings() == 4);
    CHECK(s.market->instrument(zc)->underlying == zzz);
    CHECK(s.market->instrument(ze)->underlying == zzz1);
    CHECK(s.market->instrument(o1)->underlying == demo1);
    CHECK(s.market->instrument(w)->underlying == spx);
    CHECK(s.market->instrument(rw)->underlying == rutw_stock);
    CHECK(s.market->instrument(o21)->underlying == demo2);
    CHECK(s.market->instrument(a1)->underlying == aapl);
    CHECK(s.market->instrument(x1)->underlying == abc);
    CHECK(s.market->instrument(q12)->underlying == qrs);
    CHECK(s.market->instrument(o9)->underlying == demo1);
    CHECK(s.market->instrument_count() == count);  // creates nothing
    CHECK(s.market->options_of(demo).isEmpty());
    CHECK(s.market->options_of(demo1).size() == 2);
    CHECK(master.resolve("DEMO1261218C00100000")->underlying == demo1);  // resolve returns the stored row
    CHECK(master.repair_option_underlyings() == 0);                       // idempotent

    // A later start repairs a row once the stock it belongs to is stored.
    const auto qrs1 = s.market->upsert_instrument(stock(0, "QRS1"));
    CHECK(master.repair_option_underlyings() == 1);
    CHECK(s.market->instrument(q12)->underlying == qrs1);
}

TEST_CASE("the master stores a new option under the stock its root names", "[market][master]") {
    // 0016 C2: ensure uses the shared rule. DEMO1 is a stock, so its options are its own; DEMO21 is DEMO2's class.
    TempStores s;
    market::InstrumentMaster master(*s.market);
    const auto demo1 = master.ensure(stock(0, "DEMO1"));
    const auto demo2 = master.ensure(stock(0, "DEMO2"));
    CHECK(master.resolve("DEMO1261218C00100000")->underlying == demo1);
    CHECK(master.resolve("DEMO21261218C00100000")->underlying == demo2);
    const auto spxw = master.resolve("SPXW261218C05800000");
    REQUIRE(spxw);
    CHECK(master.by_id(spxw->underlying)->code == "SPX");
    const auto a1 = master.resolve("AAPL1261218C00250000");
    REQUIRE(a1);
    CHECK(master.by_id(a1->underlying)->code == "AAPL");
    CHECK_FALSE(s.market->find("DEMO"));  // no stock "DEMO"
    // A root ending in two digits whose stocks aren't stored: never a new stock whose ticker ends in a digit (the rule
    // would take QRS1 for a stock from then on), so it goes under QRS until QRS1 is stored and the repair moves it.
    const auto q12 = master.resolve("QRS12261218C00010000");
    REQUIRE(q12);
    CHECK(master.by_id(q12->underlying)->code == "QRS");
    CHECK_FALSE(s.market->find("QRS1"));
    CHECK(master.underlying_of_root("DEMO1") == "DEMO1");
    CHECK(master.underlying_of_root("DEMO31") == "DEMO3");
}

TEST_CASE("stock symbols convert between canonical and IB forms without splitting on the dot", "[market][symbology]") {
    using namespace market::symbology;
    CHECK(to_ib_stock("AAPL") == "AAPL");
    CHECK(to_ib_stock("BRK.B") == "BRK B");
    CHECK(to_ib_stock("BF.B") == "BF B");
    CHECK(from_ib_stock("BRK B") == "BRK.B");
    CHECK(from_ib_stock("MSFT") == "MSFT");
    for (const QString s : {"AAPL", "BRK.B", "BF.A"}) CHECK(from_ib_stock(*to_ib_stock(s)) == s);
    // Forms this unit doesn't convert are refused, not guessed.
    CHECK_FALSE(to_ib_stock("ABR-D"));
    CHECK_FALSE(to_ib_stock("ABRpD"));
    CHECK_FALSE(to_ib_stock("brk.b"));  // canonical symbols are upper case
    CHECK_FALSE(from_ib_stock("ABR PRD"));
}

TEST_CASE("Nasdaq Trader symbols are classified by the published suffix convention", "[market][symbology]") {
    using namespace market::symbology;
    using K = Kind;
    const auto cqs = [](const QString& s) { return classify_nasdaq(s, NasdaqColumn::Cqs); };
    const auto act = [](const QString& s) { return classify_nasdaq(s, NasdaqColumn::Act); };
    CHECK(cqs("AAPL").kind == K::Common);
    CHECK(cqs("AAPL").canonical == "AAPL");
    CHECK(cqs("BRK.B").kind == K::Class);
    CHECK(cqs("BRK.B").canonical == "BRK.B");
    CHECK(act("BRK.B").canonical == "BRK.B");  // classes are written the same in ACT and CQS
    CHECK(cqs("ABRpD").kind == K::Preferred);
    CHECK(act("ABR$D").kind == K::Preferred);
    CHECK(cqs("XYZ.WS").kind == K::Warrant);
    CHECK(act("XYZ.W").kind == K::Warrant);
    CHECK(cqs("XYZr").kind == K::Right);
    CHECK(act("XYZ.R").kind == K::Right);
    CHECK(cqs("XYZ.U").kind == K::Unit);
    CHECK(cqs("XYZw").kind == K::WhenIssued);
    CHECK(act("XYZ.V").kind == K::WhenIssued);
    CHECK(cqs("XYZ.CL").kind == K::Other);
    CHECK_FALSE(cqs("ABRpD").canonical);
}

TEST_CASE("Black-Scholes matches the textbook example, put-call parity and the IV solver", "[market][bs]") {
    namespace bs = market::bs;
    bs::Inputs c{42, 40, 0.5, 0.10, 0.20, true};
    bs::Inputs p = c;
    p.call = false;
    CHECK(bs::price(c) == Approx(4.7594).margin(1e-3));
    CHECK(bs::price(p) == Approx(0.8086).margin(1e-3));
    // Parity: C - P = S - K e^{-rT}
    CHECK(bs::price(c) - bs::price(p) == Approx(42 - 40 * std::exp(-0.05)).margin(1e-9));

    const auto g = bs::greeks(c);
    REQUIRE(g);
    CHECK(g->delta == Approx(0.7791).margin(1e-3));
    CHECK(bs::greeks(p)->delta == Approx(0.7791 - 1).margin(1e-3));
    CHECK(g->gamma > 0);
    CHECK(g->theta_per_day < 0);
    CHECK(g->vega_per_point > 0);
    // Vega per point: bump volatility by 0.01.
    bs::Inputs up = c;
    up.vol += 0.01;
    CHECK(bs::price(up) - bs::price(c) == Approx(g->vega_per_point).margin(2e-3));

    for (double vol : {0.05, 0.25, 0.8, 2.0}) {
        for (bool call : {true, false}) {
            bs::Inputs x{100, 102, 30 / 365.0, 0.04, vol, call};  // near the money: price well above 0
            const auto iv = bs::implied_vol(x, bs::price(x));
            REQUIRE(iv);
            CHECK(*iv == Approx(vol).margin(1e-6));
        }
    }
    bs::Inputs x{100, 100, 0.1, 0.0, 0.3, true};
    CHECK_FALSE(bs::implied_vol(x, 0.0));    // at or below intrinsic
    CHECK_FALSE(bs::implied_vol(x, 150.0));  // above the spot
    CHECK(std::isnan(bs::price({0, 100, 0.1, 0, 0.3, true})));
    CHECK_FALSE(bs::greeks({100, 100, 0, 0, 0.3, true}));
}

TEST_CASE("tick ladders validate and step across tier boundaries", "[market][broker]") {
    market::TickLadder l;
    l.tiers = {{0.0, 0.01}, {3.0, 0.05}};
    CHECK(l.increment_at(2.5) == Approx(0.01));
    CHECK(l.increment_at(3.0) == Approx(0.05));
    CHECK(l.on_ladder(2.99));
    CHECK(l.on_ladder(3.05));
    CHECK_FALSE(l.on_ladder(3.02));
    CHECK_FALSE(l.on_ladder(2.995));
    CHECK(l.step(2.98, 1) == Approx(2.99));
    CHECK(l.step(2.99, 1) == Approx(3.00));
    CHECK(l.step(3.00, 1) == Approx(3.05));
    CHECK(l.step(3.05, -1) == Approx(3.00));
    CHECK(l.step(3.00, -1) == Approx(2.99));  // below a tier start, the lower tier's increment applies
    CHECK(l.step(2.97, 4) == Approx(3.05));
    CHECK(l.step(3.03, -1) == Approx(3.00));  // off-ladder price steps to the valid price below
    CHECK(l.step(0.0, -1) == Approx(0.0));
    CHECK(market::TickLadder{}.increment_at(1.0) == 0.0);
}

TEST_CASE("fetch errors have one user text each and order states have display names", "[market][broker]") {
    using market::FetchError;
    CHECK(market::fetch_error_text(FetchError::None).isEmpty());
    QSet<QString> texts;
    for (auto e : {FetchError::Auth, FetchError::NotEntitled, FetchError::UnknownSymbol, FetchError::Pacing,
                   FetchError::Disconnected, FetchError::NoData, FetchError::Unavailable, FetchError::Other}) {
        CHECK_FALSE(market::fetch_error_text(e).isEmpty());
        texts << market::fetch_error_text(e);
    }
    CHECK(texts.size() == 8);
    CHECK(market::fetch_error_name(FetchError::NotEntitled) == "not_entitled");
    CHECK(market::order_state_name(market::OrderState::PartiallyFilled) == "Part filled");
    CHECK(market::order_state_terminal(market::OrderState::Filled));
    CHECK(market::order_state_terminal(market::OrderState::Replaced));
    CHECK_FALSE(market::order_state_terminal(market::OrderState::Unknown));
    CHECK_FALSE(market::order_state_terminal(market::OrderState::PendingCancel));
}


namespace {
// Holds every request until the test answers it (on the test thread, like the real transport).
struct ManualTransport final : market::HttpTransport {
    struct Call {
        market::HttpRequest req;
        std::function<void(market::HttpResponse)> done;
    };
    std::vector<Call> calls;
    std::vector<Call> open;
    void get(const market::HttpRequest& req, std::function<void(market::HttpResponse)> done) override {
        calls.push_back({req, done});
        open.push_back({req, std::move(done)});
    }
    void answer(int i, int status, QByteArray body = {}, int retry_after = 0) {
        auto c = std::move(open.at(i));
        open.erase(open.begin() + i);
        market::HttpResponse r;
        r.status = status;
        r.body = std::move(body);
        r.retry_after_s = retry_after;
        c.done(r);
    }
};

market::RequestScheduler::Request sched_req(const QString& path, int priority = market::Interactive) {
    market::RequestScheduler::Request r;
    r.dedupe = path;
    r.priority = priority;
    r.label = path;
    r.build = [path](const market::RequestScheduler::Request&) {
        market::HttpRequest h;
        h.url = QUrl("https://fake.invalid/" + path);
        return h;
    };
    return r;
}
}  // namespace

TEST_CASE("the request scheduler shares identical requests and serves priorities in order", "[scheduler]") {
    auto t = std::make_unique<ManualTransport>();
    auto* tp = t.get();
    market::SchedulerRules rules;
    rules.max_in_flight = 1;
    qint64 clock = 1'000'000;
    market::RequestScheduler s(std::move(t), rules, [&clock] { return clock; });
    int a = 0, b = 0;
    s.hold(true);
    s.submit(sched_req("background", market::Background), [&b](const market::HttpResponse&) { ++b; });
    for (int i = 0; i < 3; ++i) s.submit(sched_req("chart"), [&a](const market::HttpResponse& r) { a += r.status == 200; });
    spin(5);
    CHECK(tp->calls.empty());  // held
    CHECK(s.queued() == 2);    // the three chart requests are one
    s.hold(false);
    spin(5);
    REQUIRE(tp->open.size() == 1);
    CHECK(tp->open[0].req.url.path() == "/chart");  // the interactive request goes first
    tp->answer(0, 200);
    CHECK(a == 3);
    REQUIRE(tp->open.size() == 1);
    CHECK(tp->open[0].req.url.path() == "/background");
    tp->answer(0, 200);
    CHECK(b == 1);
    CHECK(s.sent() == 2);
    CHECK_FALSE(s.pending("chart"));
}

TEST_CASE("a scheduler destroyed with a reply on its way never sees it", "[scheduler]") {
    // As a real transport's replies go with its network manager. FakeHttp's used to be held by the application: one
    // still on its way when a test ended reached the destroyed scheduler in a later test (RequestScheduler::finish).
    int answered = 0;
    auto http = std::make_unique<FakeHttp>();
    const auto shared = http->shared;
    qint64 clock = 1'000'000;
    std::unique_ptr<market::RequestScheduler> s;
    shared->handler = [](const market::HttpRequest&) {
        market::HttpResponse r;
        r.status = 200;
        return r;
    };
    shared->delay = [&s](const market::HttpRequest& r) {
        if (r.url.path() != "/late") return 0;
        // Sent, and its answer held for 40 ms: the scheduler and its transport go on the next turn of the event loop,
        // before that answer however slow the machine is.
        QTimer::singleShot(0, qApp, [&s] { s.reset(); });
        return 40;
    };
    s = std::make_unique<market::RequestScheduler>(std::move(http), market::SchedulerRules{}, [&clock] { return clock; });
    s->submit(sched_req("soon"), [&](const market::HttpResponse& r) { answered += r.status == 200; });
    REQUIRE(wait_until([&] { return answered == 1; }, 1000));  // a live transport answers
    s->submit(sched_req("late"), [&](const market::HttpResponse&) { ++answered; });
    REQUIRE(wait_until([&] { return !s; }));
    CHECK(shared->count() == 2);
    spin(100);  // past the time of its answer
    CHECK(answered == 1);
}

TEST_CASE("the request scheduler keeps to its rate and pauses after a 429", "[scheduler]") {
    auto t = std::make_unique<ManualTransport>();
    auto* tp = t.get();
    market::SchedulerRules rules;
    rules.rate_per_minute = 60;  // one a second
    rules.burst = 2;
    rules.max_in_flight = 10;
    qint64 clock = 1'000'000;
    market::RequestScheduler s(std::move(t), rules, [&clock] { return clock; });
    std::vector<int> got;
    for (int i = 0; i < 5; ++i)
        s.submit(sched_req("r" + QString::number(i)), [&got, i](const market::HttpResponse& r) {
            if (r.status == 200) got.push_back(i);
        });
    spin(5);
    CHECK(tp->calls.size() == 2);  // the burst
    clock += 1000;
    s.process();
    CHECK(tp->calls.size() == 3);  // one more token a second

    // 429 with Retry-After: the request goes back to the front and nothing is sent until the pause ends.
    tp->answer(0, 429, {}, 5);
    CHECK(s.paused_until() == clock + 5000);
    clock += 4000;
    s.process();
    CHECK(tp->calls.size() == 3);
    clock += 1001;
    s.process();
    REQUIRE(tp->calls.size() >= 4);
    CHECK(tp->calls[3].req.url.path() == "/r0");  // the refused one is retried first
}

TEST_CASE("a request that keeps failing is tried max_retries + 1 times, each retry after the same fixed wait", "[scheduler]") {
    auto t = std::make_unique<ManualTransport>();
    auto* tp = t.get();
    market::SchedulerRules rules;
    rules.retry_base_ms = 20;
    rules.max_retries = 2;
    rules.retry_exponential = false;
    market::RequestScheduler s(std::move(t), rules);
    int status = -99, calls = 0;
    s.submit(sched_req("down"), [&](const market::HttpResponse& r) {
        status = r.status;
        ++calls;
    });
    QElapsedTimer clock;
    clock.start();
    spin(5);
    for (int attempt = 0; attempt < 3; ++attempt) {
        for (int i = 0; i < 200 && tp->open.empty(); ++i) spin(5);
        REQUIRE(!tp->open.empty());
        tp->answer(0, 0);  // network error
    }
    CHECK(tp->calls.size() == 3);
    CHECK(status == 0);
    CHECK(calls == 1);
    CHECK(clock.elapsed() >= 40);  // two waits of 20 ms
}

TEST_CASE("the request scheduler retries network errors and server errors, not client errors", "[scheduler]") {
    auto t = std::make_unique<ManualTransport>();
    auto* tp = t.get();
    market::SchedulerRules rules;
    rules.retry_base_ms = 1;
    rules.max_retries = 3;
    market::RequestScheduler s(std::move(t), rules);
    int status = -99, calls = 0;
    s.submit(sched_req("flaky"), [&](const market::HttpResponse& r) {
        status = r.status;
        ++calls;
    });
    spin(5);
    tp->answer(0, 0);  // network error
    for (int i = 0; i < 50 && tp->open.empty(); ++i) spin(5);
    tp->answer(0, 503);
    for (int i = 0; i < 50 && tp->open.empty(); ++i) spin(5);
    tp->answer(0, 200);
    CHECK(status == 200);
    CHECK(calls == 1);
    CHECK(tp->calls.size() == 3);

    s.submit(sched_req("missing"), [&](const market::HttpResponse& r) { status = r.status; });
    for (int i = 0; i < 50 && tp->open.empty(); ++i) spin(5);
    tp->answer(0, 404);
    spin(10);
    CHECK(status == 404);
    CHECK(tp->calls.size() == 4);  // no retry

    // A provider hook can retry at once (e.g. after switching how it authenticates).
    bool switched = false;
    s.set_response_hook([&switched](market::RequestScheduler::Request& r, const market::HttpResponse& resp) {
        if (resp.status == 401 && !switched) {
            switched = true;
            ++r.attempts;
            return market::RequestScheduler::Outcome::RetryNow;
        }
        return market::RequestScheduler::Outcome::Default;
    });
    s.submit(sched_req("auth"), [&](const market::HttpResponse& r) { status = r.status; });
    for (int i = 0; i < 50 && tp->open.empty(); ++i) spin(5);
    tp->answer(0, 401);
    REQUIRE(tp->open.size() == 1);
    tp->answer(0, 200);
    CHECK(status == 200);
}

TEST_CASE("the reconnect policy backs off, resets on connect and stops when refused", "[reconnect]") {
    market::ReconnectPolicy::Rules rules;
    rules.initial_ms = 1000;
    rules.max_ms = 8000;
    rules.jitter_ms = 500;
    market::ReconnectPolicy p(rules, [](int) { return 0; });
    CHECK(p.next_delay_ms() == 1000);
    CHECK(p.next_delay_ms() == 2000);
    CHECK(p.next_delay_ms() == 4000);
    CHECK(p.next_delay_ms() == 8000);
    CHECK(p.next_delay_ms() == 8000);  // ceiling
    CHECK(p.attempts() == 5);
    p.on_connected();
    CHECK(p.next_delay_ms() == 1000);
    p.on_refused();
    CHECK(p.refused());
    CHECK(p.next_delay_ms() == -1);  // never reconnect on its own
    p.clear_refusal();
    CHECK_FALSE(p.refused());
    CHECK(p.next_delay_ms() == 1000);

    rules.refused_retry_ms = 30000;  // a slow retry instead of stopping
    market::ReconnectPolicy slow(rules, [](int bound) { return bound; });
    CHECK(slow.next_delay_ms() == 1500);  // jitter is added
    slow.on_refused();
    CHECK(slow.next_delay_ms() == 30000);
}

TEST_CASE("the request scheduler skips a request its provider's pacing rule holds back", "[scheduler]") {
    auto t = std::make_unique<ManualTransport>();
    auto* tp = t.get();
    market::SchedulerRules rules;
    rules.max_in_flight = 10;
    rules.rate_per_minute = 60000;
    rules.burst = 100;
    qint64 clock = 1'000'000;
    market::RequestScheduler s(std::move(t), rules, [&clock] { return clock; });
    qint64 blocked_until = clock + 5000;
    s.set_admission([&](const market::RequestScheduler::Request& r) {
        return r.dedupe == "slow" && clock < blocked_until ? int(blocked_until - clock) : 0;
    });
    int done_slow = 0, done_fast = 0;
    s.submit(sched_req("slow"), [&](const market::HttpResponse&) { ++done_slow; });
    s.submit(sched_req("fast"), [&](const market::HttpResponse&) { ++done_fast; });
    spin(10);
    REQUIRE(tp->open.size() == 1);
    CHECK(tp->open[0].req.url.path() == "/fast");  // the held request does not block the one behind it
    tp->answer(0, 200);
    CHECK(done_fast == 1);
    CHECK(s.queued() == 1);
    clock += 5000;
    s.process();
    REQUIRE(tp->open.size() == 1);
    CHECK(tp->open[0].req.url.path() == "/slow");
    tp->answer(0, 200);
    CHECK(done_slow == 1);
    CHECK(s.queued() == 0);
}
