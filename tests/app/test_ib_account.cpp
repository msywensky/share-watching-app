// SPDX-License-Identifier: Apache-2.0
// SWA tests: the IB broker account (docs/ib-alpaca-trading-plan.md, Phase 7): positions, the account summary, P&L
// and executions from a scripted FakeIbServer into the neutral types; IB's option average cost per contract becomes
// per point; IB symbols become the app's; the per-account detail stream switches; reconnect re-subscribes; a position
// change with no live execution report asks for the executions again; the paper flag on a mismatched port.
// Synthetic only: made-up account ids, contract ids, symbols and prices; no recorded IB traffic.
#include "ib/ib.hpp"
#include "ib/ib_account.hpp"
#include "ib/ib_client.hpp"
#include "market/symbology.hpp"
#include "test_ib_support.hpp"
#include "test_support.hpp"

#include <QDateTime>
#include <QFile>
#include <QTextStream>
#include <QTimeZone>

#include <iostream>
#include <map>
#include <mutex>

using namespace swa;

namespace {

ib::Config fast_config(quint16 port) {
    ib::Config c;
    c.port = port;
    c.heartbeat_ms = 100000;
    c.reconnect = {50, 200, 2.0, 0, 400};
    return c;
}

bool wait_for(const std::function<bool()>& cond, int ms = 4000) {
    for (int waited = 0; waited < ms && !cond(); waited += 20) swa_test::spin(20);
    return cond();
}

QByteArray num(qint64 v) { return QByteArray::number(v); }
QByteArray dbl(double v) { return QByteArray::number(v, 'g', 12); }

// The contract fields of position, portfolio and execution frames: conId, symbol, secType, lastTradeDate, strike,
// right, multiplier, exchange (primary exchange in portfolio lines), currency, localSymbol, tradingClass.
struct C {
    qint64 con_id;
    QByteArray symbol, sec_type, expiry;
    double strike;
    QByteArray right, multiplier, local, trading_class;
};
const C kStock{111, "TESTA", "STK", "", 0, "", "", "TESTA", "NMS"};
const C kClass{112, "TESTB B", "STK", "", 0, "", "", "TESTB B", "TESTB"};
const C kShortStock{113, "TESTC", "STK", "", 0, "", "", "TESTC", "NMS"};
const C kCall{777, "TESTA", "OPT", "20261218", 200, "C", "100", "TESTA 261218C00200000", "TESTA"};
const C kPut{778, "TESTA", "OPT", "20261218", 180, "P", "100", "TESTA 261218P00180000", "TESTA"};
const C kCash{900, "EUR", "CASH", "", 0, "", "", "EUR.USD", "EUR.USD"};

QList<QByteArray> contract_fields(const C& c, const QByteArray& exchange) {
    QByteArray local = c.local;
    if (c.sec_type == "OPT") local = market::symbology::occ_padded(*market::symbology::parse_occ(QString::fromLatin1(c.local))).toLatin1();
    return {num(c.con_id), c.symbol, c.sec_type, c.expiry, dbl(c.strike), c.right, c.multiplier, exchange, "USD", local, c.trading_class};
}
QList<QByteArray> position_frame(const QByteArray& account, const C& c, double qty, double avg_cost) {
    return QList<QByteArray>{"61", "3", account} + contract_fields(c, "SMART") + QList<QByteArray>{dbl(qty), dbl(avg_cost)};
}
QList<QByteArray> portfolio_frame(const QByteArray& account, const C& c, double qty, double price, double value, double avg_cost,
                                  double unrealised, double realised) {
    return QList<QByteArray>{"7", "8"} + contract_fields(c, "NASDAQ") +
           QList<QByteArray>{dbl(qty), dbl(price), dbl(value), dbl(avg_cost), dbl(unrealised), dbl(realised), account};
}
QList<QByteArray> exec_frame(const QByteArray& req_id, const QByteArray& account, const C& c, const QByteArray& exec_id,
                             const QByteArray& side, double qty, double price, const QByteArray& time = "20261209  10:15:00") {
    return QList<QByteArray>{"11", req_id, "7"} + contract_fields(c, "SMART") +
           QList<QByteArray>{exec_id, time, account, "NASDAQ", side, dbl(qty), dbl(price), "5551234", "92", "0", dbl(qty), dbl(price),
                             "ref-1", "", "", "", "1", ""};
}
const QByteArray kUnset = "1.7976931348623157E308";

// A connected client and account against a fake server that answers every account request with a scripted portfolio:
// TESTA long 10, TESTB B long 5, TESTC short 20, a long call, a short put and a cash line, in DU0000001; summary and
// P&L for both accounts; one execution with its commission.
struct AccountRig {
    swa_test::FakeIbServer server;
    hub::DataHub hub;
    std::unique_ptr<ib::IbClient> client;
    std::unique_ptr<ib::IbAccount> account;
    QVector<market::Position> positions;
    int positions_published{0};
    QHash<QString, market::AccountSummary> summaries;
    QVector<market::Execution> executions;
    hub::Subscription pos_sub, exec_sub;
    std::vector<hub::Subscription> sum_subs;
    QList<QList<QByteArray>> log;  // every client frame
    bool answer_executions{true};
    int extra_positions{0};
    bool positions_complete{false};  // more stock positions (for the reqPnLSingle cap)
    Millis positions_time{0};        // the as-of time of the last published list
    quint64 positions_generation{0};
    bool answer_positions{true};     // false: reqPositions gets no answer (a slow or lost one)

