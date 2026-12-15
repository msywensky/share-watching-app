// SPDX-License-Identifier: Apache-2.0
// The trade history (docs/trade-history-plan.md): the journal's fill read (H1). Synthetic fixtures only.
#include "test_support.hpp"

#include <QUuid>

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
