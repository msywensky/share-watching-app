// SPDX-License-Identifier: Apache-2.0
// SWA tests: hidden measurements against a real paper TWS or IB Gateway, for decision 0009 ("Phase 5 measurements
// still to make", plan Phase 5 item 7, and the option ticks of Phase 6 item 2). Not run by default.
//
//   Close the app first: market data lines are shared by every API client of the account.
//   Windows:  $env:SWA_IB_LIVE_PORT = "4002"; build\bin\swa_tests.exe "[.ib-measure]"
//   Others:   SWA_IB_LIVE_PORT=4002 build/bin/swa_tests "[.ib-measure]"
//   Optional: SWA_IB_MEASURE_OUT=<file.md> also writes the report there.
//
// Read-only: market data, history and reference data on a paper account (DU...). It places no order. Each question
// is answered from what the server sends back and reported as a markdown table; a question that cannot be answered
// (market closed, no entitlement, no answer) says why instead of failing. The test fails only if the connection
// cannot be made or closes on a frame layout this client does not know (a protocol finding in itself).
// Best run during US regular hours: live ticks, tick-by-tick and keepUpToDate updates only come while trading.
#include "ibproto/ib_connection.hpp"
#include "ibproto/ib_messages.hpp"
#include "test_support.hpp"

#include <QDateTime>
#include <QFile>
#include <QTimeZone>

#include <cmath>
#include <functional>
#include <iostream>
#include <map>

using namespace swa;
using namespace ibproto;

namespace {

// Liquid US stocks and ETFs, unambiguous on SMART in USD. Only symbols: no prices or other market data.
const char* const kSymbols[] = {
    "AAPL", "MSFT", "NVDA", "AMZN", "GOOGL", "GOOG", "META", "TSLA", "AVGO", "JPM",  "V",    "UNH",  "XOM",  "MA",   "JNJ",
    "PG",   "HD",   "COST", "ABBV", "MRK",   "CVX",  "LLY",  "PEP",  "KO",   "ADBE", "WMT",  "BAC",  "CRM",  "TMO",  "NFLX",
    "MCD",  "CSCO", "ACN",  "ABT",  "LIN",   "AMD",  "DHR",  "ORCL", "DIS",  "WFC",  "TXN",  "PM",   "INTC", "CMCSA", "VZ",
    "NEE",  "COP",  "NKE",  "UPS",  "RTX",   "MS",   "AMGN", "HON",  "LOW",  "UNP",  "QCOM", "IBM",  "SPGI", "BA",   "CAT",
    "GS",   "INTU", "SBUX", "AMAT", "PLD",   "DE",   "GE",   "ISRG", "BLK",  "ELV",  "MDT",  "T",    "NOW",  "LMT",  "GILD",
    "BKNG", "ADP",  "MDLZ", "SYK",  "TJX",   "ADI",  "CVS",  "AXP",  "VRTX", "MMC",  "C",    "REGN", "CI",   "PGR",  "SCHW",
    "ZTS",  "MO",   "CB",   "BSX",  "LRCX",  "ETN",  "SO",   "PYPL", "SLB",  "DUK",  "BDX",  "EQIX", "ITW",  "AON",  "CME",
    "MU",   "NOC",  "SHW",  "CL",   "APD",   "ICE",  "CSX",  "HUM",  "WM",   "FCX",  "USB",  "PNC",  "MCO",  "EMR",  "TGT",
    "ORLY", "FDX",  "GD",   "MAR",  "NSC",   "PSX",  "MPC",  "KLAC", "SNPS", "CDNS", "ROP",  "MCK",  "AJG",  "PH",   "ECL",
    "APH",  "NXPI", "MSI",  "TT",   "CTAS",  "AZO",  "EOG",  "OXY",  "HCA",  "SPG",  "PCAR", "ADSK", "MNST", "AIG",  "MET",
    "TRV",  "KMB",  "F",    "GM",   "DOW",   "DD",   "SRE",  "AEP",  "D",    "EXC",  "XEL",  "PEG",  "ED",   "WEC",  "ES",
    "KR",   "SYY",  "STZ",  "HSY",  "GIS",   "K",    "KHC",  "CPB",  "CAG",  "SJM",  "HRL",  "MKC",  "CLX",  "CHD",  "EL",
    "KDP",  "PFE",  "BMY",  "DXCM", "IDXX",  "IQV",  "A",    "MTD",  "WAT",  "ILMN", "ALGN", "RMD",  "BIIB", "MRNA", "SPY",
    "QQQ",  "IWM",  "DIA",  "XLF",  "XLE",   "XLK",  "XLV",  "XLY",  "XLP",  "XLI",  "XLU",  "XLB",  "XLRE", "GLD",  "SLV",
    "TLT",  "HYG",  "LQD",  "EEM",  "EFA",   "VTI",  "VOO",  "IVV"};

Contract stock(const QString& symbol) {
    Contract c;
    c.symbol = symbol;
    c.sec_type = "STK";
    c.exchange = "SMART";
    c.currency = "USD";
    return c;
}

// Error codes that mean a request was refused (no data line, no answer). Others (10167 "displaying delayed
// data", 2100-2169 notices) are warnings: the request stands.
bool refusal(int code) {
    return code == 101 || code == 162 || code == 200 || code == 321 || code == 322 || code == 354 || code == 10089 ||
           code == 10090 || code == 10168 || code == 10186 || code == 10187 || code == 10189 || code == 10190;
}

struct Req {
    QList<ErrorMsg> errors;
    QMap<int, double> prices, sizes, generics;
    QMap<int, QString> strings;
    QSet<int> greek_types;
    int ticks{0}, tbt{0}, md_type{0};
    bool snapshot_end{false}, req_params{false};
    bool hist_done{false};
    QList<HistoricalBar> bars, updates;
    QList<ContractDetails> details;
    bool details_end{false};
    QList<OptionParams> opt;
    bool opt_end{false};
    int refused_code() const {
        for (const auto& e : errors)
            if (refusal(e.code)) return e.code;
        return 0;
    }
    QString error_text() const {
        QStringList s;
        for (const auto& e : errors) s << QString("%1 %2").arg(e.code).arg(e.text);
        return s.join("; ");
    }
};

struct Probe {
    Connection conn;
    bool ready{false};
    QString closed_why;
    std::map<int, Req> req;
    QStringList notices;