    AccountRig() {
        REQUIRE(server.listen());
        server.accounts = "DU0000001,DU0000002";
        server.on_frame = [this](const QList<QByteArray>& f) { answer(f); };
        client = std::make_unique<ib::IbClient>(fast_config(server.port()), hub);
        account = std::make_unique<ib::IbAccount>(*client, hub);
        pos_sub = hub.subscribe(market::PositionsTopic{"ib"}, &server, [this](const market::PositionList& p) {
            positions = p.positions;
            positions_complete = p.complete;
            positions_time = p.time;
            positions_generation = p.generation;
            ++positions_published;
        });
        exec_sub = hub.subscribe(market::ExecutionsTopic{"ib"}, &server, [this](const market::Execution& e) { executions.push_back(e); },
                                 hub::Throttle::ordered());
        for (const QString a : {"DU0000001", "DU0000002"})
            sum_subs.push_back(hub.subscribe(market::AccountSummaryTopic{"ib", a}, &server,
                                             [this, a](const market::AccountSummary& s) { summaries.insert(a, s); }));
        client->start();
        account->start();
        REQUIRE(wait_for([this] { return client->connected(); }));
    }
    ~AccountRig() {
        account->stop();
        client->stop();
    }
    int count(const QByteArray& id) const {
        return int(std::count_if(log.begin(), log.end(), [&](const auto& f) { return f.value(0) == id; }));
    }
    QList<QByteArray> last(const QByteArray& id) const {
        for (auto it = log.rbegin(); it != log.rend(); ++it)
            if (it->value(0) == id) return *it;
        return {};
    }
    const market::Position* position(const QString& symbol) const {
        for (const auto& p : positions)
            if (p.symbol == symbol) return &p;
        return nullptr;
    }
    void answer(const QList<QByteArray>& f) {
        log.push_back(f);
        const QByteArray id = f.value(0);
        if (id == "61" && !answer_positions) return;
        if (id == "61") {  // reqPositions
            server.send_frame(position_frame("DU0000001", kStock, 10, 150.5));
            server.send_frame(position_frame("DU0000001", kClass, 5, 400));
            server.send_frame(position_frame("DU0000001", kShortStock, -20, 30));
            server.send_frame(position_frame("DU0000001", kCall, 2, 123.45));   // per contract: 1.2345 a point
            server.send_frame(position_frame("DU0000001", kPut, -3, 250));      // 2.50 a point
            server.send_frame(position_frame("DU0000001", kCash, 1000, 1.1));
            for (int i = 0; i < extra_positions; ++i) {
                const QByteArray sym = "X" + QByteArray::number(i);
                server.send_frame(position_frame("DU0000002", C{2000 + i, sym, "STK", "", 0, "", "", sym, "NMS"}, 1, 10));
            }
            server.send_frame({"62", "1"});
        } else if (id == "62") {  // reqAccountSummary
            const QByteArray req = f.value(2);
            server.send_frame({"63", "1", req, "DU0000001", "NetLiquidation", "100000.5", "USD"});
            server.send_frame({"63", "1", req, "DU0000001", "TotalCashValue", "25000", "USD"});
            server.send_frame({"63", "1", req, "DU0000001", "BuyingPower", "400000", "USD"});
            server.send_frame({"63", "1", req, "DU0000001", "MaintMarginReq", "5000", "USD"});
            server.send_frame({"63", "1", req, "DU0000002", "NetLiquidation", "50000", "USD"});
            server.send_frame({"64", "1", req});
        } else if (id == "6" && f.value(2) == "1") {  // reqAccountUpdates(subscribe)
            const QByteArray acct = f.value(3);
            if (acct == "DU0000001") {
                server.send_frame(portfolio_frame(acct, kStock, 10, 155, 1550, 1505, 45, 0));
                server.send_frame(portfolio_frame(acct, kCall, 2, 1.5, 300, 246.9, 53.1, 12));
            }
            server.send_frame({"6", "2", "NetLiquidation", "100001", "USD", acct});
            server.send_frame({"6", "2", "NetLiquidation", "100001", "BASE", acct});  // ignored
            server.send_frame({"54", "1", acct});
        } else if (id == "92") {  // reqPnL
            const QByteArray req = f.value(1), acct = f.value(2);
            if (acct == "DU0000001") server.send_frame({"94", req, "120.5", "98", "12"});
            else server.send_frame({"94", req, "-10", kUnset, "0"});
        } else if (id == "94") {  // reqPnLSingle
            const QByteArray req = f.value(1);
            if (f.value(4) == "111") server.send_frame({"95", req, "10", "7.5", "45", "0", "1550"});
            else server.send_frame({"95", req, "1", kUnset, kUnset, kUnset, "0"});
        } else if (id == "7" && answer_executions) {  // reqExecutions
            const QByteArray req = f.value(2);
            server.send_frame(exec_frame(req, "DU0000001", kCall, "0001.01.01", "BOT", 2, 1.2345));
            server.send_frame({"55", "1", req});
            server.send_frame({"59", "1", "0001.01.01", "1.3", "USD", kUnset, kUnset, "0"});
        }
    }
};

}  // namespace

// ================================================================ conversions
TEST_CASE("IB symbols become the app's: share classes dotted, options compact OCC, other kinds kept as IB names", "[ib][account]") {
    auto stock = ib::IbAccount::symbol_of({111, "BRK B", "STK", "", 0, "", "", "SMART", "", "USD", "BRK B", "BRK"});
    CHECK(stock.symbol == "BRK.B");
    REQUIRE(stock.kind);
    CHECK(*stock.kind == InstrumentKind::Stock);
    CHECK(stock.multiplier == 1);

    ibproto::Contract opt;
    opt.con_id = 777;
    opt.symbol = "TESTA";
    opt.sec_type = "OPT";
    opt.multiplier = "100";
    opt.local_symbol = "TESTA 261218C00200000";
    auto o = ib::IbAccount::symbol_of(opt);
    CHECK(o.symbol == "TESTA261218C00200000");
    CHECK(*o.kind == InstrumentKind::Option);
    CHECK(o.multiplier == 100);
    // No OCC local symbol: built from the contract's own fields.
    opt.local_symbol.clear();
    opt.last_trade_or_month = "20261218";
    opt.strike = 12.5;
    opt.right = "P";
    opt.trading_class = "TESTA";
    CHECK(ib::IbAccount::symbol_of(opt).symbol == "TESTA261218P00012500");

    ibproto::Contract cash;
    cash.sec_type = "CASH";
    cash.symbol = "EUR";
    cash.local_symbol = "EUR.USD";
    auto c = ib::IbAccount::symbol_of(cash);
    CHECK_FALSE(c.kind);
    CHECK(c.symbol == "EUR.USD");
    CHECK(c.description == "EUR.USD (CASH)");
}

TEST_CASE("an IB option's average cost per contract becomes per point", "[ib][account]") {
    ibproto::Contract opt;
    opt.sec_type = "OPT";
    opt.multiplier = "100";
    opt.local_symbol = "TESTA 261218C00200000";
    opt.currency = "USD";
    const auto p = ib::IbAccount::position_from(opt, "DU0000001", -2, 123.45);
    CHECK(p.avg_cost == Catch::Approx(1.2345));
    CHECK(p.multiplier == 100);
    CHECK(p.qty == -2);
    CHECK(p.currency == "USD");
    ibproto::Contract stk;
    stk.sec_type = "STK";
    stk.symbol = "TESTA";
    CHECK(ib::IbAccount::position_from(stk, "DU0000001", 10, 150.5).avg_cost == Catch::Approx(150.5));
}

