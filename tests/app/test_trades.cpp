// SPDX-License-Identifier: Apache-2.0
// The trade history (docs/trade-history-plan.md): the journal's fill read (H1), and the trades a chart shows
// (docs/chart-trade-overlays-plan.md, C2). Synthetic fixtures only.
#include "test_support.hpp"
#include "trades_rig.hpp"

#include <QUuid>

#include "market/market.hpp"
#include "trades/chart_trades.hpp"
#include "trading/journal.hpp"
#include "trading/order_service.hpp"

using namespace swa_test;
using swa::orders::FillRow;
using swa::orders::OrderJournal;

namespace {

struct JournalRig {
    TempStores stores;
    OrderJournal journal{*stores.user};

    // An app order: its place op (broker, account, paper flag, the instrument's multiplier), as OrderService records it.
    QString place(const QString& broker, const QString& account, market::PaperFlag paper, const QString& symbol, double multiplier,
                  Millis at, const QString& ref = QUuid::createUuid().toString(QUuid::WithoutBraces)) {
        market::OrderOp op;
        op.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        op.kind = market::OrderOp::Place;
        op.account = account;
        op.paper = paper;
        op.request.broker = broker;
        op.request.account = account;
        op.request.order_ref = ref;
        op.request.instrument.code = symbol;
        op.request.instrument.multiplier = multiplier;
        op.request.instrument.kind = multiplier == 100 ? InstrumentKind::Option : InstrumentKind::Stock;
        op.request.quantity = 1;
        REQUIRE(journal.record_op(op, at));
        return ref;
    }
    static market::Execution exec(const QString& id, const QString& symbol, market::Side side, double qty, double price, Millis at,
                                  const QString& account, std::optional<double> commission = std::nullopt) {
        market::Execution x;
        x.exec_id = id;
        x.symbol = symbol;
        x.side = side;
        x.qty = qty;
        x.price = price;
        x.time = at;
        x.account = account;
        x.commission = commission;
        return x;
    }
    QVector<FillRow> read_all(int chunk = 5000) {
        QVector<FillRow> out;
        qint64 mark = 0;
        for (;;) {
            const auto part = journal.read_fills(mark, chunk);
            out += part;
            if (part.size() < chunk) return out;
            mark = part.back().id;
        }
    }
};

const FillRow* find_exec(const QVector<FillRow>& rows, const QString& exec_id, const QString& source = "execution") {
    for (const auto& r : rows)
        if (r.exec_id == exec_id && r.source == source) return &r;
    return nullptr;
}

}  // namespace

TEST_CASE("the fill read returns the executions and commissions of app and outside orders, oldest first", "[trades][journal]") {
    JournalRig rig;
    const Millis t0 = utc(2026, 10, 15, 13, 30);
    const QString app = rig.place("ib", "DU1", market::PaperFlag::Paper, "SPY261016C00582000", 100, t0);
    rig.journal.append_execution(app, JournalRig::exec("e1", "SPY261016C00582000", market::Side::Buy, 5, 2.00, t0, "DU1", 3.25));
    auto outside = JournalRig::exec("e2", "AAPL", market::Side::Sell, 100, 201.5, t0 + 60000, "DU1");
    outside.cum_qty = 100;
    rig.journal.append_execution("ext:ib:777", outside);
    // A status event is not a fill.
    market::OrderUpdate u;
    u.state = market::OrderState::Filled;
    rig.journal.append_update(app, u);

    const auto rows = rig.read_all();
    REQUIRE(rows.size() == 3);
    for (int i = 1; i < rows.size(); ++i) CHECK(rows[i].id > rows[i - 1].id);
    const FillRow* e1 = find_exec(rows, "e1");
    REQUIRE(e1);
    CHECK(e1->order_ref == app);
    CHECK(e1->symbol == "SPY261016C00582000");
    CHECK(e1->side == market::Side::Buy);
    CHECK(e1->qty == 5);
    CHECK(e1->price == 2.00);
    CHECK(e1->time == t0);
    CHECK(e1->account == "DU1");
    CHECK_FALSE(e1->commission);
    CHECK_FALSE(e1->cum_qty);
    const FillRow* c1 = find_exec(rows, "e1", "commission");
    REQUIRE(c1);
    REQUIRE(c1->commission);
    CHECK(*c1->commission == 3.25);
    CHECK(c1->id > e1->id);
    const FillRow* e2 = find_exec(rows, "e2");
    REQUIRE(e2);
    CHECK(e2->order_ref == "ext:ib:777");
    CHECK(e2->side == market::Side::Sell);
    REQUIRE(e2->cum_qty);
    CHECK(*e2->cum_qty == 100);
}

