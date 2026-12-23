// SPDX-License-Identifier: Apache-2.0
// Phase 0 of docs/trading-cleanup-plan.md: what the order path costs with a year of synthetic orders. Hidden: run with
//   swa_tests "[.bench]"
// and read the printed timings (they are the baseline for Phases 4 and 5; not a pass/fail test). Synthetic only.
#include "test_support.hpp"

#include <QUuid>

#include <algorithm>
#include <chrono>
#include <cstdio>

#include "demo/demo_broker.hpp"
#include "trading/journal.hpp"
#include "trading/order_service.hpp"

using namespace swa;
using namespace swa_test;
using market::OrderState;

namespace {

constexpr Millis kT0 = 1'800'000'000'000;

// `n` orders, each placed and acknowledged; every other one is also partly filled.
void fill_journal(orders::OrderJournal& journal, int n) {
    for (int i = 0; i < n; ++i) {
        const QString ref = QString("ref-%1").arg(i);
        const Millis t = kT0 + Millis(i) * 1000;
        market::OrderOp op;
        op.op_id = QString("op-%1").arg(i);
        op.kind = market::OrderOp::Place;
        op.profile = "demo";
        op.account = "DEMO001";
        op.paper = market::PaperFlag::Paper;
        op.request.broker = "demo";
        op.request.account = "DEMO001";
        op.request.order_ref = ref;
        op.request.instrument.code = QString("S%1").arg(i % 500);
        op.request.side = i % 2 ? market::Side::Sell : market::Side::Buy;
        op.request.type = market::OrderType::Limit;
        op.request.quantity = 10;
        op.request.limit_price = 10.0;
        journal.record_op(op, t, {});
        journal.mark_dispatched(op.op_id, t, QString::number(i + 1));
        market::OrderUpdate u;
        u.handle = {"demo", ref, QString::number(i + 1)};
        u.state = OrderState::Working;
        u.source = "order_status";
        u.account = "DEMO001";
        u.app_owned = true;
        u.time = t;
        journal.append_update(ref, u);
        if (i % 2) {
            u.state = OrderState::PartiallyFilled;
            u.filled = 4;
            u.time = t + 1;
            journal.append_update(ref, u);
        }
    }
    journal.flush();
}

double ms_since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

}  // namespace

TEST_CASE("the order path's costs with a year of synthetic orders (baseline)", "[.bench]") {
    for (const int n : {1000, 10000, 50000}) {
        QTemporaryDir dir;
        auto user = store::UserStore::open(dir.path() + "/user.db");
        hub::DataHub hub;
        orders::OrderJournal journal(*user);
        fill_journal(journal, n);

        auto t0 = std::chrono::steady_clock::now();
        const auto loaded = journal.load();
        const double load_ms = ms_since(t0);

        t0 = std::chrono::steady_clock::now();
        auto svc = std::make_unique<orders::OrderService>(hub, journal, user.get());
        const double start_ms = ms_since(t0);
        std::printf("[bench] n=%d journal load %.1f ms (%lld orders), service start %.1f ms (%zu orders)\n", n, load_ms,
                    static_cast<long long>(loaded.size()), start_ms, svc->orders().size());
        std::fflush(stdout);

        // A fill burst through the live path: 10,000 updates to the orders this service holds.
        demo::DemoBroker::Options o;
        o.fill_interval_ms = 0;
        demo::DemoBroker broker(hub, o);
        broker.start();
        svc->add_router(&broker);
        constexpr int kUpdates = 10000;
        const QString last = QString("ref-%1").arg((kUpdates - 1) % n);
        t0 = std::chrono::steady_clock::now();
        for (int k = 0; k < kUpdates; ++k) {
            market::OrderUpdate u;
            u.handle = {"demo", QString("ref-%1").arg(k % n), QString::number(k % n + 1)};
            u.state = OrderState::PartiallyFilled;
            u.filled = 1 + k / n;  // monotone per order, so each update is new evidence
            u.source = "order_status";
            u.account = "DEMO001";
            u.app_owned = true;
            u.time = kT0 + Millis(n) * 1000 + k;
            hub.publish(market::OrdersTopic{"demo"}, u);
        }
        const double burst_ms = [&] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
            while (std::chrono::steady_clock::now() < deadline) {
                spin(5);
                if (const auto* o = svc->order(last); o && o->filled() >= 1 + (kUpdates - 1) / n) break;
            }
            return ms_since(t0);
        }();
        std::printf("[bench] n=%d fill burst of %d updates: %.1f ms\n", n, kUpdates, burst_ms);
        std::fflush(stdout);
        svc.reset();  // before the broker it routes to
        broker.stop();
        SUCCEED();
    }
}

