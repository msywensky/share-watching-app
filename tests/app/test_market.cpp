// SPDX-License-Identifier: Apache-2.0
// SWA tests: market data, calendars and instrument master. Synthetic fixtures only (P21).
#include "test_support.hpp"


TEST_CASE("ISIN, SEDOL and CUSIP check digits", "[market]") {
    CHECK(market::valid_isin("US0378331005"));
    CHECK(market::valid_isin("IE00B3RBWM25"));
    CHECK_FALSE(market::valid_isin("US0378331006"));
    CHECK(market::valid_sedol("0263494"));
    CHECK(market::valid_cusip("037833100"));
}


TEST_CASE("suffix aliases and wildcard search", "[market]") {
    TempStores s;
    QTemporaryDir d;
    QFile f(d.path() + "/aliases.json");
    REQUIRE(f.open(QIODevice::WriteOnly));
    f.write(R"({"aliases":{".L":"LSE",".DE":"XETRA"}})");
    f.close();
    market::InstrumentMaster master(*s.market, d.path() + "/aliases.json");
    Instrument a;
    a.code = "VWRL";
    a.exchange = "LSE";
    a.name = "Vanguard FTSE All-World UCITS ETF Distributing (synthetic test)";
    a.currency = "GBX";
    master.ensure(a);
    Instrument b;
    b.code = "VWRP";
    b.exchange = "LSE";
    b.name = "Vanguard FTSE All-World UCITS ETF Accumulating (synthetic test)";
    master.ensure(b);
    CHECK(master.normalise("vwrl.l") == "VWRL.LSE");
    auto r = master.resolve("VWRL.L");
    REQUIRE(r);
    CHECK(r->exchange == "LSE");
    CHECK(s.market->search("VWR?", 10).size() == 2);
    CHECK(s.market->search("Vanguard FTSE All-World*", 10).size() == 2);
    CHECK(s.market->search("*Distributing*", 10).size() == 1);
    CHECK(s.market->search("vanguard accum", 10).size() == 1);  // FTS5 prefix words
}


TEST_CASE("exchange calendars from EODHD: lunch breaks, extended hours, holidays and early closes", "[market][calendar]") {
    // v2 (this year's holidays and early closes, extended hours) merged with v1 (holiday history).
    const QJsonObject v2 = QJsonDocument::fromJson(R"({"Name":"Synthetic","Code":"US","Timezone":"America/New_York",
        "TradingHours":{"Open":"09:30:00","Close":"16:00:00","WorkingDays":"Mon, Tue, Wed, Thu, Fri",
                        "PreMarketOpen":"04:00:00","PreMarketClose":"09:30:00","AfterHoursOpen":"16:00:00","AfterHoursClose":"20:00:00"},
        "ExchangeHolidays":{"2026-11-26":{"Holiday":"Thanksgiving","Type":"Official"},
                            "2026-11-27":{"Holiday":"Day after Thanksgiving","Type":"EarlyClose","EarlyClose":"13:00:00"}}})")
                               .object();
    const QJsonObject v1 = QJsonDocument::fromJson(R"({"Timezone":"America/New_York",
        "TradingHours":{"Open":"09:30:00","Close":"16:00:00","WorkingDays":"Mon,Tue,Wed,Thu,Fri"},
        "ExchangeHolidays":{"0":{"Holiday":"Old holiday","Date":"2016-01-01","Type":"official"},
                            "1":{"Holiday":"Thanksgiving","Date":"2026-11-26","Type":"official"}},
        "ExchangeEarlyCloseDays":{"0":{"Holiday":"Christmas Eve","Date":"2026-12-24","Type":"official","EarlyClose":"13:00"}}})")
                               .object();
    const QJsonObject merged = eodhd::EodhdClient::merge_exchange_calendar(v2, v1);
    CHECK(merged["source"].toString() == "v2");
    CHECK(merged["PreMarketOpen"].toString() == "04:00:00");
    CHECK(merged["Holidays"].toArray().size() == 2);  // 2016-01-01 and 2026-11-26, once each
    CHECK(merged["EarlyCloses"].toObject().size() == 2);
    TempStores s;
    store::ExchangeRow row;
    row.code = "US";
    row.details = merged;
    row.details_fetched_at = QDateTime::currentMSecsSinceEpoch();
    s.market->upsert_exchange(row);
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    QStringList asked;
    cal.set_details_wanted([&](const QString& e) { asked << e; });
    CHECK(cal.is_open("US", utc_ms(2026, 11, 26, 15)) == false);  // Thanksgiving, 10:00 New York
    CHECK(cal.is_open("US", utc_ms(2026, 11, 27, 17, 30)) == true);  // 12:30, before the early close
    CHECK(cal.is_open("US", utc_ms(2026, 11, 27, 18, 30)) == false);  // 13:30, after it
    CHECK(cal.is_open("US", utc_ms(2026, 11, 27, 21, 30), SessionMode::Extended) == true);   // after-hours runs to 17:00
    CHECK(cal.is_open("US", utc_ms(2026, 11, 27, 22, 30), SessionMode::Extended) == false);
    CHECK(cal.is_open("US", utc_ms(2026, 11, 30, 10), SessionMode::Extended) == true);  // 05:00 pre-market
    CHECK(cal.is_open("US", utc_ms(2026, 11, 30, 10)) == false);
    CHECK(cal.is_open("US", utc_ms(2026, 12, 24, 19)) == false);  // v1's early close: 14:00 on Christmas Eve
    CHECK(asked.isEmpty());  // fresh details: nothing to fetch
    // A lunch break splits the regular session.
    QJsonObject hk;
    hk["Timezone"] = "Asia/Hong_Kong";
    hk["Open"] = "09:30:00";
    hk["Close"] = "16:00:00";
    hk["WorkingDays"] = "Mon, Tue, Wed, Thu, Fri";
    hk["LunchBreakStart"] = "12:00:00";
    hk["LunchBreakEnd"] = "13:00:00";
    const auto sessions = market::MarketCalendar::from_details("HK", hk);
    REQUIRE(sessions.regular.segments.size() == 2);
    CHECK(sessions.regular.segments[0].end_minute == 12 * 60);
    CHECK(sessions.regular.segments[1].start_minute == 13 * 60);
    // An exchange with no details is asked for, once.
    cal.sessions("LSE");
    cal.sessions("LSE");
    CHECK(asked == QStringList{"LSE"});
}