TEST_CASE("the fill read takes the broker and paper flag from the order's op, and an outside order's broker from its ref", "[trades][journal]") {
    JournalRig rig;
    const Millis t0 = utc(2026, 10, 15, 14);
    const QString paper = rig.place("ib", "DU1", market::PaperFlag::Paper, "AAPL", 1, t0);
    const QString live = rig.place("alpaca", "LIVE9", market::PaperFlag::Live, "AAPL", 1, t0);
    rig.journal.append_execution(paper, JournalRig::exec("p1", "AAPL", market::Side::Buy, 1, 10, t0, "DU1"));
    rig.journal.append_execution(live, JournalRig::exec("l1", "AAPL", market::Side::Buy, 1, 10, t0, "LIVE9"));
    rig.journal.append_execution("ext:alpaca:ord-1", JournalRig::exec("x1", "AAPL", market::Side::Buy, 1, 10, t0, "PA1"));
    rig.journal.append_execution("odd-ref", JournalRig::exec("z1", "AAPL", market::Side::Buy, 1, 10, t0, "PA1"));

    const auto rows = rig.read_all();
    REQUIRE(rows.size() == 4);
    CHECK(find_exec(rows, "p1")->broker == "ib");
    CHECK(find_exec(rows, "p1")->paper == market::PaperFlag::Paper);
    CHECK(find_exec(rows, "l1")->broker == "alpaca");
    CHECK(find_exec(rows, "l1")->paper == market::PaperFlag::Live);
    CHECK(find_exec(rows, "x1")->broker == "alpaca");
    CHECK(find_exec(rows, "x1")->paper == market::PaperFlag::Unknown);
    // Neither an op nor an outside ref: returned with no broker (the engine logs and skips it).
    CHECK(find_exec(rows, "z1")->broker.isEmpty());
    CHECK(swa::orders::broker_of_outside_ref("ext:ib:c17:42") == "ib");
    CHECK(swa::orders::broker_of_outside_ref("ext::42").isEmpty());
    CHECK(swa::orders::broker_of_outside_ref("abc").isEmpty());
}

TEST_CASE("the fill read takes the multiplier from the order's request", "[trades][journal]") {
    JournalRig rig;
    const Millis t0 = utc(2026, 10, 15, 14);
    const QString opt = rig.place("ib", "DU1", market::PaperFlag::Paper, "SPY261016C00582000", 100, t0);
    const QString adj = rig.place("ib", "DU1", market::PaperFlag::Paper, "SPY1261016C00582000", 37, t0);
    const QString stock = rig.place("ib", "DU1", market::PaperFlag::Paper, "AAPL", 1, t0);
    rig.journal.append_execution(opt, JournalRig::exec("o1", "SPY261016C00582000", market::Side::Buy, 1, 1, t0, "DU1"));
    rig.journal.append_execution(adj, JournalRig::exec("a1", "SPY1261016C00582000", market::Side::Buy, 1, 1, t0, "DU1"));
    rig.journal.append_execution(stock, JournalRig::exec("s1", "AAPL", market::Side::Buy, 1, 1, t0, "DU1"));
    rig.journal.append_execution("ext:ib:5", JournalRig::exec("x1", "SPY261016C00582000", market::Side::Buy, 1, 1, t0, "DU1"));

    const auto rows = rig.read_all();
    CHECK(find_exec(rows, "o1")->multiplier == 100);
    CHECK(find_exec(rows, "a1")->multiplier == 37);
    CHECK(find_exec(rows, "s1")->multiplier == 1);
    CHECK(find_exec(rows, "x1")->multiplier == 0);  // an outside order records none
}

TEST_CASE("the fill read takes a replacement's broker and multiplier from its replace, and never from a cancel", "[trades][journal]") {
    JournalRig rig;
    const Millis t0 = utc(2026, 10, 15, 14);
    const QString symbol = "SPY261016C00582000";
    const QString a = rig.place("alpaca", "PA1", market::PaperFlag::Paper, symbol, 100, t0);
    // Alpaca's amend replaces the order: the replace is recorded under the replacement's ref, as an amend.
    market::OrderOp replace;
    replace.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    replace.kind = market::OrderOp::Amend;
    replace.account = "PA1";
    replace.paper = market::PaperFlag::Paper;
    replace.replaces_ref = a;
    replace.request.broker = "alpaca";
    replace.request.account = "PA1";
    replace.request.order_ref = "B-ref";
    replace.request.instrument.code = symbol;
    replace.request.instrument.kind = InstrumentKind::Option;
    replace.request.instrument.multiplier = 100;
    REQUIRE(rig.journal.record_op(replace, t0 + 1000));
    // A cancel whose clock stepped back: its request is empty (multiplier 1), and it must not stand for the order.
    market::OrderOp cancel;
    cancel.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    cancel.kind = market::OrderOp::Cancel;
    cancel.account = "PA1";
    cancel.paper = market::PaperFlag::Paper;
    cancel.request.broker = "alpaca";
    cancel.request.order_ref = "B-ref";
    REQUIRE(rig.journal.record_op(cancel, t0 - 60000));
    rig.journal.append_execution(a, JournalRig::exec("fa", symbol, market::Side::Buy, 1, 1, t0, "PA1"));
    rig.journal.append_execution("B-ref", JournalRig::exec("fb", symbol, market::Side::Buy, 1, 1, t0 + 2000, "PA1"));

    const auto rows = rig.read_all();
    for (const QString id : {"fa", "fb"}) {
        INFO(id.toStdString());
        REQUIRE(find_exec(rows, id));
        CHECK(find_exec(rows, id)->broker == "alpaca");
        CHECK(find_exec(rows, id)->paper == market::PaperFlag::Paper);
        CHECK(find_exec(rows, id)->multiplier == 100);
    }
}