    Probe() {
        QObject::connect(&conn, &Connection::ready, &conn, [this] { ready = true; });
        QObject::connect(&conn, &Connection::closed, &conn, [this](const QString& why, bool) { closed_why = why.isEmpty() ? "closed" : why; });
        QObject::connect(&conn, &Connection::error_received, &conn, [this](const ErrorMsg& e) {
            if (e.id >= 0 && req.count(e.id)) req[e.id].errors << e;
            else notices << QString("%1 %2").arg(e.code).arg(e.text);
        });
        conn.on(msg_in::TickPrice, [this](FieldReader& r) {
            TickPrice t;
            if (!decode_tick_price(r, t)) return;
            auto& q = req[t.req_id];
            q.prices[t.tick_type] = t.price;
            ++q.ticks;
        });
        conn.on(msg_in::TickSize, [this](FieldReader& r) {
            TickSize t;
            if (!decode_tick_size(r, t)) return;
            auto& q = req[t.req_id];
            q.sizes[t.tick_type] = t.size;
            ++q.ticks;
        });
        conn.on(msg_in::TickGeneric, [this](FieldReader& r) {
            TickGeneric t;
            if (!decode_tick_generic(r, t)) return;
            auto& q = req[t.req_id];
            q.generics[t.tick_type] = t.value;
            ++q.ticks;
        });
        conn.on(msg_in::TickString, [this](FieldReader& r) {
            TickString t;
            if (!decode_tick_string(r, t)) return;
            auto& q = req[t.req_id];
            q.strings[t.tick_type] = t.value;
            ++q.ticks;
        });
        conn.on(msg_in::TickOptionComputation, [this](FieldReader& r) {
            OptionComputation t;
            if (!decode_tick_option_computation(r, t)) return;
            auto& q = req[t.req_id];
            q.greek_types.insert(t.tick_type);
            ++q.ticks;
        });
        conn.on(msg_in::TickSnapshotEnd, [this](FieldReader& r) {
            int id = 0;
            if (decode_tick_snapshot_end(r, id)) req[id].snapshot_end = true;
        });
        conn.on(msg_in::MarketDataType, [this](FieldReader& r) {
            MarketDataType t;
            if (decode_market_data_type(r, t)) req[t.req_id].md_type = t.type;
        });
        conn.on(msg_in::TickReqParams, [this](FieldReader& r) {
            TickReqParams t;
            if (decode_tick_req_params(r, t)) req[t.req_id].req_params = true;
        });
        conn.on(msg_in::TickByTick, [this](FieldReader& r) {
            TickByTick t;
            if (decode_tick_by_tick(r, t)) ++req[t.req_id].tbt;
        });
        conn.on(msg_in::HistoricalData, [this](FieldReader& r) {
            HistoricalData h;
            if (!decode_historical_data(r, h)) return;
            auto& q = req[h.req_id];
            q.bars = h.bars;
            q.hist_done = true;
        });
        conn.on(msg_in::HistoricalDataUpdate, [this](FieldReader& r) {
            HistoricalUpdate u;
            if (decode_historical_update(r, u)) req[u.req_id].updates << u.bar;
        });
        conn.on(msg_in::ContractData, [this](FieldReader& r) {
            ContractDetails d;
            if (decode_contract_data(r, d)) req[d.req_id].details << d;
        });
        conn.on(msg_in::ContractDataEnd, [this](FieldReader& r) {
            int id = 0;
            if (decode_contract_data_end(r, id)) req[id].details_end = true;
        });
        conn.on(msg_in::SecDefOptParam, [this](FieldReader& r) {
            OptionParams p;
            if (decode_sec_def_opt_param(r, p)) req[p.req_id].opt << p;
        });
        conn.on(msg_in::SecDefOptParamEnd, [this](FieldReader& r) {
            int id = 0;
            if (decode_sec_def_opt_param_end(r, id)) req[id].opt_end = true;
        });
    }
    bool alive() const { return closed_why.isEmpty(); }
    // Pumps the event loop until `done` or `ms` pass; false on timeout or a closed connection.
    bool wait(const std::function<bool()>& done, int ms) {
        for (int waited = 0; waited < ms && alive() && !done(); waited += 20) swa_test::spin(20);
        return alive() && done();
    }
    void pause(int ms) { wait([] { return false; }, ms); }
    int next() {
        const int id = conn.next_request_id();
        req[id];  // errors for it are recorded from now on
        return id;
    }
    int mkt(const Contract& c, const QString& ticks, bool snapshot) {
        const int id = next();
        conn.send(encode_req_mkt_data(id, c, ticks, snapshot));
        return id;
    }
    int hist(const Contract& c, const QString& end, const QString& dur, const QString& bar, bool rth, bool keep = false) {
        const int id = next();
        conn.send(encode_req_historical_data(id, c, end, dur, bar, "TRADES", rth, 2, keep));
        return id;
    }
    // Waits for a history answer: the bars, or an error.
    bool hist_answer(int id, int ms = 60000) {
        return wait([&] { return req[id].hist_done || !req[id].errors.isEmpty(); }, ms);
    }
};

struct Report {
    QStringList lines;
    void section(const QString& title) { lines << "" << "### " + title << "" << "| Question | Result | Detail |" << "|---|---|---|"; }
    void row(const QString& q, const QString& result, const QString& detail = {}) {
        auto esc = [](QString s) { return s.replace('|', '/').replace('\n', ' '); };
        lines << QString("| %1 | %2 | %3 |").arg(esc(q), esc(result), esc(detail));
    }
    void note(const QString& s) { lines << s; }
};

QDateTime new_york(qint64 ms) { return QDateTime::fromMSecsSinceEpoch(ms, QTimeZone("America/New_York")); }

}  // namespace