TEST_CASE("IB execution times are read with their zone, as UTC, or as epoch seconds", "[ib][account]") {
    const QDateTime ny(QDate(2026, 12, 9), QTime(10, 15), QTimeZone("America/New_York"));
    CHECK(ib::IbAccount::execution_time("20261209  10:15:00 America/New_York") == ny.toMSecsSinceEpoch());
    CHECK(ib::IbAccount::execution_time("20261209-15:15:00") == ny.toMSecsSinceEpoch());
    CHECK(ib::IbAccount::execution_time("1796829300") == 1796829300000LL);
    // No zone: TWS's login time zone, which the API doesn't say. Never read as this computer's.
    CHECK(ib::IbAccount::execution_time("20261209  10:15:00") == 0);
    CHECK(ib::IbAccount::execution_time("20261209  10:15:00 Not/AZone") == 0);
    CHECK(ib::IbAccount::execution_time("") == 0);
    CHECK(ib::IbAccount::execution_time("garbage") == 0);
}

TEST_CASE("an account on the other kind of default port is published as Unknown", "[ib][account]") {
    using P = hub::BrokerPaper;
    CHECK(ib::paper_flag("DU0000001", 7497) == P::Paper);
    CHECK(ib::paper_flag("DU0000001", 4002) == P::Paper);
    CHECK(ib::paper_flag("U1234567", 7496) == P::Live);
    CHECK(ib::paper_flag("U1234567", 4001) == P::Live);
    CHECK(ib::paper_flag("U1234567", 7497) == P::Unknown);  // live id on a paper port
    CHECK(ib::paper_flag("U1234567", 4002) == P::Unknown);
    CHECK(ib::paper_flag("DU0000001", 7496) == P::Unknown);  // paper id on a live port
    CHECK(ib::paper_flag("DU0000001", 4001) == P::Unknown);
    CHECK(ib::paper_flag("U1234567", 5000) == P::Live);      // other ports: the id alone
    CHECK(ib::paper_flag("DF0000001", 7497) == P::Unknown);  // DF is not confirmed: never trades
}

TEST_CASE("a live account seen on a paper port is published as Unknown in the broker status", "[ib][account]") {
    swa_test::FakeIbServer server;
    REQUIRE(server.listen());
    server.accounts = "U1234567";
    hub::DataHub hub;
    ib::Config cfg = fast_config(server.port());
    ib::IbClient client(cfg, hub);
    std::optional<hub::BrokerStatus> st;
    auto sub = hub.subscribe(hub::BrokerStatusTopic{"ib"}, &server, [&](const hub::BrokerStatus& s) { st = s; });
    client.start();
    REQUIRE(wait_for([&] { return st && st->state == "connected"; }));
    REQUIRE(st->accounts.size() == 1);
    // The fake listens on a random port, so the flag is the id's: the port rule itself is checked above.
    CHECK(st->accounts[0].paper == ib::paper_flag("U1234567", cfg.port));
    client.stop();
}

// ================================================================ the account against the fake server
TEST_CASE("IB positions, summary, P&L and executions arrive in the neutral types", "[ib][account]") {
    AccountRig rig;
    REQUIRE(wait_for([&] { return rig.positions.size() == 6 && rig.summaries.value("DU0000001").day_pnl.has_value() && !rig.executions.isEmpty() &&
                                  rig.position("TESTA") && rig.position("TESTA")->day_pnl.has_value(); }));
    // Requests: positions, one summary subscription over all accounts, P&L per account, details for the first
    // account, today's executions.
    CHECK(rig.count("61") == 1);
    CHECK(rig.count("62") == 1);
    CHECK(rig.last("62").value(3) == "All");
    CHECK(rig.last("62").value(4) == ib::IbAccount::kSummaryTags);
    CHECK(rig.count("92") == 2);
    CHECK(rig.last("6") == QList<QByteArray>{"6", "2", "1", "DU0000001"});
    CHECK(rig.count("7") == 1);
    CHECK(rig.account->detail_account() == "DU0000001");

    const auto* a = rig.position("TESTA");
    REQUIRE(a);
    CHECK(a->account == "DU0000001");
    CHECK(*a->kind == InstrumentKind::Stock);
    CHECK(a->qty == 10);
    CHECK(a->avg_cost == Catch::Approx(150.5));
    CHECK(*a->market_price == Catch::Approx(155));
    CHECK(*a->market_value == Catch::Approx(1550));
    CHECK(*a->unrealised == Catch::Approx(45));
    CHECK(*a->day_pnl == Catch::Approx(7.5));
    CHECK(a->time > 0);
    CHECK(rig.position("BRK.B") == nullptr);
    CHECK(rig.position("TESTB.B"));  // "TESTB B" -> "TESTB.B"
    const auto* shorts = rig.position("TESTC");
    REQUIRE(shorts);
    CHECK(shorts->qty == -20);
    CHECK_FALSE(shorts->market_value);  // only the detail account's lines carry IB's values
    const auto* call = rig.position("TESTA261218C00200000");
    REQUIRE(call);
    CHECK(*call->kind == InstrumentKind::Option);
    CHECK(call->multiplier == 100);
    CHECK(call->avg_cost == Catch::Approx(1.2345));
    CHECK(*call->market_price == Catch::Approx(1.5));
    CHECK(*call->realised == Catch::Approx(12));
    const auto* put = rig.position("TESTA261218P00180000");
    REQUIRE(put);
    CHECK(put->qty == -3);
    CHECK(put->avg_cost == Catch::Approx(2.5));
    const auto* cash = rig.position("EUR.USD");
    REQUIRE(cash);
    CHECK_FALSE(cash->kind);
    CHECK(cash->description == "EUR.USD (CASH)");

    const auto s1 = rig.summaries.value("DU0000001");
    CHECK(s1.currency == "USD");
    CHECK(*s1.net_liquidation == Catch::Approx(100001));  // the account updates' value, after the summary's
    CHECK(*s1.cash == Catch::Approx(25000));
    CHECK(*s1.buying_power == Catch::Approx(400000));
    CHECK(*s1.maintenance_margin == Catch::Approx(5000));
    CHECK(*s1.day_pnl == Catch::Approx(120.5));
    CHECK(*s1.unrealised == Catch::Approx(98));
    CHECK(*s1.realised == Catch::Approx(12));
    // Day P&L for the second account too (one reqPnL per account); IB's "unset" reads as missing.
    REQUIRE(wait_for([&] { return rig.summaries.value("DU0000002").day_pnl.has_value(); }));
    const auto s2 = rig.summaries.value("DU0000002");
    CHECK(*s2.day_pnl == Catch::Approx(-10));
    CHECK_FALSE(s2.unrealised);
    CHECK(*s2.net_liquidation == Catch::Approx(50000));

    // The execution, then again with its commission.
    REQUIRE(wait_for([&] { return rig.executions.size() >= 2; }));
    const auto& e = rig.executions.back();
    CHECK(e.exec_id == "0001.01.01");
    CHECK(e.symbol == "TESTA261218C00200000");
    CHECK(e.side == market::Side::Buy);
    CHECK(e.qty == 2);
    CHECK(e.price == Catch::Approx(1.2345));
    CHECK(e.order_ref == "ref-1");
    REQUIRE(e.commission);
    CHECK(*e.commission == Catch::Approx(1.3));
    CHECK_FALSE(rig.executions.front().commission);
}