TEST_CASE("the fill read returns only rows after the watermark, in chunks that cover every row once", "[trades][journal]") {
    JournalRig rig;
    const Millis t0 = utc(2026, 10, 15, 14);
    const QString ref = rig.place("ib", "DU1", market::PaperFlag::Paper, "AAPL", 1, t0);
    for (int i = 0; i < 23; ++i)
        rig.journal.append_execution(ref, JournalRig::exec(QString("e%1").arg(i), "AAPL", market::Side::Buy, 1, 10 + i, t0 + i, "DU1",
                                                           i % 2 ? std::optional<double>(1.0) : std::nullopt));
    const auto all = rig.read_all(5000);
    REQUIRE(all.size() == 23 + 11);
    const auto chunked = rig.read_all(5);
    REQUIRE(chunked.size() == all.size());
    QSet<qint64> ids;
    for (int i = 0; i < chunked.size(); ++i) {
        CHECK(chunked[i].id == all[i].id);
        ids.insert(chunked[i].id);
    }
    CHECK(ids.size() == all.size());
    // After the watermark only.
    const qint64 mark = all[9].id;
    const auto after = rig.journal.read_fills(mark, 5000);
    REQUIRE(after.size() == all.size() - 10);
    CHECK(after.front().id == all[10].id);
    CHECK(rig.journal.read_fills(all.back().id, 5000).isEmpty());
    CHECK(rig.journal.read_fills(0, 0).isEmpty());

    SECTION("a chunk is a rowid range scan in id order, with the op looked up by its index") {
        std::lock_guard lock(rig.stores.user->mutex());
        auto s = rig.stores.user->db().prepare("EXPLAIN QUERY PLAN " + swa::orders::fill_read_sql());
        s.bind(1, qint64(0)).bind(2, 5000);
        QStringList plan;
        while (s.step()) plan << s.text(3);
        INFO(plan.join(" | ").toStdString());
        CHECK(plan.join("|").contains("SEARCH e USING INTEGER PRIMARY KEY (rowid>?)"));
        CHECK(plan.join("|").contains("order_op_ref"));
        CHECK_FALSE(plan.join("|").contains("TEMP B-TREE"));  // nothing is sorted
    }
}

TEST_CASE("the fill read sees an execution posted just before it", "[trades][journal]") {
    JournalRig rig;
    const Millis t0 = utc(2026, 10, 15, 14);
    // append_execution only posts to the store writer; the read flushes it before it takes the lock.
    for (int i = 0; i < 50; ++i) {
        rig.journal.append_execution("ext:ib:1", JournalRig::exec(QString("q%1").arg(i), "AAPL", market::Side::Buy, 1, 10, t0, "DU1"));
        const auto rows = rig.journal.read_fills(0, 5000);
        REQUIRE(rows.size() == i + 1);
        CHECK(rows.back().exec_id == QString("q%1").arg(i));
    }
}

TEST_CASE("the fill read finds earlier years' fills and leaves the order service's orders unchanged", "[trades][journal]") {
    JournalRig rig;
    const int year = QDate::currentDate().year();
    const Millis old_at = utc(year - 2, 3, 10, 15);
    const Millis new_at = now_ms() - 60000;
    const QString old_ref = rig.place("demo", "DEMO001", market::PaperFlag::Paper, "AAPL", 1, old_at);
    rig.journal.append_execution(old_ref, JournalRig::exec("old1", "AAPL", market::Side::Buy, 10, 100, old_at, "DEMO001"));
    market::OrderUpdate done;
    done.state = market::OrderState::Filled;
    done.time = old_at;
    rig.journal.append_update(old_ref, done);
    const QString new_ref = rig.place("demo", "DEMO001", market::PaperFlag::Paper, "AAPL", 1, new_at);
    rig.journal.append_execution(new_ref, JournalRig::exec("new1", "AAPL", market::Side::Sell, 10, 101, new_at, "DEMO001"));
    rig.journal.flush();

    hub::DataHub hub;
    swa::orders::OrderService svc(hub, rig.journal, rig.stores.user.get());
    // A restart reads this year's orders only (DEF-03).
    REQUIRE(svc.orders().size() == 1);
    CHECK(svc.orders().front().order_ref == new_ref);
    const auto before = svc.executions_of("demo").size();

    const auto rows = rig.read_all();
    CHECK(find_exec(rows, "old1"));
    CHECK(find_exec(rows, "new1"));
    CHECK(find_exec(rows, "old1")->time == old_at);
    CHECK(svc.orders().size() == 1);
    CHECK(svc.executions_of("demo").size() == before);
}

TEST_CASE("a commission written after its execution arrives in a later read", "[trades][journal]") {
    JournalRig rig;
    const Millis t0 = utc(2026, 10, 15, 14);
    const QString ref = rig.place("ib", "DU1", market::PaperFlag::Paper, "AAPL", 1, t0);
    auto x = JournalRig::exec("e1", "AAPL", market::Side::Buy, 100, 10, t0, "DU1");
    rig.journal.append_execution(ref, x);
    const auto first = rig.journal.read_fills(0, 5000);
    REQUIRE(first.size() == 1);
    CHECK(first[0].source == "execution");

    x.commission = 1.25;
    rig.journal.append_execution(ref, x);  // the execution row is not written again; its commission row is
    const auto later = rig.journal.read_fills(first.back().id, 5000);
    REQUIRE(later.size() == 1);
    CHECK(later[0].source == "commission");
    CHECK(later[0].exec_id == "e1");
    REQUIRE(later[0].commission);
    CHECK(*later[0].commission == 1.25);
    CHECK(later[0].broker == "ib");
}