TEST_CASE("measurements for decision 0009 against a real paper TWS or Gateway", "[.ib-measure]") {
    const int port = qEnvironmentVariableIntValue("SWA_IB_LIVE_PORT");
    if (port <= 0) SKIP("SWA_IB_LIVE_PORT is not set");
    Probe p;
    Connection::Options o;
    o.client_id = 98;
    p.conn.open("127.0.0.1", quint16(port), o);
    REQUIRE(p.wait([&] { return p.ready; }, 15000));
    for (const QString& a : p.conn.accounts()) REQUIRE(a.startsWith("DU"));  // paper accounts only

    Report rep;
    const QDateTime ny = new_york(QDateTime::currentMSecsSinceEpoch());
    const int minute = ny.time().hour() * 60 + ny.time().minute();
    const bool weekday = ny.date().dayOfWeek() <= 5;
    const bool regular = weekday && minute >= 9 * 60 + 30 && minute < 16 * 60;
    const bool extended = weekday && minute >= 4 * 60 && minute < 20 * 60;
    rep.note(QString("## IB measurements, %1 New York time").arg(ny.toString("yyyy-MM-dd HH:mm")));
    rep.note(QString("Server version %1, %2 account(s), %3 session. Holidays are not detected: check the date.")
                 .arg(p.conn.server_version())
                 .arg(p.conn.accounts().size())
                 .arg(regular ? "regular" : extended ? "extended-hours" : "closed"));

    // ---------------------------------------------------------------- entitlement and the market data type
    rep.section("Market data type and entitlement");
    p.conn.send(encode_req_market_data_type(1));
    const int aapl = p.mkt(stock("AAPL"), "233", false);
    p.wait([&] { return p.req[aapl].md_type != 0 || p.req[aapl].refused_code(); }, 8000);
    p.pause(2000);
    const int live_type = p.req[aapl].md_type;
    const bool realtime = live_type == 1 || live_type == 2;
    rep.row("Real-time stock data for the API (AAPL, type 1 asked)",
            realtime ? "yes" : live_type ? QString("no: the server answered type %1").arg(live_type) : "no answer",
            p.req[aapl].error_text());
    if (realtime) {
        p.conn.send(encode_req_market_data_type(3));
        const int ticks_before = p.req[aapl].ticks;
        p.pause(1500);
        const int msft = p.mkt(stock("MSFT"), "233", false);
        p.wait([&] { return p.req[msft].md_type != 0; }, 8000);
        p.pause(regular ? 5000 : 1500);
        const bool still_flowing = p.req[aapl].ticks > ticks_before;
        rep.row("Effect of reqMarketDataType(3) on a subscription made before it",
                p.req[aapl].md_type == live_type ? "stays real-time" : QString("changed to type %1").arg(p.req[aapl].md_type),
                regular ? (still_flowing ? "ticks kept coming" : "no ticks after the switch") : "market not open: ticks not compared");
        rep.row("A new subscription after reqMarketDataType(3), where real-time is entitled",
                p.req[msft].md_type ? QString("type %1").arg(p.req[msft].md_type) : "no marketDataType message", p.req[msft].error_text());
        p.conn.send(encode_cancel_mkt_data(msft));
        p.conn.send(encode_req_market_data_type(1));
    } else {
        rep.row("Effect of reqMarketDataType(3) on real-time subscriptions", "not measured", "no real-time entitlement on this account");
        p.conn.send(encode_req_market_data_type(3));  // the rest runs on delayed data
    }
    p.conn.send(encode_cancel_mkt_data(aapl));
    p.pause(1000);

    // ---------------------------------------------------------------- market data lines
    rep.section("Market data lines");
    QList<int> open;
    QHash<int, QString> sym_of;
    int capacity = -1, skipped = 0;
    QString refusal_text;
    const int max_lines = qEnvironmentVariableIsSet("SWA_IB_MEASURE_MAX_LINES") ? qEnvironmentVariableIntValue("SWA_IB_MEASURE_MAX_LINES")
                                                                               : int(std::size(kSymbols)) - 2;
    QList<int> sent;
    for (int i = 0; i < max_lines && i < int(std::size(kSymbols)) - 2 && p.alive(); ++i) {
        const int id = p.mkt(stock(kSymbols[i]), "", false);
        sent << id;
        sym_of[id] = kSymbols[i];
        if ((i + 1) % 10 == 0) {
            p.pause(600);
            bool hit = false;
            for (int s : sent)
                if (p.req[s].refused_code() == 101) hit = true;
            if (hit) break;
        }
    }
    p.pause(3000);
    for (int s : sent) {
        const int code = p.req[s].refused_code();
        if (code == 0) open << s;
        else if (code == 101) {
            if (refusal_text.isEmpty()) refusal_text = p.req[s].error_text();
        } else
            ++skipped;
    }
    const bool hit_limit = !refusal_text.isEmpty();
    capacity = int(open.size());
    rep.row("Lines held when IB refuses with error 101", hit_limit ? QString::number(capacity) : QString("at least %1 (no refusal)").arg(capacity),
            hit_limit ? refusal_text + (skipped ? QString("; %1 symbol(s) refused for other reasons").arg(skipped) : QString())
                      : QString("%1 requested").arg(sent.size()));
    const Contract spare1 = stock(kSymbols[std::size(kSymbols) - 1]), spare2 = stock(kSymbols[std::size(kSymbols) - 2]);
    if (hit_limit && !open.isEmpty()) {
        // With every line in use: which other requests need a line of their own?
        const int snap = p.mkt(spare1, "", true);
        p.wait([&] { return p.req[snap].snapshot_end || p.req[snap].refused_code(); }, 12000);
        rep.row("Does a snapshot need a free line?",
                p.req[snap].refused_code() == 101 ? "yes: refused with 101 while every line was in use"
                : p.req[snap].snapshot_end      ? "no: answered while every line was in use"
                                                : "unclear: no answer within 12 s",
                p.req[snap].error_text());
        const QString held = sym_of.value(open.first());
        const int tbt = p.next();
        p.conn.send(encode_req_tick_by_tick(tbt, stock(held), "AllLast", 0, false));
        p.pause(4000);
        rep.row("Does tick-by-tick need a free line?",
                p.req[tbt].refused_code() == 101 ? "yes: refused with 101 while every line was in use"
                : p.req[tbt].refused_code()      ? "unclear: refused for another reason"
                                                 : "no: accepted while every line was in use",
                p.req[tbt].error_text() + (p.req[tbt].tbt ? QString(" (%1 ticks)").arg(p.req[tbt].tbt) : QString()));
        p.conn.send(encode_cancel_tick_by_tick(tbt));
        const int keep = p.hist(spare2, "", "1800 S", "1 min", false, true);
        p.hist_answer(keep, 20000);
        p.pause(1000);
        rep.row("Does keepUpToDate need a free line?",
                p.req[keep].refused_code() == 101 ? "yes: refused with 101 while every line was in use"
                : p.req[keep].refused_code()      ? "unclear: refused for another reason"
                : p.req[keep].hist_done           ? "no: answered while every line was in use"
                                                  : "unclear: no answer within 20 s",
                p.req[keep].error_text());
        p.conn.send(encode_cancel_historical_data(keep));
    } else {
        rep.row("Line use of snapshots, tick-by-tick and keepUpToDate", "not measured", "the line limit was not reached");
    }
    for (int s : open) p.conn.send(encode_cancel_mkt_data(s));
    p.pause(3000);

    // ---------------------------------------------------------------- tick-by-tick limit
    rep.section("Tick-by-tick");
    QList<int> tbts;
    int tbt_ok = 0;
    QString tbt_refusal;
    for (int i = 0; i < 12 && p.alive(); ++i) {
        const int id = p.next();
        p.conn.send(encode_req_tick_by_tick(id, stock(kSymbols[i]), "AllLast", 0, false));
        tbts << id;
        p.pause(700);
        if (p.req[id].refused_code()) {  // 10190 is the limit; another code (no entitlement) is reported as it is
            tbt_refusal = p.req[id].error_text();
            break;
        }
        ++tbt_ok;
    }
    p.pause(regular ? 4000 : 1000);
    int tbt_ticks = 0;
    for (int id : tbts) tbt_ticks += p.req[id].tbt;
    rep.row("Tick-by-tick subscriptions accepted before a refusal",
            tbt_refusal.isEmpty() ? QString("at least %1 (no refusal)").arg(tbt_ok) : QString::number(tbt_ok),
            tbt_refusal.isEmpty() ? QString() : tbt_refusal);
    rep.row("Tick-by-tick messages received (layout check)", QString::number(tbt_ticks),
            regular ? (tbt_ticks ? "the tickByTick layout decoded" : "none during regular hours") : "market not open");
    for (int id : tbts) p.conn.send(encode_cancel_tick_by_tick(id));
    p.pause(1000);

    // ---------------------------------------------------------------- history: maximum durations and bar formats
    rep.section("History");
    struct Ladder {
        QString bar;
        QStringList durations;
    };
    const QList<Ladder> ladders = {{"1 min", {"1 D", "2 D", "5 D", "7 D", "10 D", "14 D", "30 D"}},
                                   {"5 mins", {"10 D", "30 D", "60 D", "90 D", "180 D"}},
                                   {"1 hour", {"30 D", "90 D", "180 D", "1 Y", "2 Y"}},
                                   {"1 day", {"1 Y", "5 Y", "10 Y", "20 Y", "30 Y"}}};
    QString daily_format, minute_gap_detail;
    QList<HistoricalBar> two_days_m1;
    for (const auto& l : ladders) {
        QString longest, refused;
        for (const QString& d : l.durations) {
            if (!p.alive()) break;
            const int id = p.hist(stock("AAPL"), "", d, l.bar, false);
            const bool answered = p.hist_answer(id, 90000);
            if (!answered) {
                refused = d + ": no answer within 90 s";
                break;
            }
            if (p.req[id].refused_code()) {
                refused = d + ": " + p.req[id].error_text();
                break;
            }
            longest = QString("%1 (%2 bars)").arg(d).arg(p.req[id].bars.size());
            if (l.bar == "1 day" && daily_format.isEmpty() && !p.req[id].bars.isEmpty()) daily_format = p.req[id].bars.first().time;
            if (l.bar == "1 min" && d == "2 D") two_days_m1 = p.req[id].bars;
            p.pause(2500);  // well inside IB's pacing (60 requests in 10 minutes)
        }
        rep.row("Longest duration accepted for " + l.bar + " (TRADES, extended hours)", longest.isEmpty() ? "none" : longest,
                refused.isEmpty() ? "no refusal up to the last step" : "first refusal: " + refused);
    }
    rep.row("Daily bar time with formatDate 2", daily_format.isEmpty() ? "not seen" : daily_format,
            daily_format.size() == 8 ? "yyyyMMdd" : "epoch seconds or other");
    {
        // Empty minutes: IB omits a minute without trades if consecutive bars skip minutes inside a session.
        int gaps = 0, missing = 0;
        QString example;
        for (int i = 1; i < two_days_m1.size(); ++i) {
            const qint64 a = two_days_m1[i - 1].time.toLongLong(), b = two_days_m1[i].time.toLongLong();
            const qint64 step = b - a;
            if (step > 60 && step < 4 * 3600) {  // longer: the overnight break
                ++gaps;
                missing += int(step / 60 - 1);
                if (example.isEmpty()) example = new_york(a * 1000).toString("MM-dd HH:mm") + " to " + new_york(b * 1000).toString("HH:mm");
            }
        }
        rep.row("Does IB omit 1-minute bars without trades? (AAPL, 2 days, extended hours)",
                two_days_m1.isEmpty() ? "not measured" : gaps ? "yes" : "no gaps seen",
                two_days_m1.isEmpty() ? "no 2-day answer" : QString("%1 gap(s), %2 minute(s) missing; first %3").arg(gaps).arg(missing).arg(example));
    }

    // ---------------------------------------------------------------- volume units
    {
        // The last complete day: its daily bar against the sum of its regular-hours 1-minute bars.
        const int d1 = p.hist(stock("AAPL"), "", "5 D", "1 day", true);
        p.hist_answer(d1);
        p.pause(2500);
        const int m1 = p.hist(stock("AAPL"), "", "2 D", "1 min", true);
        p.hist_answer(m1);
        const QString today = ny.toString("yyyyMMdd");
        HistoricalBar day;
        for (const auto& b : p.req[d1].bars)
            if (b.time != today) day = b;  // the newest day that is not today
        double minutes = 0;
        int counted = 0;
        for (const auto& b : p.req[m1].bars)
            if (new_york(b.time.toLongLong() * 1000).toString("yyyyMMdd") == day.time && b.volume > 0) {
                minutes += b.volume;
                ++counted;
            }
        rep.section("Volume units");
        rep.row("Daily volume of the last complete day (AAPL, regular hours)", day.time.isEmpty() ? "not measured" : QString("%1 on %2").arg(day.volume, 0, 'f', 0).arg(day.time),
                "compare with a public source for that day: equal means shares, 1/100 means round lots");
        rep.row("Daily bar volume / sum of its 1-minute bars", minutes > 0 ? QString::number(day.volume / minutes, 'f', 3) : "not measured",
                QString("%1 one-minute bars summed").arg(counted));
        // Tick 8 (day volume) from a snapshot, against today's regular-hours 1-minute bars.
        const int snap = p.mkt(stock("AAPL"), "", true);
        p.wait([&] { return p.req[snap].snapshot_end || p.req[snap].refused_code(); }, 12000);
        double today_minutes = 0;
        for (const auto& b : p.req[m1].bars)
            if (new_york(b.time.toLongLong() * 1000).toString("yyyyMMdd") == today && b.volume > 0) today_minutes += b.volume;
        const double t8 = p.req[snap].sizes.value(8, p.req[snap].sizes.value(74, -1));  // 74: delayed volume
        rep.row("Tick 8 day volume / sum of today's 1-minute bars",
                t8 > 0 && today_minutes > 0 ? QString::number(t8 / today_minutes, 'f', 3) : "not measured",
                t8 > 0 ? QString("tick volume %1").arg(t8, 0, 'f', 0) : "no volume tick (market closed or no answer)");
        p.pause(2500);
    }

    // ---------------------------------------------------------------- split adjustment
    {
        // NVDA split 10-for-1, effective 10 June 2024: the 7 June close was about 1,209 unadjusted, about 121 adjusted.
        const int id = p.hist(stock("NVDA"), "20240614-21:00:00", "2 W", "1 day", true);
        p.hist_answer(id);
        double close = -1;
        for (const auto& b : p.req[id].bars)
            if (b.time == "20240607") close = b.close;
        rep.section("Split adjustment");
        rep.row("NVDA close on 2024-06-07 in TRADES history (split 10:1 on 2024-06-10)",
                close < 0 ? "not measured" : close < 400 ? "adjusted" : "not adjusted",
                close < 0 ? p.req[id].error_text() : QString::number(close, 'f', 2));
        p.pause(2500);
    }

    // ---------------------------------------------------------------- keepUpToDate updates
    rep.section("keepUpToDate");
    if (extended) {
        const int id = p.hist(stock("SPY"), "", "1800 S", "1 min", false, true);
        p.hist_answer(id, 20000);
        p.wait([&] { return p.req[id].updates.size() >= 2; }, 75000);
        const auto& u = p.req[id].updates;
        rep.row("historicalDataUpdate time field", u.isEmpty() ? "not seen in 75 s" : u.first().time,
                u.isEmpty() ? p.req[id].error_text() : QString("%1 update(s); bar count field %2").arg(u.size()).arg(u.first().count));
        p.conn.send(encode_cancel_historical_data(id));
    } else {
        rep.row("historicalDataUpdate time field", "not measured", "outside US trading hours (04:00-20:00 New York)");
    }

    // ---------------------------------------------------------------- options (Phase 6)
    rep.section("Options (Phase 6)");
    {
        const int cd = p.next();
        p.conn.send(encode_req_contract_data(cd, stock("AAPL")));
        p.wait([&] { return p.req[cd].details_end || p.req[cd].refused_code(); }, 15000);
        const qint64 con_id = p.req[cd].details.isEmpty() ? 0 : p.req[cd].details.first().contract.con_id;
        const int sd = p.next();
        if (con_id) p.conn.send(encode_req_sec_def_opt_params(sd, "AAPL", "", "STK", con_id));
        p.wait([&] { return p.req[sd].opt_end || p.req[sd].refused_code(); }, 15000);
        // Underlying price: the last daily close.
        const int px = p.hist(stock("AAPL"), "", "6 D", "1 day", true);  // not identical to the volume request (IB paces identical ones)
        p.hist_answer(px);
        const double last = p.req[px].bars.isEmpty() ? 0 : p.req[px].bars.last().close;
        OptionParams smart;
        for (const auto& o : p.req[sd].opt)
            if (o.exchange == "SMART" && o.trading_class == "AAPL") smart = o;
        QString expiry;
        const QString week = ny.date().addDays(7).toString("yyyyMMdd");
        QStringList exps = smart.expirations;
        std::sort(exps.begin(), exps.end());
        for (const auto& e : exps)
            if (e >= week) {
                expiry = e;
                break;
            }
        double strike = 0;
        for (double s : smart.strikes)
            if (strike == 0 || std::fabs(s - last) < std::fabs(strike - last)) strike = s;
        rep.row("Option parameters for AAPL on SMART", smart.expirations.isEmpty() ? "none" : QString("%1 expiries, %2 strikes").arg(smart.expirations.size()).arg(smart.strikes.size()),
                expiry.isEmpty() ? "no expiry a week out" : QString("using %1 %2 C").arg(expiry).arg(strike));
        if (!expiry.isEmpty() && strike > 0 && p.alive()) {
            Contract c;
            c.symbol = "AAPL";
            c.sec_type = "OPT";
            c.last_trade_or_month = expiry;
            c.strike = strike;
            c.right = "C";
            c.multiplier = "100";
            c.exchange = "SMART";
            c.currency = "USD";
            c.trading_class = "AAPL";
            auto types = [](const Req& q) {
                QStringList s;
                for (auto it = q.prices.begin(); it != q.prices.end(); ++it) s << QString("p%1").arg(it.key());
                for (auto it = q.sizes.begin(); it != q.sizes.end(); ++it) s << QString("s%1=%2").arg(it.key()).arg(it.value(), 0, 'f', 0);
                for (auto it = q.generics.begin(); it != q.generics.end(); ++it) s << QString("g%1").arg(it.key());
                for (int g : q.greek_types) s << QString("greeks%1").arg(g);
                return s.join(" ");
            };
            const int stream = p.mkt(c, "100,101,106", false);
            p.pause(10000);
            rep.row("Streaming option with generic ticks 100,101,106: tick types received", types(p.req[stream]).isEmpty() ? "none" : types(p.req[stream]),
                    p.req[stream].error_text() + " (open interest: sizes 27/28 or 22; s = size, p = price, greeks = tickOptionComputation)");
            p.conn.send(encode_cancel_mkt_data(stream));
            p.pause(500);
            const int snap = p.mkt(c, "", true);
            p.wait([&] { return p.req[snap].snapshot_end || p.req[snap].refused_code(); }, 12000);
            rep.row("Option snapshot (no generic ticks): tick types received", types(p.req[snap]).isEmpty() ? "none" : types(p.req[snap]),
                    (p.req[snap].snapshot_end ? "tickSnapshotEnd seen" : "no tickSnapshotEnd") + QString(" ") + p.req[snap].error_text());
            const int und = p.mkt(stock("AAPL"), "100,101,104,106", false);
            p.pause(6000);
            rep.row("Underlying with generic ticks 100,101,104,106: tick types received", types(p.req[und]).isEmpty() ? "none" : types(p.req[und]),
                    p.req[und].error_text());
            p.conn.send(encode_cancel_mkt_data(und));
        }
    }

    rep.section("Connection");
    rep.row("Connection stayed open with every frame decoded", p.alive() ? "yes" : "no", p.closed_why);
    if (!p.notices.isEmpty()) rep.note("\nNotices: " + p.notices.mid(0, 12).join("; "));
    const QString text = rep.lines.join("\n") + "\n";
    std::cout << "\n" << text.toStdString() << std::endl;
    if (const QString out = qEnvironmentVariable("SWA_IB_MEASURE_OUT"); !out.isEmpty()) {
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) f.write(text.toUtf8());
    }
    INFO("connection closed: " << p.closed_why.toStdString());
    CHECK(p.alive());
    p.conn.close();
}