TEST_CASE("whether a market is open: forex weekends, crypto always, unknown hours never claimed", "[market]") {
    TempStores s;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    const auto utc = [](int d, int h, int m = 0) {
        return QDateTime(QDate(2026, 11, d), QTime(h, m), QTimeZone::UTC).toMSecsSinceEpoch();
    };
    // 27 Nov 2026 is a Friday, 28 a Saturday, 29 a Sunday, 30 a Monday.
    CHECK(cal.is_open("FOREX", utc(27, 21, 59)) == true);
    CHECK(cal.is_open("FOREX", utc(27, 22, 0)) == false);  // closes Friday 22:00 UTC
    CHECK(cal.is_open("FOREX", utc(28, 22, 0)) == false);  // the Saturday of the GBPEUR question
    CHECK(cal.is_open("FOREX", utc(29, 21, 59)) == false);
    CHECK(cal.is_open("FOREX", utc(29, 22, 0)) == true);   // opens Sunday 22:00 UTC
    CHECK(cal.is_open("CC", utc(28, 22, 0)) == true);      // crypto trades every day
    CHECK(cal.is_open("US", utc(28, 15, 0)) == false);
    CHECK(cal.is_open("US", utc(30, 15, 0)) == true);      // 10:00 New York on a Monday
    CHECK_FALSE(cal.is_open("INDX", utc(28, 3, 0)).has_value());  // index hours are not known
    CHECK_FALSE(cal.is_open("XYZ", utc(30, 3, 0)).has_value());   // nor an unknown exchange's
    // A forex weekend is not a gap in the data; an index night is never marked either.
    CHECK(history::trading_time_between(cal.open_calendar("FOREX"), utc(27, 22, 0), utc(29, 22, 0)) == 0);
    CHECK(history::trading_time_between(cal.open_calendar("FOREX"), utc(27, 21, 0), utc(29, 23, 0)) == 2 * 3600000LL);
    CHECK(history::trading_time_between(cal.open_calendar("INDX"), utc(27, 21, 0), utc(30, 14, 0)) == 0);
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