TEST_CASE("the fill read returns an option fill's recorded underlying price, and none for a fill without one", "[trades][journal]") {
    // 0016: C1 writes raw_json.underlying with a live option fill (tests/app/test_trading.cpp). Here the test writes the
    // values itself, including ones C1 never writes, which the read refuses.
    JournalRig rig;
    const Millis t0 = utc(2026, 12, 14, 15);
    const QString opt = rig.place("ib", "DU1", market::PaperFlag::Paper, "SPY261214C00582000", 100, t0);
    rig.journal.append_execution(opt, JournalRig::exec("u1", "SPY261214C00582000", market::Side::Buy, 1, 3.10, t0, "DU1", 0.65));
    rig.journal.append_execution(opt, JournalRig::exec("u2", "SPY261214C00582000", market::Side::Sell, 1, 3.40, t0 + 60000, "DU1"));
    rig.journal.append_execution(opt, JournalRig::exec("u3", "SPY261214C00582000", market::Side::Buy, 1, 3.30, t0 + 120000, "DU1"));
    rig.journal.append_execution(opt, JournalRig::exec("u4", "SPY261214C00582000", market::Side::Sell, 1, 3.20, t0 + 180000, "DU1"));
    rig.journal.append_execution(opt, JournalRig::exec("u5", "SPY261214C00582000", market::Side::Buy, 1, 3.10, t0 + 240000, "DU1"));
    rig.journal.append_execution(opt, JournalRig::exec("u6", "SPY261214C00582000", market::Side::Sell, 1, 3.20, t0 + 300000, "DU1"));
    rig.journal.flush();
    {
        std::lock_guard lock(rig.stores.user->mutex());
        auto set = [&](const QString& exec_id, const QString& json) {
            auto s = rig.stores.user->db().prepare(
                "UPDATE order_event SET raw_json = json_set(raw_json, '$.underlying', json(?1)) WHERE exec_id = ?2 AND source = 'execution'");
            s.bind(1, json).bind(2, exec_id).run();
        };
        set("u1", QString(R"({"px": 581.12, "basis": "mid", "at": %1})").arg(t0 - 1200));
        set("u3", R"({"px": -1, "basis": "last", "at": 0})");  // not a price: read as none
        set("u4", R"({"px": "581.12", "basis": 7, "at": "x"})");  // not of the written types: read as none
        set("u5", QString(R"({"px": 581.12, "basis": "close", "at": %1})").arg(t0));  // a basis C1 doesn't write: none
        set("u6", R"({"px": 581.12, "basis": "mid", "at": 0})");  // no time: none
    }
    const auto rows = rig.read_all();
    const FillRow* u1 = find_exec(rows, "u1");
    REQUIRE(u1);
    REQUIRE(u1->underlying_px);
    CHECK(*u1->underlying_px == Catch::Approx(581.12));
    CHECK(u1->underlying_basis == "mid");
    CHECK(u1->underlying_at == t0 - 1200);
    CHECK(find_exec(rows, "u1", "commission")->underlying_px == std::nullopt);  // a commission row carries none
    for (const char* id : {"u2", "u3", "u4", "u5", "u6"}) {
        const FillRow* r = find_exec(rows, id);
        REQUIRE(r);
        CHECK_FALSE(r->underlying_px);
        CHECK(r->underlying_basis.isEmpty());
        CHECK(r->underlying_at == 0);
    }
}

// ================================================================ 0016 C2: the trades a chart shows
namespace {

using trades::ChartMode;
using trades::ChartTrades;

QStringList symbols_of(const ChartTrades& c) {
    QStringList out;
    for (const auto& t : c.trades) out << t.trade.symbol;
    out.sort();
    return out;
}

struct Built {
    trades::Normalised n;
    trades::Trades t;
};
Built build_chart(const TradesRig& r, const trades::Env& env) {
    Built b;
    b.n = trades::normalise(r.rows, env);
    b.t = trades::build_trades(b.n.fills, env);
    return b;
}
Built build_chart(const TradesRig& r) { return build_chart(r, r.env()); }

ChartTrades chart_all(const Built& b, const QString& symbol, const QString& account = "ib/DU1") {
    return trades::for_underlying(b.t, b.n.fills, symbol, account, ChartMode::All, {}, {});
}

}  // namespace