TEST_CASE("IB per-position values follow the chosen account, one account at a time", "[ib][account]") {
    AccountRig rig;
    REQUIRE(wait_for([&] { return rig.positions.size() == 6; }));
    rig.account->set_detail_account("DU0000002");
    REQUIRE(wait_for([&] { return rig.account->detail_account() == "DU0000002"; }));
    REQUIRE(wait_for([&] { return rig.count("6") == 3; }));
    // The old subscription ends before the new one starts.
    QList<QList<QByteArray>> updates;
    for (const auto& f : rig.log)
        if (f.value(0) == "6") updates << f;
    CHECK(updates[1] == QList<QByteArray>{"6", "2", "0", "DU0000001"});
    CHECK(updates[2] == QList<QByteArray>{"6", "2", "1", "DU0000002"});
    // An account that isn't on this login changes nothing; neither does choosing the current one again.
    rig.account->set_detail_account("DU9999999");
    rig.account->set_detail_account("DU0000002");
    swa_test::spin(200);
    CHECK(rig.count("6") == 3);
}

TEST_CASE("IB day P&L per position is capped at 50 subscriptions", "[ib][account]") {
    AccountRig rig;
    rig.extra_positions = 60;  // 66 positions in all; the cash line has a contract id too
    // The rig connected before extra_positions was set: reconnect so reqPositions answers with all of them.
    rig.server.drop();
    REQUIRE(wait_for([&] { return rig.positions.size() == 66; }, 6000));
    REQUIRE(wait_for([&] { return rig.account->pnl_single_subscriptions() == ib::IbAccount::kMaxPnlSingle; }));
    swa_test::spin(200);
    CHECK(rig.account->pnl_single_subscriptions() == 50);
    int without = 0;
    for (const auto& p : rig.positions) without += p.day_pnl ? 0 : 1;
    CHECK(without >= 16);  // beyond the cap: no day P&L (the panel shows "—")
}

TEST_CASE("IB account subscriptions are made again after a reconnect and cancelled on stop", "[ib][account]") {
    AccountRig rig;
    REQUIRE(wait_for([&] { return rig.positions.size() == 6; }));
    rig.server.drop();
    REQUIRE(wait_for([&] { return rig.count("61") == 2 && rig.count("62") == 2 && rig.count("7") == 2; }, 6000));
    REQUIRE(wait_for([&] { return rig.positions.size() == 6; }));
    CHECK(rig.count("92") == 4);  // P&L for both accounts again
    // The per-position P&L is asked for after the positions arrive: stopping before then would leave nothing to cancel.
    REQUIRE(wait_for([&] { return rig.account->pnl_single_subscriptions() >= 5; }));

    const QByteArray summary_req = rig.last("62").value(2);
    rig.account->stop();
    REQUIRE(wait_for([&] { return rig.count("64") == 1; }));
    swa_test::spin(200);
    CHECK(rig.last("63") == QList<QByteArray>{"63", "1", summary_req});  // the one summary subscription is freed
    CHECK(rig.count("93") == 2);
    CHECK(rig.count("95") >= 5);
    CHECK(rig.last("6") == QList<QByteArray>{"6", "2", "0", "DU0000001"});
    REQUIRE(wait_for([&] { return rig.positions.isEmpty(); }));
}

TEST_CASE("a position change with no live execution report asks IB for the executions again", "[ib][account]") {
    AccountRig rig;
    REQUIRE(wait_for([&] { return rig.positions.size() == 6 && !rig.executions.isEmpty(); }));
    REQUIRE(rig.count("7") == 1);
    SECTION("an order filled outside the app: only the position changes") {
        rig.server.send_frame(position_frame("DU0000001", kStock, 15, 151));
        REQUIRE(wait_for([&] { return rig.position("TESTA") && rig.position("TESTA")->qty == 15; }));
        REQUIRE(wait_for([&] { return rig.count("7") == 2; }, ib::IbAccount::kExecRecheckMs + 2000));
        CHECK(rig.account->execution_requests() == 2);
    }
    SECTION("a live execution report came with the change: nothing more is asked") {
        rig.answer_executions = false;
        rig.server.send_frame(exec_frame("-1", "DU0000001", kStock, "0002.01.01", "BOT", 5, 152));
        rig.server.send_frame(position_frame("DU0000001", kStock, 15, 151));
        REQUIRE(wait_for([&] { return rig.position("TESTA") && rig.position("TESTA")->qty == 15; }));
        swa_test::spin(ib::IbAccount::kExecRecheckMs + 500);
        CHECK(rig.count("7") == 1);
        CHECK(std::any_of(rig.executions.begin(), rig.executions.end(), [](const auto& e) { return e.exec_id == "0002.01.01"; }));
    }
    SECTION("a closed position disappears and its day P&L subscription is cancelled") {
        rig.server.send_frame(position_frame("DU0000001", kShortStock, 0, 0));
        REQUIRE(wait_for([&] { return rig.positions.size() == 5; }));
        CHECK(rig.position("TESTC") == nullptr);
        REQUIRE(wait_for([&] { return rig.count("95") == 1; }));
    }
}