namespace {

// A ref as the app makes them, a UUID, but the same at every run. Its order says nothing about when the order was placed,
// which is what a read through the ref indexes costs: with "ref-1", "ref-2" an order's rows lie side by side.
QString uuid_ref(int i) { return QUuid::createUuidV5(QUuid("6ba7b810-9dad-11d1-80b4-00c04fd430c8"), QString::number(i)).toString(QUuid::WithoutBraces); }

// `n` orders placed in 2025 and cancelled (finished in an earlier year), then 1,000 open orders from this year.
void fill_history(orders::OrderJournal& journal, int n) {
    const Millis last_year = QDateTime(QDate(2025, 6, 1), QTime(12, 0)).toMSecsSinceEpoch();
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    for (int i = 0; i < n + 1000; ++i) {
        const bool old = i < n;
        const QString ref = uuid_ref(i);
        const Millis t = old ? last_year + Millis(i) * 1000 : now - 3600000 + Millis(i);
        market::OrderOp op;
        op.op_id = QString("op-%1").arg(i);
        op.kind = market::OrderOp::Place;
        op.profile = "demo";
        op.account = "DEMO001";
        op.paper = market::PaperFlag::Paper;
        op.request.broker = "demo";
        op.request.account = "DEMO001";
        op.request.order_ref = ref;
        op.request.instrument.code = QString("S%1").arg(i % 500);
        op.request.side = i % 2 ? market::Side::Sell : market::Side::Buy;
        op.request.type = market::OrderType::Limit;
        op.request.quantity = 10;
        op.request.limit_price = 10.0;
        journal.record_op(op, t, {});
        journal.mark_dispatched(op.op_id, t, QString::number(i + 1));
        market::OrderUpdate u;
        u.handle = {"demo", ref, QString::number(i + 1)};
        u.state = OrderState::Working;
        u.source = "order_status";
        u.account = "DEMO001";
        u.app_owned = true;
        u.time = t;
        journal.append_update(ref, u);
        if (old) {
            u.state = OrderState::Cancelled;
            u.time = t + 1;
            journal.append_update(ref, u);
        }
    }
    journal.flush();
}

}  // namespace

TEST_CASE("a restart with a year of finished history reads this year's orders, not the earlier finished ones (Phase 4)", "[.bench]") {
    for (const int n : {1000, 10000, 50000}) {
        QTemporaryDir dir;
        auto user = store::UserStore::open(dir.path() + "/user.db");
        hub::DataHub hub;
        orders::OrderJournal journal(*user);
        fill_history(journal, n);
        const Millis year_start = QDateTime(QDate(QDate::currentDate().year(), 1, 1), QTime(0, 0)).toMSecsSinceEpoch();

        auto t0 = std::chrono::steady_clock::now();
        const auto restart_read = journal.load(year_start);
        const double read_ms = ms_since(t0);

        t0 = std::chrono::steady_clock::now();
        const auto everything = journal.load();
        const double all_ms = ms_since(t0);

        t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < 100; ++i) REQUIRE(journal.load_order(uuid_ref(i * 7)));
        const double one_ms = ms_since(t0) / 100;
        // The same start-up read with and without the index 0021's DE7 added, in turn; the median of five.
        std::vector<double> with, without;
        auto timed = [&](std::vector<double>& into) {
            const auto t = std::chrono::steady_clock::now();
            REQUIRE(journal.load(year_start).size() == restart_read.size());
            into.push_back(ms_since(t));
        };
        for (int i = 0; i < 5; ++i) {
            timed(with);
            REQUIRE(user->db().exec("DROP INDEX order_event_state"));
            timed(without);
            REQUIRE(user->db().exec("CREATE INDEX order_event_state ON order_event(order_ref, id) WHERE state IS NOT NULL"));
        }
        std::sort(with.begin(), with.end());
        std::sort(without.begin(), without.end());
        std::printf("[bench] history n=%d: one order %.3f ms; restart read without order_event_state %.1f ms, with it %.1f ms\n", n, one_ms,
                    without[2], with[2]);

        t0 = std::chrono::steady_clock::now();
        auto svc = std::make_unique<orders::OrderService>(hub, journal, user.get());
        const double start_ms = ms_since(t0);
        std::printf("[bench] history n=%d: restart read %.1f ms (%lld orders), read of all %.1f ms (%lld), service start %.1f ms (%zu orders)\n",
                    n, read_ms, static_cast<long long>(restart_read.size()), all_ms, static_cast<long long>(everything.size()),
                    start_ms, svc->orders().size());
        std::fflush(stdout);
        CHECK(restart_read.size() == 1000);
        CHECK(everything.size() == n + 1000);
    }
}

TEST_CASE("settings reads, and a settings write behind queued journal writes (0021, DE4)", "[.bench]") {
    QTemporaryDir dir;
    auto user = store::UserStore::open(dir.path() + "/user.db");
    orders::OrderJournal journal(*user);
    fill_journal(journal, 200);
    for (int i = 0; i < 80; ++i) user->set_setting(QString("chart_button_%1").arg(i), true);
    user->set_setting("watchlist_widths", "{\"Symbol\":80}");
    journal.flush();

    constexpr int kReads = 1000;
    int found = 0;
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kReads; ++i) found += user->setting("watchlist_widths").toString().isEmpty() ? 0 : 1;
    const double reads_ms = ms_since(t0);
    REQUIRE(found == kReads);

    // The median of several rounds, each with its own queue of 2,000 journal writes.
    auto behind_a_batch = [&](const QString& key, const QVariant& value) {
        std::vector<double> ms;
        for (int round = 0; round < 9; ++round) {
            for (int k = 0; k < 2000; ++k) {
                market::OrderUpdate u;
                u.handle = {"demo", QString("ref-%1").arg(k % 200), QString::number(k % 200 + 1)};
                u.state = OrderState::Working;
                u.source = "order_status";
                u.account = "DEMO001";
                u.app_owned = true;
                u.time = kT0 + Millis(round) * 100000 + k;
                journal.append_update(u.handle.order_ref, u);
            }
            const auto start = std::chrono::steady_clock::now();
            user->set_setting(key, value);
            ms.push_back(ms_since(start));
            journal.flush();
        }
        std::sort(ms.begin(), ms.end());
        return ms[ms.size() / 2];
    };
    const double width_ms = behind_a_batch("watchlist_widths", "{\"Symbol\":90}");
    const double limit_ms = behind_a_batch("trading_max_contracts", 5);
    std::printf("[bench] %d settings reads %.3f ms; behind 2,000 queued journal writes: a width save %.3f ms, a trading limit %.3f ms\n",
                kReads, reads_ms, width_ms, limit_ms);
    std::fflush(stdout);
}