TEST_CASE("an underlying's chart gets its stock trades and the option trades on it, and not another underlying's", "[trades][chart]") {
    // CV3, on account P (ib/DU1); account L (ib/U2) also trades SPY.
    TradesRig r;
    r.buy("SPY", 10, 580.00, r.ny(2026, 12, 14, 9, 45));
    r.sell("SPY", 10, 581.00, r.ny(2026, 12, 14, 10, 15));
    r.buy("SPY261214C00582000", 1, 2.00, r.ny(2026, 12, 14, 10, 0), 0.65);
    r.sell("SPY261214C00582000", 1, 2.50, r.ny(2026, 12, 14, 10, 30), 0.65);
    r.buy("SPXW261214C05800000", 1, 10.00, r.ny(2026, 12, 14, 11, 0), 0.65);
    r.sell("SPXW261214C05800000", 1, 12.00, r.ny(2026, 12, 14, 11, 30), 0.65);
    r.buy("QQQ261214P00495000", 1, 1.00, r.ny(2026, 12, 14, 12, 0), 0.65);
    r.sell("QQQ261214P00495000", 1, 1.50, r.ny(2026, 12, 14, 12, 30), 0.65);
    r.buy("SPY", 5, 580.00, r.ny(2026, 12, 14, 9, 50), 0.0, "U2");
    r.sell("SPY", 5, 579.00, r.ny(2026, 12, 14, 10, 20), 0.0, "U2");
    r.now = r.ny(2026, 12, 14, 14, 30);
    const auto b = build_chart(r);

    const auto spy = chart_all(b, "SPY");
    CHECK(symbols_of(spy) == QStringList{"SPY", "SPY261214C00582000"});
    CHECK(spy.on_symbol == 2);
    for (const auto& t : spy.trades) CHECK(t.trade.account_key() == "ib/DU1");
    CHECK(symbols_of(chart_all(b, "SPX")) == QStringList{"SPXW261214C05800000"});
    CHECK(symbols_of(chart_all(b, "QQQ")) == QStringList{"QQQ261214P00495000"});
    CHECK(symbols_of(chart_all(b, "spy")) == symbols_of(spy));  // a chart's symbol in any case
    CHECK(chart_all(b, "SPXW").trades.isEmpty());  // the root isn't a chart of its own
    CHECK(chart_all(b, "AAPL").trades.isEmpty());
    // In time order: the stock trade opened first.
    REQUIRE(spy.trades.size() == 2);
    CHECK(spy.trades[0].trade.symbol == "SPY");
}

TEST_CASE("a DEMO1 option is stored and counted under DEMO1, and a DEMO21 option under DEMO2", "[trades][chart]") {
    // The shared root rule (0016 C2) through the instrument master and the engine, with the engine reading the store as
    // main.cpp does: DEMO1 is a stock, so its options are its own; DEMO21 is DEMO2's class.
    TradesRig r;
    market::InstrumentMaster master(*r.stores.market);
    master.ensure(stock(0, "DEMO1"));
    master.ensure(stock(0, "DEMO2"));
    REQUIRE(master.resolve("DEMO1261218C00100000"));
    REQUIRE(master.resolve("DEMO21261218C00100000"));
    CHECK_FALSE(r.stores.market->find("DEMO"));
    auto env = r.env();
    auto* store = r.stores.market.get();
    env.instrument = [store](const QString& symbol) -> std::optional<trades::InstrumentInfo> {
        auto in = store->find(symbol);
        if (!in) return std::nullopt;
        trades::InstrumentInfo info{in->kind, in->multiplier, {}};
        if (in->is_option() && in->underlying)
            if (auto u = store->instrument(in->underlying)) info.underlying = u->code;
        return info;
    };
    r.buy("DEMO1261218C00100000", 1, 1.00, r.ny(2026, 12, 14, 10, 0), 0.65);
    r.sell("DEMO1261218C00100000", 1, 1.20, r.ny(2026, 12, 14, 10, 30), 0.65);
    r.buy("DEMO21261218C00100000", 1, 2.00, r.ny(2026, 12, 14, 11, 0), 0.65);
    r.sell("DEMO21261218C00100000", 1, 2.20, r.ny(2026, 12, 14, 11, 30), 0.65);
    // A contract the store doesn't hold: the root rule, with the store's stocks.
    r.buy("DEMO1261218P00090000", 1, 0.50, r.ny(2026, 12, 14, 12, 0), 0.65);
    r.sell("DEMO1261218P00090000", 1, 0.40, r.ny(2026, 12, 14, 12, 30), 0.65);
    r.now = r.ny(2026, 12, 14, 14, 0);
    const auto b = build_chart(r, env);
    CHECK(b.n.skipped.isEmpty());
    CHECK(symbols_of(chart_all(b, "DEMO1")) == QStringList{"DEMO1261218C00100000", "DEMO1261218P00090000"});
    CHECK(symbols_of(chart_all(b, "DEMO2")) == QStringList{"DEMO21261218C00100000"});
    CHECK(chart_all(b, "DEMO").trades.isEmpty());
}

