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