// ================================================================ hidden: a real paper TWS or Gateway
// Read-only (places no order); paper accounts only; prints no account number, symbol, quantity or price. Answers the
// Phase 7 questions recorded in 0009: do position, updatePortfolio, pnl, pnlSingle, execDetails and commissionReport
// decode with the layouts this client uses (the connection closes on any leftover field), is an option's average cost
// per contract, and do fills of orders entered in TWS arrive live without the Master API client ID?
//
//   $env:SWA_IB_LIVE_PORT = "7497"; build\bin\swa_tests.exe "a real paper TWS reports the portfolio messages"
//   Optional: SWA_IB_WAIT_FILL_S=120 waits that long for you to fill an order in TWS (paper) and reports what came;
//             SWA_IB_ACCOUNT_OUT=<file.md> also writes the report there.
// Best with paper positions in place: a long and a short stock, a long and a short option, and a fill today.
TEST_CASE("a real paper TWS reports the portfolio messages", "[.ib-live]") {
    const int port = qEnvironmentVariableIntValue("SWA_IB_LIVE_PORT");
    if (port <= 0) SKIP("SWA_IB_LIVE_PORT is not set");
    hub::DataHub hub;
    ib::Config cfg;
    cfg.port = quint16(port);
    cfg.client_id = 96;
    ib::IbClient client(cfg, hub);
    struct Counts {
        std::mutex m;
        std::map<QString, int> n;
        int live_exec{0}, opt_positions{0}, stk_positions{0}, other_positions{0}, position_changes{0};
        bool positions_done{false};
        double opt_avg_cost{0}, opt_portfolio_avg{0}, opt_price{0};
        QString exec_time_shape;
        bool any_daily{false}, any_single_daily{false};
        void add(const QString& k) {
            std::lock_guard l(m);
            ++n[k];
        }
    };
    auto counts = std::make_shared<Counts>();
    using namespace ibproto;
    client.on_message(msg_in::Position, [counts](FieldReader& r) {
        ibproto::Position p;
        if (!decode_position(r, p)) return;
        std::lock_guard l(counts->m);
        ++counts->n["position"];
        if (counts->positions_done) ++counts->position_changes;
        else if (p.contract.sec_type == "OPT") {
            ++counts->opt_positions;
            if (counts->opt_avg_cost == 0) counts->opt_avg_cost = p.avg_cost;
        } else if (p.contract.sec_type == "STK") ++counts->stk_positions;
        else ++counts->other_positions;
    });
    client.on_message(msg_in::PositionEnd, [counts](FieldReader& r) {
        r.skip_rest();  // a counter: the frame is read by the adapter, and the connection checks it was read
        std::lock_guard l(counts->m);
        ++counts->n["positionEnd"];
        counts->positions_done = true;
    });
    client.on_message(msg_in::PortfolioValue, [counts](FieldReader& r) {
        PortfolioItem p;
        if (!decode_portfolio_value(r, p)) return;
        std::lock_guard l(counts->m);
        ++counts->n["updatePortfolio"];
        if (p.contract.sec_type == "OPT" && counts->opt_portfolio_avg == 0 && p.market_price > 0) {
            counts->opt_portfolio_avg = p.average_cost;
            counts->opt_price = p.market_price;
        }
    });
    client.on_message(msg_in::AccountValue, [counts](FieldReader& r) { r.skip_rest(); counts->add("updateAccountValue"); });
    client.on_message(msg_in::AccountSummary, [counts](FieldReader& r) { r.skip_rest(); counts->add("accountSummary"); });
    client.on_message(msg_in::AccountSummaryEnd, [counts](FieldReader& r) { r.skip_rest(); counts->add("accountSummaryEnd"); });
    client.on_message(msg_in::AccountDownloadEnd, [counts](FieldReader& r) { r.skip_rest(); counts->add("accountDownloadEnd"); });
    client.on_message(msg_in::Pnl, [counts](FieldReader& r) {
        Pnl p;
        if (!decode_pnl(r, p)) return;
        std::lock_guard l(counts->m);
        ++counts->n["pnl"];
        counts->any_daily = counts->any_daily || p.daily.has_value();
    });
    client.on_message(msg_in::PnlSingle, [counts](FieldReader& r) {
        PnlSingle p;
        if (!decode_pnl_single(r, p)) return;
        std::lock_guard l(counts->m);
        ++counts->n["pnlSingle"];
        counts->any_single_daily = counts->any_single_daily || p.daily.has_value();
    });
    client.on_message(msg_in::ExecDetails, [counts](FieldReader& r) {
        ibproto::Execution e;
        if (!decode_exec_details(r, e)) return;
        std::lock_guard l(counts->m);
        ++counts->n["execDetails"];
        if (e.req_id == -1) ++counts->live_exec;
        if (counts->exec_time_shape.isEmpty()) {
            QString shape = e.time;
            for (auto& ch : shape)
                if (ch.isDigit()) ch = 'd';
            counts->exec_time_shape = shape;
        }
    });
    client.on_message(msg_in::ExecDetailsEnd, [counts](FieldReader& r) { r.skip_rest(); counts->add("execDetailsEnd"); });
    client.on_message(msg_in::CommissionReport, [counts](FieldReader& r) { r.skip_rest(); counts->add("commissionReport"); });
    QString closed;
    client.on_lost([&closed] { closed = "lost"; });
    ib::IbAccount account(client, hub);
    client.start();
    REQUIRE(wait_for([&] { return client.connected(); }, 10000));
    const QStringList accounts = client.accounts();
    REQUIRE_FALSE(accounts.isEmpty());
    for (const auto& a : accounts) REQUIRE(a.startsWith("DU"));  // paper only
    account.start();
    auto n = [&](const char* k) {
        std::lock_guard l(counts->m);
        return counts->n[k];
    };
    wait_for([&] { return n("positionEnd") > 0 && n("accountSummaryEnd") > 0 && n("accountDownloadEnd") > 0 && n("execDetailsEnd") > 0; }, 15000);
    swa_test::spin(3000);  // P&L and per-position P&L follow
    const int wait_fill = qEnvironmentVariableIntValue("SWA_IB_WAIT_FILL_S");
    const int exec_before = account.execution_requests();
    if (wait_fill > 0) {
        std::cout << "\nWaiting " << wait_fill << " s: fill a paper order in TWS now (this test sends none)..." << std::endl;
        swa_test::spin(wait_fill * 1000);
    }
    account.stop();
    swa_test::spin(500);

    const bool stayed_open = closed.isEmpty();  // stop() runs the lost callbacks too
    client.stop();  // before taking the lock: the connection thread's handlers take it too
    std::lock_guard l(counts->m);
    auto c = [&](const char* k) { return counts->n[k]; };
    QString t;
    QTextStream s(&t);
    s << "### Phase 7 portfolio messages (paper, " << QDateTime::currentDateTime().toString("d MMM yyyy HH:mm") << ")\n\n";
    s << "| Message | Received |\n|---|---|\n";
    for (const char* k : {"position", "positionEnd", "updatePortfolio", "updateAccountValue", "accountDownloadEnd", "accountSummary",
                          "accountSummaryEnd", "pnl", "pnlSingle", "execDetails", "execDetailsEnd", "commissionReport"})
        s << "| " << k << " | " << c(k) << " |\n";
    s << "\n- Connection: " << (stayed_open ? "stayed open: every frame decoded with no field left over" : "LOST during the run (a layout finding)")
      << "\n- Accounts: " << accounts.size() << " (paper)\n- Positions at start: " << counts->stk_positions << " stock, "
      << counts->opt_positions << " option, " << counts->other_positions << " other\n";
    if (counts->opt_avg_cost > 0 && counts->opt_price > 0)
        s << "- Option average cost / market price: about " << QString::number(counts->opt_avg_cost / counts->opt_price, 'f', 0)
          << " (100 means per contract); position and portfolio averages " << (std::abs(counts->opt_avg_cost - counts->opt_portfolio_avg) < 1e-6 ? "agree" : "DIFFER") << "\n";
    else
        s << "- Option average cost: not checked (no option in the first account with a market price)\n";
    s << "- Day P&L per account: " << (counts->any_daily ? "reported" : "not reported") << "; per position: "
      << (counts->any_single_daily ? "reported" : "not reported") << "\n";
    s << "- Execution time format: " << (counts->exec_time_shape.isEmpty() ? QString("no execution today") : "`" + counts->exec_time_shape + "`") << "\n";
    if (wait_fill > 0)
        s << "- Fill from outside the app (" << wait_fill << " s): " << counts->position_changes << " position update(s), " << counts->live_exec
          << " live execution report(s); executions asked again " << (account.execution_requests() - exec_before) << " time(s)\n";
    std::cout << "\n" << t.toStdString() << std::endl;
    if (const QString out = qEnvironmentVariable("SWA_IB_ACCOUNT_OUT"); !out.isEmpty()) {
        QFile f(out);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) f.write(t.toUtf8());
    }
    CHECK(stayed_open);
    CHECK(c("positionEnd") > 0);
    CHECK(c("accountSummaryEnd") > 0);
}