TEST_CASE("a scaled trade's FIFO matches fan out from each opening fill to the fills that closed it", "[trades][chart]") {
    // CV4, from V1.
    TradesRig r;
    add_v1(r);
    const auto b = build_chart(r);
    const auto c = chart_all(b, "SPY");
    REQUIRE(c.trades.size() == 1);
    const auto& v1 = c.trades[0];
    REQUIRE(v1.legs.size() == 4);
    for (int i = 0; i < 4; ++i) {
        CHECK(v1.legs[i].index == i);
        CHECK(v1.legs[i].leg.opening == (i < 2));
        CHECK(v1.legs[i].leg.side == (i < 2 ? market::Side::Buy : market::Side::Sell));
        CHECK(v1.legs[i].leg.fill_id == r.rows[i * 2].id);  // each execution row is followed by its commission row
        CHECK(v1.legs[i].date == QDate(2026, 10, 15));
        CHECK_FALSE(v1.legs[i].part);
        CHECK_FALSE(v1.legs[i].expiry_close);
    }
    const auto& m = v1.trade.matches;
    REQUIRE(m.size() == 3);
    auto check = [&](int i, int open_leg, int close_leg, double qty, double gross) {
        CHECK(m[i].open_leg == open_leg);
        CHECK(m[i].close_leg == close_leg);
        CHECK(m[i].qty == qty);
        CHECK(m[i].gross == Catch::Approx(gross));
    };
    check(0, 0, 2, 4, 400.00);  // F1 -> F3
    check(1, 0, 3, 1, 50.00);   // F1 -> F4
    check(2, 1, 3, 5, 150.00);  // F2 -> F4
    CHECK(m[0].gross + m[1].gross + m[2].gross == Catch::Approx(600.00));
    // The badge's figures: "+$587.00 · 40m".
    CHECK(v1.trade.net == Catch::Approx(587.00));
    CHECK(v1.trade.hold() == 40 * 60000);
}

TEST_CASE("a fill through zero is a closing part and an opening part", "[trades][chart]") {
    // V3: SELL 5 against a long 3 closes it and opens a short 2.
    TradesRig r;
    const QString sym = "TSLA261016C00250000";
    r.buy(sym, 3, 4.00, r.ny(2026, 10, 15, 10, 0), 1.95);
    r.sell(sym, 5, 4.50, r.ny(2026, 10, 15, 10, 5), 3.25);
    r.buy(sym, 2, 4.20, r.ny(2026, 10, 15, 10, 9), 1.30);
    const auto b = build_chart(r);
    const auto c = chart_all(b, "TSLA");
    REQUIRE(c.trades.size() == 2);
    const auto& t1 = c.trades[0];
    const auto& t2 = c.trades[1];
    CHECK(t1.trade.is_long);
    CHECK_FALSE(t2.trade.is_long);
    REQUIRE(t1.legs.size() == 2);
    REQUIRE(t2.legs.size() == 2);
    CHECK_FALSE(t1.legs[0].part);
    CHECK(t1.legs[1].part);
    CHECK_FALSE(t1.legs[1].leg.opening);
    CHECK(t1.legs[1].leg.qty == 3);
    CHECK(t2.legs[0].part);
    CHECK(t2.legs[0].leg.opening);
    CHECK(t2.legs[0].leg.qty == 2);
    CHECK(t2.legs[0].leg.fill_id == t1.legs[1].leg.fill_id);  // the same fill
    CHECK(t2.legs[0].leg.time == t1.legs[1].leg.time);
    CHECK_FALSE(t2.legs[1].part);
}

TEST_CASE("an expired option's close is at the session close and marked estimated", "[trades][chart]") {
    SECTION("V6: at 16:00") {
        TradesRig r;
        add_v6(r);
        r.now = r.ny(2026, 10, 19, 9, 0);
        const auto c = chart_all(build_chart(r), "AAPL");
        REQUIRE(c.trades.size() == 1);
        const auto& v6 = c.trades[0];
        CHECK(v6.trade.expired);
        CHECK(v6.trade.net == Catch::Approx(-151.95));
        REQUIRE(v6.legs.size() == 2);
        CHECK_FALSE(v6.legs[0].expiry_close);
        const auto& close = v6.legs[1];
        CHECK(close.expiry_close);
        CHECK(close.leg.fill_id == 0);
        CHECK(close.leg.time == r.ny(2026, 10, 16, 16, 0));
        CHECK(close.date == QDate(2026, 10, 16));
        CHECK(close.leg.price == 0);
        CHECK_FALSE(close.leg.opening);
        CHECK_FALSE(close.part);
        CHECK_FALSE(close.underlying_px);
    }
    SECTION("on an early-close day: at 13:00") {
        TradesRig r;
        REQUIRE(market::UsCalendar::early_close(QDate(2026, 11, 27)) == 13 * 60);
        r.buy("AAPL261127C00260000", 3, 0.50, r.ny(2026, 11, 27, 12, 0), 1.95);
        r.now = r.ny(2026, 11, 27, 13, 30);
        const auto c = chart_all(build_chart(r), "AAPL");
        REQUIRE(c.trades.size() == 1);
        REQUIRE(c.trades[0].legs.size() == 2);
        CHECK(c.trades[0].legs[1].expiry_close);
        CHECK(c.trades[0].legs[1].leg.time == r.ny(2026, 11, 27, 13, 0));
        CHECK(c.trades[0].legs[1].date == QDate(2026, 11, 27));
    }
}