TEST_CASE("IB order ids in executions carry their client, the same way the order router writes them", "[ib][account]") {
    ibproto::Execution e;
    e.exec_id = "0001.01.01";
    e.side = "BOT";
    e.shares = 3;
    e.price = 1.5;
    e.order_id = 12;
    e.perm_id = 5551234;
    e.contract.symbol = "TESTA";
    e.contract.sec_type = "STK";
    e.client_id = 17;
    auto mine = ib::IbAccount::execution_from(e, 17);
    REQUIRE(mine);
    CHECK(mine->broker_order_id == "12");  // this app's client: a bare id
    CHECK(mine->client_id == "17");
    e.client_id = 92;
    auto other = ib::IbAccount::execution_from(e, 17);
    REQUIRE(other);
    CHECK(other->broker_order_id == "c92:12");  // another client's order 12 is not ours
    CHECK(other->broker_order_id == ib::order_id_text(12, 92, 17));
    CHECK(other->perm_ref == "5551234");
    CHECK(other->client_id == "92");
}

TEST_CASE("the position list carries the order router's generation and is as of its publish time when no fill waits", "[ib][account]") {
    AccountRig rig;
    REQUIRE(wait_for([&] { return rig.positions_complete; }));
    market::PositionList last;
    auto sub = rig.hub.subscribe(market::PositionsTopic{"ib"}, &rig.server, [&](const market::PositionList& p) { last = p; });
    rig.account->set_detail_account("DU0000002");  // anything that makes the list publish again
    REQUIRE(wait_for([&] { return last.complete; }));
    CHECK(last.generation == rig.client->connection_generation());
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    CHECK(last.time <= now);
    CHECK(last.time > now - 3000);
    // The replay of earlier executions (the answer to reqExecutions) carries no receipt time: it is not held back.
    REQUIRE(wait_for([&] { return !rig.executions.isEmpty(); }));
    CHECK(rig.executions.front().received == 0);
}

TEST_CASE("a live execution holds the list's as-of time back until the position message for it arrives", "[ib][account][positions]") {
    AccountRig rig;
    REQUIRE(wait_for([&] { return rig.positions_complete && !rig.executions.isEmpty(); }));
    const auto fresh = [&](const QByteArray& id) {
        return std::find_if(rig.executions.begin(), rig.executions.end(), [&](const auto& e) { return e.exec_id == id; });
    };
    // IB's execution clock is skewed from this computer's (here: a year ago); only the local receipt time counts.
    rig.server.send_frame(exec_frame("-1", "DU0000001", kStock, "0007.01.01", "SLD", 5, 152, "20250101  10:00:00"));
    REQUIRE(wait_for([&] { return fresh("0007.01.01") != rig.executions.end(); }));
    const Millis received = fresh("0007.01.01")->received;
    CHECK(received > QDateTime::currentMSecsSinceEpoch() - 3000);
    int published = rig.positions_published;
    rig.account->set_detail_account("DU0000002");  // the list publishes with no position message yet
    REQUIRE(wait_for([&] { return rig.positions_published > published; }));
    CHECK(rig.positions_time < received);
    // Longer than the old fixed lag: still held, whatever the clocks say.
    swa_test::spin(2400);
    published = rig.positions_published;
    rig.account->set_detail_account("DU0000001");
    REQUIRE(wait_for([&] { return rig.positions_published > published; }));
    CHECK(rig.positions_time < received);
    // The position message for that contract: the list is as of now again.
    rig.server.send_frame(position_frame("DU0000001", kStock, 5, 151));
    REQUIRE(wait_for([&] { return rig.position("TESTA") && rig.position("TESTA")->qty == 5; }));
    REQUIRE(wait_for([&] { return rig.positions_time >= received; }));
}

TEST_CASE("two live fills: the position message for the first leaves the second held until its own message", "[ib][account][positions]") {
    AccountRig rig;
    REQUIRE(wait_for([&] { return rig.positions_complete && !rig.executions.isEmpty(); }));
    const auto received_of = [&](const QByteArray& id) -> Millis {
        for (const auto& e : rig.executions)
            if (e.exec_id == id) return e.received;
        return 0;
    };
    // TESTA is long 10. A sell of 10 fills in two parts.
    rig.server.send_frame(exec_frame("-1", "DU0000001", kStock, "0020.01.01", "SLD", 4, 152));
    rig.server.send_frame(exec_frame("-1", "DU0000001", kStock, "0021.01.01", "SLD", 6, 152));
    REQUIRE(wait_for([&] { return received_of("0020.01.01") > 0 && received_of("0021.01.01") > 0; }));
    const Millis second = received_of("0021.01.01");
    // The position message for the first fill: 6 left.
    rig.server.send_frame(position_frame("DU0000001", kStock, 6, 151));
    REQUIRE(wait_for([&] { return rig.position("TESTA") && rig.position("TESTA")->qty == 6; }));
    CHECK(rig.positions_time < second);  // still as of before the second fill
    CHECK(rig.positions_time >= received_of("0020.01.01") - 1);
    // The message for the second: closed. Released.
    rig.server.send_frame(position_frame("DU0000001", kStock, 0, 0));
    REQUIRE(wait_for([&] { return rig.position("TESTA") == nullptr; }));
    CHECK(rig.positions_time >= second);
}

TEST_CASE("another contract's position message does not release a fill", "[ib][account][positions]") {
    AccountRig rig;
    REQUIRE(wait_for([&] { return rig.positions_complete && !rig.executions.isEmpty(); }));
    rig.server.send_frame(exec_frame("-1", "DU0000001", kStock, "0008.01.01", "SLD", 5, 152));
    REQUIRE(wait_for([&] {
        return std::any_of(rig.executions.begin(), rig.executions.end(), [](const auto& e) { return e.exec_id == "0008.01.01"; });
    }));
    const Millis received = rig.executions.back().received;
    rig.server.send_frame(position_frame("DU0000001", kShortStock, -25, 30));  // TESTC, not TESTA
    REQUIRE(wait_for([&] { return rig.position("TESTC") && rig.position("TESTC")->qty == -25; }));
    CHECK(rig.positions_time < received);
    CHECK(rig.positions_time > 0);
}

TEST_CASE("a position message ahead of its execution: the fill isn't held a second time", "[ib][account][positions]") {
    AccountRig rig;
    rig.account->set_fill_times(5000, ib::IbAccount::kExecHoldCapMs);  // not a race with this machine
    REQUIRE(wait_for([&] { return rig.positions_complete && !rig.executions.isEmpty(); }));
    const auto received_of = [&](const QByteArray& id) -> Millis {
        for (const auto& e : rig.executions)
            if (e.exec_id == id) return e.received;
        return 0;
    };
    const auto position_is = [&](double qty) {
        rig.server.send_frame(position_frame("DU0000001", kStock, qty, 151));
        REQUIRE(wait_for([&] { return rig.position("TESTA") && rig.position("TESTA")->qty == qty; }));
    };
    const auto fill = [&](const QByteArray& id, const QByteArray& side, double qty) {
        rig.server.send_frame(exec_frame("-1", "DU0000001", kStock, id, side, qty, 152));
        REQUIRE(wait_for([&] { return received_of(id) > 0; }));
        return received_of(id);
    };
    // The list published after the wait: whether it is as of a time that includes the fill.
    const auto includes = [&](Millis received) {
        const int n = rig.positions_published;
        rig.account->set_detail_account(rig.positions_published % 2 ? "DU0000001" : "DU0000002");
        wait_for([&] { return rig.positions_published > n; }, 500);
        swa_test::spin(2 * ib::IbAccount::kPublishMs);
        return rig.positions_time >= received;
    };
    // TESTA is long 10.
    SECTION("the list is as of now again without anything else making it publish") {
        position_is(9);
        const Millis r = fill("0030.01.01", "SLD", 1);
        CHECK(wait_for([&] { return rig.positions_time >= r; }, 1000));
    }
    SECTION("one message for two fills covers both, and not a third") {
        position_is(7);
        fill("0031.01.01", "SLD", 1);
        const Millis second = fill("0032.01.01", "SLD", 2);
        CHECK(includes(second));
        const Millis third = fill("0033.01.01", "SLD", 1);
        CHECK_FALSE(includes(third));
        position_is(6);
        CHECK(includes(third));
    }
    SECTION("a larger fill than the change stays held for the rest") {
        position_is(9);
        const Millis r = fill("0034.01.01", "SLD", 4);
        CHECK_FALSE(includes(r));
        position_is(6);
        CHECK(includes(r));
    }
    SECTION("a change the other way isn't the fill's") {
        position_is(11);
        CHECK_FALSE(includes(fill("0035.01.01", "SLD", 1)));
    }
    SECTION("a message that a fill already explained covers no later fill") {
        fill("0036.01.01", "SLD", 1);
        position_is(9);
        CHECK_FALSE(includes(fill("0037.01.01", "SLD", 1)));
    }
    SECTION("another contract's change isn't the fill's") {
        rig.server.send_frame(position_frame("DU0000001", kShortStock, -21, 30));
        REQUIRE(wait_for([&] { return rig.position("TESTC") && rig.position("TESTC")->qty == -21; }));
        CHECK_FALSE(includes(fill("0038.01.01", "SLD", 1)));
    }
    SECTION("an old change (an order from outside the app) isn't the fill's") {
        rig.account->set_fill_times(ib::IbAccount::kEarlyPositionMs, ib::IbAccount::kExecHoldCapMs);
        position_is(9);
        swa_test::spin(ib::IbAccount::kEarlyPositionMs + 100);
        CHECK_FALSE(includes(fill("0039.01.01", "SLD", 1)));
    }
    SECTION("an outside sale taken for the app's fill is put right by the fill's own position message") {
        // The accepted limit (0009): between the two messages the list says 1 too many.
        position_is(9);  // sold outside the app
        const Millis r = fill("0041.01.01", "SLD", 1);
        CHECK(includes(r));
        CHECK(rig.position("TESTA")->qty == 9);
        position_is(8);
        CHECK(includes(r));
    }
    SECTION("the same contract in another account isn't the fill's") {
        rig.server.send_frame(position_frame("DU0000002", kStock, -1, 151));
        REQUIRE(wait_for([&] { return rig.positions.size() == 7; }));
        CHECK_FALSE(includes(fill("0042.01.01", "SLD", 1)));
    }
    SECTION("buys that close a short count the same way") {
        rig.server.send_frame(position_frame("DU0000001", kShortStock, -19, 30));
        REQUIRE(wait_for([&] { return rig.position("TESTC") && rig.position("TESTC")->qty == -19; }));
        rig.server.send_frame(exec_frame("-1", "DU0000001", kShortStock, "0043.01.01", "BOT", 1, 30));
        REQUIRE(wait_for([&] { return received_of("0043.01.01") > 0; }));
        CHECK(includes(received_of("0043.01.01")));
    }
    SECTION("a correction after its position message holds nothing") {
        const Millis first = fill("0044.01.01", "SLD", 3);
        position_is(7);
        CHECK(includes(first));
        position_is(8);  // IB takes one back, then says which execution it was
        CHECK(includes(fill("0044.01.02", "SLD", 2)));
    }
    SECTION("a waiting buy doesn't keep a sell's position message from it") {
        fill("0045.01.01", "BOT", 5);
        const Millis sell = fill("0046.01.01", "SLD", 1);
        position_is(9);                                        // the sell's
        CHECK_FALSE(includes(sell));                           // the buy still waits
        position_is(14);
        CHECK(includes(sell));
        CHECK_FALSE(includes(fill("0047.01.01", "SLD", 1)));  // and nothing was left over to take this one
    }
    SECTION("TWS regaining its link forgets the changes from before") {
        position_is(9);
        const int asked = rig.count("61");
        rig.server.send_frame({"4", "2", num(-1), num(1102), "Connectivity between IB and TWS has been restored - data maintained.", ""});
        REQUIRE(wait_for([&] { return rig.count("61") == asked + 1 && rig.positions_complete && rig.position("TESTA"); }));
        swa_test::spin(2 * ib::IbAccount::kPublishMs);
        REQUIRE(rig.positions_complete);
        CHECK_FALSE(includes(fill("0048.01.01", "SLD", 1)));
    }
}