TEST_CASE("Today keeps the trades with a fill today and every open trade", "[trades][chart]") {
    // CV6.
    SECTION("at 2026-12-14 14:30") {
        TradesRig r;
        r.buy("AAPL", 10, 200.00, r.ny(2026, 12, 11, 10, 0));  // opened and closed on Friday: All only
        r.sell("AAPL", 10, 201.00, r.ny(2026, 12, 11, 11, 0));
        r.buy("AAPL", 10, 202.00, r.ny(2026, 12, 11, 12, 0));  // opened Friday, closed today
        r.sell("AAPL", 10, 203.00, r.ny(2026, 12, 14, 10, 0));
        r.buy("AAPL261218C00260000", 1, 1.00, r.ny(2026, 12, 11, 13, 0), 0.65);  // opened Friday, still open
        r.now = r.ny(2026, 12, 14, 14, 30);
        const auto env = r.env();
        const auto b = build_chart(r, env);
        const QDate from = trades::last_trading_date(QDate(2026, 12, 14), env);
        const QDate through = trades::fill_date(r.now, env);
        CHECK(from == QDate(2026, 12, 14));
        CHECK(through == QDate(2026, 12, 14));
        const auto today = trades::for_underlying(b.t, b.n.fills, "AAPL", "ib/DU1", ChartMode::Today, from, through);
        REQUIRE(today.trades.size() == 2);
        CHECK(today.trades[0].trade.open_time == r.ny(2026, 12, 11, 12, 0));
        CHECK(today.trades[0].trade.closed);
        CHECK(today.trades[1].trade.symbol == "AAPL261218C00260000");
        CHECK_FALSE(today.trades[1].trade.closed);
        CHECK(today.on_symbol == 3);
        CHECK(chart_all(b, "AAPL").trades.size() == 3);
    }
    SECTION("on a weekend or holiday Today starts on the last trading date") {
        TradesRig r;
        const auto env = r.env();
        CHECK(trades::last_trading_date(QDate(2026, 12, 19), env) == QDate(2026, 12, 18));  // Saturday
        CHECK(trades::last_trading_date(QDate(2026, 12, 20), env) == QDate(2026, 12, 18));  // Sunday
        CHECK(trades::last_trading_date(QDate(2026, 12, 25), env) == QDate(2026, 12, 24));  // Christmas, a Friday
        CHECK(trades::last_trading_date(QDate(2026, 12, 27), env) == QDate(2026, 12, 24));
        CHECK(trades::last_trading_date(QDate(2026, 12, 28), env) == QDate(2026, 12, 28));
    }
    SECTION("on Sunday evening it holds the fills made since Friday's close, dated Monday") {
        TradesRig r;
        r.buy("AAPL", 10, 200.00, r.ny(2026, 12, 17, 10, 0));  // Thursday: All only
        r.sell("AAPL", 10, 201.00, r.ny(2026, 12, 17, 11, 0));
        r.buy("AAPL", 10, 200.00, r.ny(2026, 12, 20, 20, 30));  // Sunday evening: dated Monday 2026-12-21 (D16)
        r.sell("AAPL", 10, 200.50, r.ny(2026, 12, 20, 20, 45));
        r.now = r.ny(2026, 12, 20, 21, 0);
        const auto env = r.env();
        const auto b = build_chart(r, env);
        const QDate from = trades::last_trading_date(QDate(2026, 12, 20), env);
        const QDate through = trades::fill_date(r.now, env);
        CHECK(from == QDate(2026, 12, 18));
        CHECK(through == QDate(2026, 12, 21));
        const auto today = trades::for_underlying(b.t, b.n.fills, "AAPL", "ib/DU1", ChartMode::Today, from, through);
        REQUIRE(today.trades.size() == 1);
        CHECK(today.trades[0].trade.close_date == QDate(2026, 12, 21));
        CHECK(today.trades[0].legs[0].date == QDate(2026, 12, 21));
        CHECK(chart_all(b, "AAPL").trades.size() == 2);
    }
}

TEST_CASE("only the chosen account's trades are returned", "[trades][chart]") {
    // V8's accounts, and the same account id at another broker, which is another account.
    TradesRig r;
    add_v1(r, "DU1");
    add_v1(r, "DU2");
    r.exec("alpaca", "DU1", kV1, market::Side::Buy, 1, 2.00, r.ny(2026, 10, 15, 9, 40));
    r.exec("alpaca", "DU1", kV1, market::Side::Sell, 1, 2.50, r.ny(2026, 10, 15, 9, 45));
    const auto b = build_chart(r);
    const auto du1 = chart_all(b, "SPY", "ib/DU1");
    const auto du2 = chart_all(b, "SPY", "ib/DU2");
    const auto alp = chart_all(b, "SPY", "alpaca/DU1");
    REQUIRE(du1.trades.size() == 1);
    REQUIRE(du2.trades.size() == 1);
    REQUIRE(alp.trades.size() == 1);
    CHECK(du1.trades[0].trade.account == "DU1");
    CHECK(du1.trades[0].trade.broker == "ib");
    CHECK(du2.trades[0].trade.account == "DU2");
    CHECK(alp.trades[0].trade.broker == "alpaca");
    CHECK(alp.trades[0].trade.qty == 1);
    CHECK(du1.trades[0].legs[0].leg.fill_id != du2.trades[0].legs[0].leg.fill_id);
    CHECK(du1.on_symbol == 1);
    CHECK(chart_all(b, "SPY", "ib/DU3").trades.isEmpty());
    CHECK(chart_all(b, "SPY", "ib/DU3").on_symbol == 0);
    CHECK(chart_all(b, "SPY", "").trades.isEmpty());
    CHECK(chart_all(b, "", "ib/DU1").trades.isEmpty());
}

TEST_CASE("a leg's recorded underlying comes from its fill, and an expiry close has none", "[trades][chart]") {
    TradesRig r;
    {
        auto& f = r.buy(kV6, 3, 0.50, r.ny(2026, 10, 16, 15, 0), 1.95);  // V6: expires at 16:00
        f.underlying_px = 262.10;
        f.underlying_basis = "mid";
        f.underlying_at = f.time - 1200;
    }
    {
        auto& f = r.buy("AAPL261218P00250000", 1, 2.00, r.ny(2026, 10, 15, 10, 0), 0.65);
        f.underlying_px = 263.00;
        f.underlying_basis = "last";
        f.underlying_at = f.time;
    }
    r.sell("AAPL261218P00250000", 1, 2.40, r.ny(2026, 10, 15, 11, 0), 0.65);  // recorded without one
    r.buy("AAPL", 10, 263.00, r.ny(2026, 10, 15, 12, 0));
    r.sell("AAPL", 10, 264.00, r.ny(2026, 10, 15, 13, 0));
    r.now = r.ny(2026, 10, 19, 9, 0);
    const auto b = build_chart(r);
    const auto c = chart_all(b, "AAPL");
    REQUIRE(c.trades.size() == 3);
    const trades::ChartTrade* v6 = nullptr;
    const trades::ChartTrade* put = nullptr;
    const trades::ChartTrade* shares = nullptr;
    for (const auto& t : c.trades) (t.trade.symbol == kV6 ? v6 : t.trade.option ? put : shares) = &t;
    REQUIRE(v6);
    REQUIRE(put);
    REQUIRE(shares);
    REQUIRE(v6->legs.size() == 2);
    REQUIRE(v6->legs[0].underlying_px);
    CHECK(*v6->legs[0].underlying_px == 262.10);
    CHECK(v6->legs[0].underlying_basis == "mid");
    CHECK(v6->legs[0].underlying_at == r.ny(2026, 10, 16, 15, 0) - 1200);
    CHECK(v6->legs[1].expiry_close);
    CHECK_FALSE(v6->legs[1].underlying_px);
    CHECK(v6->legs[1].underlying_basis.isEmpty());
    CHECK(v6->legs[1].underlying_at == 0);
    REQUIRE(put->legs.size() == 2);
    REQUIRE(put->legs[0].underlying_px);
    CHECK(*put->legs[0].underlying_px == 263.00);
    CHECK(put->legs[0].underlying_basis == "last");
    CHECK_FALSE(put->legs[1].underlying_px);
    for (const auto& l : shares->legs) CHECK_FALSE(l.underlying_px);
}

TEST_CASE("a corrected fill keeps the underlying recorded with the fill it corrects", "[trades][chart]") {
    // 0016 C2: C1 records nothing with a correction, so it takes the mark of the row it corrects; one of its own wins.
    TradesRig r;
    const QString sym = "AAPL261218P00250000";
    {
        auto& e = r.buy(sym, 1, 2.00, r.ny(2026, 10, 15, 10, 0), 0.65);
        e.exec_id = "0001.01";
        e.underlying_px = 263.00;
        e.underlying_basis = "mid";
        e.underlying_at = e.time;
        r.rows.back().exec_id = "0001.01";  // its commission row
    }
    {
        auto& e = r.buy(sym, 1, 2.05, r.ny(2026, 10, 15, 10, 0), 0.65);
        e.exec_id = "0001.02";
        e.corrects = "0001.01";
        r.rows.back().exec_id = "0001.02";
    }
    {
        auto& e = r.sell(sym, 1, 2.40, r.ny(2026, 10, 15, 11, 0), 0.65);
        e.exec_id = "0002.01";
        e.underlying_px = 264.00;
        e.underlying_basis = "last";
        e.underlying_at = e.time;
        r.rows.back().exec_id = "0002.01";
    }
    {
        auto& e = r.sell(sym, 1, 2.45, r.ny(2026, 10, 15, 11, 0), 0.65);
        e.exec_id = "0002.02";
        e.corrects = "0002.01";
        e.underlying_px = 264.20;
        e.underlying_basis = "mid";
        e.underlying_at = e.time;
        r.rows.back().exec_id = "0002.02";
    }
    const auto n = r.normalised();
    CHECK(n.corrected == 2);
    REQUIRE(n.fills.size() == 2);
    CHECK(n.fills[0].price == 2.05);
    REQUIRE(n.fills[0].underlying_px);
    CHECK(*n.fills[0].underlying_px == 263.00);
    CHECK(n.fills[0].underlying_basis == "mid");
    CHECK(n.fills[0].underlying_at == r.ny(2026, 10, 15, 10, 0));
    REQUIRE(n.fills[1].underlying_px);
    CHECK(*n.fills[1].underlying_px == 264.20);
    CHECK(n.fills[1].underlying_basis == "mid");
}