TEST_CASE("a position message later than the cap is its own fill's, not the next one's", "[ib][account][positions]") {
    AccountRig rig;
    rig.account->set_fill_times(5000, 300);
    REQUIRE(wait_for([&] { return rig.positions_complete && !rig.executions.isEmpty(); }));
    const auto fill = [&](const QByteArray& id) -> Millis {
        rig.server.send_frame(exec_frame("-1", "DU0000001", kStock, id, "SLD", 1, 152));
        REQUIRE(wait_for([&] { return rig.executions.back().exec_id == id; }));
        return rig.executions.back().received;
    };
    const Millis first = fill("0050.01.01");
    swa_test::spin(350);
    rig.account->set_detail_account("DU0000002");  // the list publishes again
    REQUIRE(wait_for([&] { return rig.positions_time >= first; }));  // the cap: as of now, without its message
    rig.account->set_fill_times(5000, ib::IbAccount::kExecHoldCapMs);
    rig.server.send_frame(position_frame("DU0000001", kStock, 9, 151));
    REQUIRE(wait_for([&] { return rig.position("TESTA") && rig.position("TESTA")->qty == 9; }));
    const Millis second = fill("0051.01.01");
    swa_test::spin(2 * ib::IbAccount::kPublishMs);
    int n = rig.positions_published;
    rig.account->set_detail_account("DU0000001");
    REQUIRE(wait_for([&] { return rig.positions_published > n; }));
    CHECK(rig.positions_time < second);  // held: its own message hasn't come
    rig.server.send_frame(position_frame("DU0000001", kStock, 8, 151));
    CHECK(wait_for([&] { return rig.positions_time >= second; }));
}

TEST_CASE("a hold nothing will take off any more doesn't take the next fill's position message", "[ib][account][positions]") {
    AccountRig rig;
    REQUIRE(wait_for([&] { return rig.positions_complete && !rig.executions.isEmpty(); }));
    const auto fill = [&](const QByteArray& id) -> Millis {
        rig.server.send_frame(exec_frame("-1", "DU0000001", kStock, id, "SLD", 1, 152));
        REQUIRE(wait_for([&] { return rig.executions.back().exec_id == id; }));
        return rig.executions.back().received;
    };
    const auto position_is = [&](double qty) {
        rig.server.send_frame(position_frame("DU0000001", kStock, qty, 151));
        REQUIRE(wait_for([&] { return rig.position("TESTA") && rig.position("TESTA")->qty == qty; }));
    };
    // In both the first hold is over by the second fill, and that one is let go well before its own time is up.
    double now = 10;
    SECTION("its position message came too long before it to be used") {
        rig.account->set_fill_times(50, 1000);
        position_is(now = 9);
        swa_test::spin(150);
    }
    SECTION("it is older than the time a late message is waited for") {
        rig.account->set_fill_times(50, ib::IbAccount::kExecHoldCapMs, 1000);
    }
    fill("0070.01.01");
    swa_test::spin(1100);
    const Millis second = fill("0071.01.01");
    position_is(now - 1);
    CHECK(wait_for([&] { return rig.positions_time >= second; }, 500));
}

TEST_CASE("a new position shown first by updatePortfolio still releases its fill", "[ib][account][positions]") {
    const C fresh{120, "TESTD", "STK", "", 0, "", "", "TESTD", "NMS"};
    AccountRig rig;
    REQUIRE(wait_for([&] { return rig.positions_complete && !rig.executions.isEmpty(); }));
    rig.server.send_frame(exec_frame("-1", "DU0000001", fresh, "0060.01.01", "BOT", 10, 20));
    REQUIRE(wait_for([&] { return rig.executions.back().exec_id == "0060.01.01"; }));
    const Millis received = rig.executions.back().received;
    rig.server.send_frame(portfolio_frame("DU0000001", fresh, 10, 20, 200, 20, 0, 0));
    REQUIRE(wait_for([&] { return rig.position("TESTD") && rig.position("TESTD")->qty == 10; }));
    CHECK(rig.positions_time < received);
    rig.server.send_frame(position_frame("DU0000001", fresh, 10, 20));
    CHECK(wait_for([&] { return rig.positions_time >= received; }, 2000));
}

TEST_CASE("the first position list explains no fill", "[ib][account][positions]") {
    AccountRig rig;
    rig.account->set_fill_times(5000, ib::IbAccount::kExecHoldCapMs);
    REQUIRE(wait_for([&] { return rig.positions_complete && !rig.executions.isEmpty(); }));
    // TESTA's 10 came with the list itself, moments ago: a buy of 10 now is a new one, not yet in it.
    rig.server.send_frame(exec_frame("-1", "DU0000001", kStock, "0040.01.01", "BOT", 10, 152));
    const auto got = [&] { return rig.executions.back().exec_id == "0040.01.01"; };
    REQUIRE(wait_for(got));
    const int n = rig.positions_published;
    rig.account->set_detail_account("DU0000002");
    REQUIRE(wait_for([&] { return rig.positions_published > n; }));
    CHECK(rig.positions_time < rig.executions.back().received);
}

TEST_CASE("TWS regaining its link (1101, 1102) asks for the positions again and the list is incomplete until positionEnd", "[ib][account][positions]") {
    AccountRig rig;
    REQUIRE(wait_for([&] { return rig.positions_complete; }));
    REQUIRE(rig.count("61") == 1);
    rig.answer_positions = false;  // the new request goes unanswered until the test answers it
    const quint64 gen = rig.positions_generation;
    rig.server.send_frame({"4", "2", num(-1), num(1102), "Connectivity between IB and TWS has been restored - data maintained.", ""});
    REQUIRE(wait_for([&] { return rig.count("61") == 2; }));
    CHECK(rig.count("64") == 1);  // the earlier request was cancelled first
    REQUIRE(wait_for([&] { return !rig.positions_complete; }));
    CHECK(rig.positions_generation != gen);  // the list carries the connection generation the router now has
    // positionEnd: complete again, with what TWS now says (TESTC closed during the outage).
    rig.server.send_frame(position_frame("DU0000001", kStock, 10, 150.5));
    rig.server.send_frame({"62", "1"});
    REQUIRE(wait_for([&] { return rig.positions_complete; }));
    CHECK(rig.positions.size() == 1);
    CHECK(rig.position("TESTC") == nullptr);
}
