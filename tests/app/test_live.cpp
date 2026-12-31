// SPDX-License-Identifier: Apache-2.0
// Live data: hub delivery, the shared live components (ResourceAllocator, SnapshotRotator,
// FeedThread), LiveCoordinator, QuoteService, LiveTableModel and the demo provider
// (docs/ib-alpaca-trading-plan.md, Phase 1 items 3, 6, 10 and 11).
#include <QSemaphore>
#include <QThread>

#include "test_support.hpp"

using market::LiveDemand;
using market::ResourceAllocator;
using market::SnapshotRotator;

namespace {
QVector<InstrumentId> ids_of(const QVector<LiveDemand>& v) {
    QVector<InstrumentId> out;
    for (const auto& d : v) out << d.instrument.id;
    std::sort(out.begin(), out.end());
    return out;
}
ResourceAllocator allocator(int capacity) {
    ResourceAllocator a;
    a.set_pools({{"lines", capacity}});
    a.set_cost([](const LiveDemand&) { return QVector<market::ResourceCost>{{"lines", 1}}; });
    a.set_chain_priority(hub::ChainDemand);
    return a;
}
}  // namespace

// ================================================================ hub
TEST_CASE("ordered delivery keeps every payload in order, across threads", "[live][hub]") {
    hub::DataHub hub;
    QObject ctx;
    QVector<double> got, latest;
    auto ordered = hub.subscribe(hub::TradeTopic{7}, &ctx, [&](const hub::TradeEvent& e) { got << e.price; }, hub::Throttle::ordered());
    auto coalesced = hub.subscribe(hub::TradeTopic{7}, &ctx, [&](const hub::TradeEvent& e) { latest << e.price; }, hub::Throttle::latest(100));
    for (int i = 0; i < 100; ++i) {
        hub::TradeEvent e;
        e.instrument = 7;
        e.price = i;
        hub.publish(hub::TradeTopic{7}, e);
    }
    // And another 100 from a worker thread (as a FeedThread publishes).
    QThread* t = QThread::create([&hub] {
        for (int i = 100; i < 200; ++i) {
            hub::TradeEvent e;
            e.instrument = 7;
            e.price = i;
            hub.publish(hub::TradeTopic{7}, e);
        }
    });
    t->start();
    t->wait();
    delete t;
    for (int i = 0; i < 50 && got.size() < 200; ++i) spin(20);
    spin(150);
    REQUIRE(got.size() == 200);
    for (int i = 0; i < 200; ++i) CHECK(got[i] == i);
    CHECK(latest.size() < 200);  // latest() may drop; ordered() never does
    CHECK(latest.last() == 199);
}

// ================================================================ ResourceAllocator
TEST_CASE("the allocator shares one pool between kinds and keeps separate pools apart", "[live][alloc]") {
    // IB-like: stock and option lines are one pool.
    ResourceAllocator shared = allocator(3);
    auto opt = demand(10, hub::WatchlistDemand);
    opt.instrument.kind = InstrumentKind::Option;
    auto r = shared.allocate({demand(1, hub::WatchlistDemand), demand(2, hub::WatchlistDemand), opt, demand(3, hub::WatchlistDemand)});
    CHECK(r.granted.size() == 3);
    CHECK(r.overflow.size() == 1);
    CHECK(shared.used("lines") == 3);

    // Alpaca-like: options cost from their own small pool and never take stock lines.
    ResourceAllocator split;
    split.set_pools({{"stocks", 2}, {"options", 1}});
    split.set_cost([](const LiveDemand& d) {
        return QVector<market::ResourceCost>{{d.instrument.is_option() ? "options" : "stocks", 1}};
    });
    auto opt2 = demand(11, hub::WatchlistDemand);
    opt2.instrument.kind = InstrumentKind::Option;
    r = split.allocate({opt, opt2, demand(1, hub::WatchlistDemand), demand(2, hub::WatchlistDemand)});
    CHECK(ids_of(r.granted) == QVector<InstrumentId>{1, 2, 10});
    CHECK(ids_of(r.overflow) == QVector<InstrumentId>{11});
    CHECK(split.used("stocks") == 2);
    CHECK(split.used("options") == 1);

    // Unlimited pools and undeclared pools.
    ResourceAllocator unlimited = allocator(-1);
    CHECK(unlimited.allocate({demand(1, 3), demand(2, 3), demand(3, 3)}).granted.size() == 3);
    ResourceAllocator none = allocator(0);
    CHECK(none.allocate({demand(1, 0)}).overflow.size() == 1);
}

TEST_CASE("the allocator orders by priority and keeps holders within a band (hysteresis)", "[live][alloc]") {
    ResourceAllocator a = allocator(2);
    auto r = a.allocate({demand(1, hub::WatchlistDemand), demand(2, hub::WatchlistDemand)});
    REQUIRE(ids_of(r.granted) == QVector<InstrumentId>{1, 2});
    // A new demand of the same priority, even given first, doesn't take a holder's line.
    r = a.allocate({demand(3, hub::WatchlistDemand), demand(1, hub::WatchlistDemand), demand(2, hub::WatchlistDemand)});
    CHECK(ids_of(r.granted) == QVector<InstrumentId>{1, 2});
    CHECK(ids_of(r.overflow) == QVector<InstrumentId>{3});
    // A strictly higher priority does.
    r = a.allocate({demand(3, hub::ChartDemand), demand(1, hub::WatchlistDemand), demand(2, hub::WatchlistDemand)});
    CHECK(ids_of(r.granted) == QVector<InstrumentId>{1, 3});
    CHECK(ids_of(r.overflow) == QVector<InstrumentId>{2});
    CHECK(a.state(2) == market::SubState::Suspended);
    CHECK(a.state(3) == market::SubState::Desired);
}

TEST_CASE("pinned option chain rows take at most half a pool", "[live][alloc]") {
    ResourceAllocator a = allocator(4);
    // Four unpinned chain rows hold the pool...
    auto r = a.allocate({demand(1, hub::ChainDemand), demand(2, hub::ChainDemand), demand(3, hub::ChainDemand), demand(4, hub::ChainDemand)});
    REQUIRE(r.granted.size() == 4);
    // ... then four pinned rows arrive: two are pinned ahead of the holders, the rest compete unpinned.
    r = a.allocate({demand(1, hub::ChainDemand), demand(2, hub::ChainDemand), demand(3, hub::ChainDemand), demand(4, hub::ChainDemand),
                    demand(5, hub::ChainDemand, true), demand(6, hub::ChainDemand, true), demand(7, hub::ChainDemand, true),
                    demand(8, hub::ChainDemand, true)});
    CHECK(ids_of(r.granted) == QVector<InstrumentId>{1, 2, 5, 6});
    CHECK(ids_of(r.overflow) == QVector<InstrumentId>{3, 4, 7, 8});
    // Pinning never lifts a row above a higher priority band.
    r = a.allocate({demand(9, hub::ChartDemand), demand(10, hub::ChartDemand), demand(11, hub::ChartDemand), demand(12, hub::ChartDemand),
                    demand(5, hub::ChainDemand, true)});
    CHECK(ids_of(r.granted) == QVector<InstrumentId>{9, 10, 11, 12});
}

TEST_CASE("after a reconnect only the granted subscriptions are requested again", "[live][alloc]") {
    ResourceAllocator a = allocator(2);
    a.allocate({demand(1, hub::ChartDemand), demand(2, hub::WatchlistDemand), demand(3, hub::WatchlistDemand)});
    a.acknowledge(1);
    a.acknowledge(2);
    a.acknowledge(3);  // not granted: ignored
    CHECK(a.state(1) == market::SubState::Acknowledged);
    CHECK(!a.state(3));
    const auto again = a.on_reconnect();
    CHECK(ids_of(again) == QVector<InstrumentId>{1, 2});
    CHECK(again.first().instrument.id == 1);  // by priority
    CHECK(a.state(1) == market::SubState::Desired);
    CHECK(a.state(2) == market::SubState::Desired);
}

// ================================================================ SnapshotRotator
TEST_CASE("the rotator primes new subscriptions once with only the missing channels, in batches", "[live][rotator]") {
    FakeLive live;
    live.batch_max = 3;
    Millis now = 1'000'000;
    SnapshotRotator rot(nullptr, [&] { return now; });
    rot.set_provider(&live);
    rot.set_missing([](const LiveDemand& d) -> std::uint8_t { return d.instrument.id == 4 ? 0 : hub::TradesChannel; });
    rot.prime({demand(1, 3), demand(2, 3), demand(3, 3), demand(4, 3), demand(5, 3)});
    REQUIRE(live.snaps.size() == 2);  // 4 has everything already; 1, 2, 3 then 5
    CHECK(live.snaps[0].batch.size() == 3);
    CHECK(live.snaps[1].batch.size() == 1);
    CHECK(live.snaps[0].channels == hub::TradesChannel);
    CHECK(rot.refreshed_at(1) == now);
    // Priming doesn't put streamed symbols in the rotation.
    rot.tick();
    CHECK(live.snaps.size() == 2);
}

TEST_CASE("the rotator refreshes the overflow oldest first with a target age per priority", "[live][rotator]") {
    FakeLive live;
    live.batch_max = 10;
    Millis now = 1'000'000;
    SnapshotRotator rot(nullptr, [&] { return now; });
    rot.set_provider(&live);
    rot.set_target_age(hub::WatchlistDemand, 15000);
    rot.set_target_age(hub::PortfolioDemand, 60000);
    // Portfolio demand asks for quotes too by default; with the watchlist's channels the two share a batch.
    auto portfolio = demand(2, hub::PortfolioDemand);
    portfolio.channels = hub::default_channels(hub::WatchlistDemand);
    rot.set_overflow({demand(1, hub::WatchlistDemand), portfolio, demand(3, hub::ChainDemand)});
    rot.tick();
    REQUIRE(live.snaps.size() == 1);  // one batch for both (same channels); chain demand is never rotated
    CHECK(live.snaps[0].batch.size() == 2);
    now += 16000;
    rot.tick();
    REQUIRE(live.snaps.size() == 2);
    CHECK(live.snaps[1].batch.size() == 1);
    CHECK(live.snaps[1].batch[0].id == 1);
    now += 5000;
    rot.tick();
    CHECK(live.snaps.size() == 2);  // nothing due
    now += 40000;
    rot.tick();
    REQUIRE(live.snaps.size() == 3);
    CHECK(live.snaps[2].batch.size() == 2);
}

TEST_CASE("the rotator keeps to its batch budget per tick and backs off failures", "[live][rotator]") {
    FakeLive live;
    live.batch_max = 1;  // per-contract broker
    Millis now = 1'000'000;
    SnapshotRotator rot(nullptr, [&] { return now; });
    rot.set_provider(&live);
    rot.set_max_batches_per_tick(2);
    rot.set_overflow({demand(1, 3), demand(2, 3), demand(3, 3), demand(4, 3), demand(5, 3)});
    rot.tick();
    CHECK(live.snaps.size() == 2);
    rot.tick();
    CHECK(live.snaps.size() == 4);
    rot.tick();
    CHECK(live.snaps.size() == 5);

    FakeLive bad;
    bad.answer_ok = false;
    SnapshotRotator rot2(nullptr, [&] { return now; });
    rot2.set_provider(&bad);
    rot2.set_overflow({demand(1, 3)});
    rot2.tick();
    CHECK(bad.snaps.size() == 1);
    now += 10000;
    rot2.tick();
    CHECK(bad.snaps.size() == 1);  // backing off 15 s
    now += 6000;
    rot2.tick();
    CHECK(bad.snaps.size() == 2);
    now += 16000;
    rot2.tick();
    CHECK(bad.snaps.size() == 2);  // second failure: 30 s
    now += 15000;
    rot2.tick();
    CHECK(bad.snaps.size() == 3);
}

TEST_CASE("snapshot answers for a previous provider are dropped", "[live][rotator]") {
    FakeLive a, b;
    a.answer_now = false;
    Millis now = 1'000'000;
    SnapshotRotator rot(nullptr, [&] { return now; });
    rot.set_provider(&a);
    rot.set_overflow({demand(1, 3)});
    rot.tick();
    REQUIRE(a.snaps.size() == 1);
    rot.set_provider(&b);
    a.snaps[0].done({{1, true, market::FetchError::None, now}});
    CHECK(rot.refreshed_at(1) == 0);
    CHECK(rot.in_flight() == 0);
}

// ================================================================ LiveCoordinator
namespace {
struct LiveRig {
    TempStores ts;
    hub::DataHub hub;
    market::InstrumentMaster master{*ts.market};
    history::LiveBarBuilder builder{hub, *ts.market};
    FakeLive live;
    std::unique_ptr<app::LiveCoordinator> coord;
    QVector<InstrumentId> ids;
    QObject ctx;
    explicit LiveRig(int capacity) {
        live.pool_list = {{"lines", capacity}};
        for (const char* s : {"AAA", "BBB", "CCC", "DDD"}) ids << master.ensure(stock(0, s));
        coord = std::make_unique<app::LiveCoordinator>(hub, master, builder, &live);
    }
    hub::Subscription want(int k, int priority) {
        return hub.subscribe(hub::TradeTopic{ids[k]}, &ctx, [](const hub::TradeEvent&) {}, hub::Throttle::latest(1000), priority);
    }
};
}  // namespace

TEST_CASE("demand changes within 150 ms reach the provider as one diff of what changed", "[live][coordinator]") {
    LiveRig rig(2);
    QElapsedTimer since;
    since.start();
    auto a = rig.want(0, hub::WatchlistDemand);
    auto b = rig.want(1, hub::WatchlistDemand);
    auto c = rig.want(2, hub::ChartDemand);
    REQUIRE(wait_until([&] { return !rig.live.diffs.isEmpty(); }));
    // Not before the 150 ms are over (a QTimer may be 5% early). By the time it came, not by looking at a set moment, which a
    // slow machine can miss.
    CHECK(since.elapsed() >= 140);
    spin(100);
    REQUIRE(rig.live.diffs.size() == 1);
    const auto& d = rig.live.diffs[0];
    CHECK(d.added.size() == 2);  // two lines: the chart and the first watchlist row
    CHECK(d.removed.isEmpty());
    QVector<InstrumentId> added = ids_of(d.added);
    CHECK(added.contains(rig.ids[2]));
    // The third is refreshed by snapshots; new streams are primed once.
    CHECK(rig.live.snaps.size() == 1);
    rig.coord->rotator().tick();
    REQUIRE(rig.live.snaps.size() == 2);
    CHECK(rig.live.snaps[1].batch.size() == 1);
    // Releasing one demand frees a line: one diff removes it and adds the overflow symbol.
    c.reset();
    REQUIRE(wait_until([&] { return rig.live.diffs.size() >= 2; }));
    spin(100);
    REQUIRE(rig.live.diffs.size() == 2);
    CHECK(rig.live.diffs[1].removed == QVector<InstrumentId>{rig.ids[2]});
    CHECK(rig.live.diffs[1].added.size() == 1);
    // Nothing changed: nothing sent.
    rig.coord->apply();
    CHECK(rig.live.diffs.size() == 2);
    CHECK(rig.coord->diffs_sent() == 2);
}

TEST_CASE("with no stream capacity every demand is served by snapshots", "[live][coordinator]") {
    LiveRig rig(0);
    auto a = rig.want(0, hub::WatchlistDemand);
    auto b = rig.want(1, hub::ChartDemand);
    auto c = rig.want(2, hub::WatchlistDemand);
    spin(300);
    CHECK(rig.live.diffs.isEmpty());
    rig.coord->rotator().tick();
    int sent = 0;
    for (const auto& s : rig.live.snaps) sent += s.batch.size();
    CHECK(sent == 3);
    const auto rows = rig.hub.last(hub::LiveSymbolsTopic{});
    REQUIRE(rows);
    REQUIRE(rows->size() == 3);
    for (const auto& r : *rows) CHECK(r.state == "snapshot");
}

TEST_CASE("a symbol switched off in Live symbols gets no live data and shows as off", "[live][coordinator]") {
    LiveRig rig(4);
    auto a = rig.want(0, hub::WatchlistDemand);
    auto b = rig.want(1, hub::WatchlistDemand);
    spin(300);
    REQUIRE(rig.live.diffs.size() == 1);
    CHECK(rig.live.diffs[0].added.size() == 2);
    rig.hub.publish(hub::LiveMutedTopic{}, QStringList{"BBB"});
    spin(300);
    REQUIRE(rig.live.diffs.size() == 2);
    CHECK(rig.live.diffs[1].removed == QVector<InstrumentId>{rig.ids[1]});
    const auto rows = rig.hub.last(hub::LiveSymbolsTopic{});
    REQUIRE(rows);
    REQUIRE(rows->size() == 2);
    CHECK(rows->at(0).name == "AAA");
    CHECK(rows->at(0).state == "streaming");
    CHECK(rows->at(0).priority == hub::WatchlistDemand);
    CHECK(rows->at(1).name == "BBB");
    CHECK(rows->at(1).muted);
    CHECK(rows->at(1).state == "off");
}

TEST_CASE("a provider switch and a reconnect start a new generation", "[live][coordinator]") {
    LiveRig rig(4);
    auto a = rig.want(0, hub::ChartDemand);
    spin(300);
    REQUIRE(rig.live.diffs.size() == 1);
    const auto g0 = rig.live.diffs[0].generation;
    rig.coord->on_reconnect();
    REQUIRE(rig.live.diffs.size() == 2);
    CHECK(rig.live.diffs[1].generation > g0);
    CHECK(ids_of(rig.live.diffs[1].added) == QVector<InstrumentId>{rig.ids[0]});
    FakeLive other;
    rig.coord->set_provider(&other);
    REQUIRE(rig.live.diffs.size() == 3);
    CHECK(rig.live.diffs[2].removed == QVector<InstrumentId>{rig.ids[0]});  // the old provider lets go
    rig.coord->apply();
    REQUIRE(other.diffs.size() == 1);
    CHECK(other.diffs[0].generation > rig.live.diffs[1].generation);
    rig.coord->set_provider(nullptr);
}

// ================================================================ FeedThread
TEST_CASE("a feed thread owns its objects, runs posted work there and bounds its queue", "[live][feedthread]") {
    market::FeedThread feed("test-feed", 1);
    std::atomic<QThread*> setup_thread{nullptr}, work_thread{nullptr}, teardown_thread{nullptr};
    QPointer<QTimer> timer;
    std::atomic<bool> timer_destroyed{false};
    feed.start(
        [&](QObject* context) {
            setup_thread = QThread::currentThread();
            auto* t = new QTimer(context);
            QObject::connect(t, &QObject::destroyed, [&] { timer_destroyed = true; });
            timer = t;
        },
        [&] { teardown_thread = QThread::currentThread(); });
    const auto g1 = feed.generation();
    for (int i = 0; i < 100 && !setup_thread; ++i) spin(10);
    REQUIRE(setup_thread.load() == feed.thread_handle());
    CHECK(setup_thread.load() != QThread::currentThread());

    REQUIRE(feed.post([&] { work_thread = QThread::currentThread(); }));
    for (int i = 0; i < 100 && !work_thread; ++i) spin(10);
    CHECK(work_thread.load() == feed.thread_handle());

    // Bounded: one item may wait while another runs.
    QSemaphore started, release;
    REQUIRE(feed.post([&] {
        started.release();
        release.acquire();
    }));
    started.acquire();
    CHECK(feed.post([] {}));
    CHECK_FALSE(feed.post([] {}));
    CHECK(feed.dropped() == 1);
    release.release();

    feed.stop();
    CHECK(!feed.running());
    CHECK(teardown_thread.load() == feed.thread_handle());
    CHECK(timer_destroyed);
    CHECK(feed.generation() > g1);
    CHECK_FALSE(feed.post([] {}));
}

// ================================================================ QuoteService
TEST_CASE("a snapshot value never overwrites a newer stream value", "[live][quotes]") {
    TempStores ts;
    hub::DataHub hub;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    history::QuoteService quotes(hub, cal);
    const Instrument in = stock(5, "QQQ");
    quotes.watch(in);
    auto trade = [&](double price, Millis t, hub::FieldOrigin o) {
        hub::TradeEvent e;
        e.instrument = 5;
        e.price = price;
        e.time = t;
        e.origin = o;
        hub.publish(hub::TradeTopic{5}, e);
        spin(150);
    };
    CHECK(quotes.missing_channels(5, hub::TradesChannel | hub::QuotesChannel | hub::FinalBarsChannel) ==
          (hub::TradesChannel | hub::QuotesChannel));
    trade(10, 2000, hub::FieldOrigin::Stream);
    REQUIRE(quotes.snapshot(5));
    CHECK(quotes.snapshot(5)->last == 10);
    CHECK(quotes.snapshot(5)->live);
    CHECK(quotes.snapshot(5)->source == "stream");
    CHECK(quotes.missing_channels(5, hub::TradesChannel | hub::QuotesChannel) == hub::QuotesChannel);
    trade(9, 1000, hub::FieldOrigin::Snapshot);  // older: ignored
    CHECK(quotes.snapshot(5)->last == 10);
    CHECK(quotes.snapshot(5)->last_origin == hub::FieldOrigin::Stream);
    trade(11, 3000, hub::FieldOrigin::Snapshot);  // newer: taken
    CHECK(quotes.snapshot(5)->last == 11);
    CHECK(quotes.snapshot(5)->source == "snapshot");
    CHECK_FALSE(quotes.snapshot(5)->live);

    hub::QuoteEvent q;
    q.instrument = 5;
    q.bid = 10.9;
    q.ask = 11.1;
    q.time = 3000;
    hub.publish(hub::QuoteTopic{5}, q);
    spin(150);
    q.bid = 1;
    q.time = 2500;
    q.origin = hub::FieldOrigin::Snapshot;
    hub.publish(hub::QuoteTopic{5}, q);
    spin(150);
    CHECK(quotes.snapshot(5)->bid == Approx(10.9));
    CHECK(quotes.snapshot(5)->quote_origin == hub::FieldOrigin::Stream);

    hub::SessionStats st;
    st.instrument = 5;
    st.open = 10;
    st.high = 12;
    st.low = 9;
    st.previous_close = 9.5;
    st.origin = hub::FieldOrigin::Snapshot;
    hub.publish(hub::SessionTopic{5}, st);
    spin(50);
    CHECK(quotes.snapshot(5)->previous_close == Approx(9.5));
    CHECK(quotes.missing_channels(5, hub::default_channels(hub::WatchlistDemand)) == 0);
    quotes.unwatch(5);
    CHECK(!quotes.snapshot(5));
}

// ================================================================ LiveTableModel
namespace {
struct Grid final : ui::LiveTableModel {
    Grid() : LiveTableModel(nullptr, 10) {}
    int rowCount(const QModelIndex& = {}) const override { return 10; }
    int columnCount(const QModelIndex& = {}) const override { return 4; }
    QVariant data(const QModelIndex&, int) const override { return {}; }
};
}  // namespace

TEST_CASE("live table models coalesce changes into one dataChanged at most 10 times a second", "[live][ui][model]") {
    Grid g;
    QVector<QPair<QModelIndex, QModelIndex>> spy;
    QObject::connect(&g, &QAbstractItemModel::dataChanged, [&](const QModelIndex& a, const QModelIndex& b) { spy.push_back({a, b}); });
    g.mark_changed(3, 1, 1);
    g.mark_changed(1, 2, 2);
    g.mark_changed(5, 0, 0);
    g.flush();
    REQUIRE(spy.size() == 1);
    CHECK(spy[0].first.row() == 1);
    CHECK(spy[0].first.column() == 0);
    CHECK(spy[0].second.row() == 5);
    CHECK(spy[0].second.column() == 2);
    g.mark_changed(7);  // a whole row
    g.flush();
    REQUIRE(spy.size() == 2);
    CHECK(spy[1].second.column() == 3);
    g.flush();
    CHECK(spy.size() == 2);  // nothing pending

    // Changes every 5 ms for half a second: no more than ~10 Hz of repaints.
    const int before = g.flushes();
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < 500) {
        g.mark_changed(clock.elapsed() % 10);
        spin(5);
    }
    spin(150);
    const int n = g.flushes() - before;
    CHECK(n >= 3);
    CHECK(n <= 7);
}

// ================================================================ demo provider
TEST_CASE("the demo provider streams granted symbols from its feed thread and stops when removed", "[live][demo]") {
    TempStores ts;
    hub::DataHub hub;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*ts.market);
    demo::DemoMarket demo(hub, cal);
    QVector<Instrument> list;
    for (auto in : demo.instruments()) {
        in.id = master.ensure(in);
        list << in;
    }
    REQUIRE(list.size() == 3);
    CHECK(demo.id() == "demo");
    CHECK(demo.pools().size() == 1);
    // The demo only trades in the extended session (04:00-20:00 New York, weekdays).
    const Millis t0 = QDateTime::currentMSecsSinceEpoch();
    if (!cal.is_open("US", t0, SessionMode::Extended).value_or(false) || !cal.is_open("US", t0 + 3000, SessionMode::Extended).value_or(false))
        SKIP("the demo market is closed now");
    QObject ctx;
    QVector<hub::TradeEvent> trades;
    auto sub = hub.subscribe(hub::TradeTopic{list[0].id}, &ctx, [&](const hub::TradeEvent& e) { trades << e; }, hub::Throttle::ordered());
    market::DemandDiff d;
    d.generation = 3;
    LiveDemand ld;
    ld.instrument = list[0];
    ld.priority = hub::ChartDemand;
    ld.channels = hub::default_channels(hub::ChartDemand);
    d.added = {ld};
    demo.apply(d);
    for (int i = 0; i < 60 && trades.size() < 2; ++i) spin(50);
    REQUIRE(trades.size() >= 2);
    CHECK(trades.last().provider == "demo");
    CHECK(trades.last().generation == 3);
    CHECK(trades.last().synthetic);
    CHECK(demo.states().contains(list[0].id));

    // Snapshots answer with Snapshot-origin values and complete on the GUI thread.
    std::optional<QVector<market::SnapshotResult>> answer;
    demo.snapshot({list[1]}, hub::TradesChannel, QDateTime::currentMSecsSinceEpoch() + 5000,
                  [&](QVector<market::SnapshotResult> r) { answer = r; });
    for (int i = 0; i < 40 && !answer; ++i) spin(25);
    REQUIRE(answer);
    REQUIRE(answer->size() == 1);
    CHECK(answer->at(0).ok);

    market::DemandDiff off;
    off.generation = 3;
    off.removed = {list[0].id};
    demo.apply(off);
    spin(100);
    const int n = trades.size();
    spin(1200);
    CHECK(trades.size() == n);
    CHECK(demo.states().isEmpty());
}

// ================================================================ generations and channels
TEST_CASE("live values from a previous generation are dropped", "[live][generation]") {
    TempStores ts;
    hub::DataHub hub;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    history::QuoteService quotes(hub, cal);
    quotes.watch(stock(5, "QQQ"));
    hub.publish(hub::LiveGenerationTopic{}, quint64(4));
    spin(20);
    auto trade = [&](double price, Millis t, quint64 g) {
        hub::TradeEvent e;
        e.instrument = 5;
        e.price = price;
        e.time = t;
        e.generation = g;
        hub.publish(hub::TradeTopic{5}, e);
        spin(150);
    };
    trade(10, 1000, 4);
    REQUIRE(quotes.snapshot(5));
    CHECK(quotes.snapshot(5)->last == 10);
    trade(99, 2000, 3);  // late: from before the switch
    CHECK(quotes.snapshot(5)->last == 10);
    trade(11, 3000, 0);  // untagged values are kept
    CHECK(quotes.snapshot(5)->last == 11);
    trade(12, 4000, 5);  // newer than the topic (it may arrive first)
    CHECK(quotes.snapshot(5)->last == 12);
    CHECK(hub::stale_generation(3, 4));
    CHECK_FALSE(hub::stale_generation(0, 4));
    CHECK_FALSE(hub::stale_generation(4, 4));
}

TEST_CASE("the coordinator publishes its generation and sends channel changes as changed", "[live][coordinator]") {
    LiveRig rig(4);
    spin(20);
    auto g = rig.hub.last(hub::LiveGenerationTopic{});
    REQUIRE(g);
    CHECK(*g == rig.coord->generation());
    auto a = rig.want(0, hub::WatchlistDemand);
    spin(300);
    REQUIRE(rig.live.diffs.size() == 1);
    CHECK(rig.live.diffs[0].added[0].channels == hub::default_channels(hub::WatchlistDemand));
    // A second user of the same symbol wants quotes too (e.g. a Bid column): one changed demand.
    auto b = rig.hub.subscribe(hub::TradeTopic{rig.ids[0]}, &rig.ctx, [](const hub::TradeEvent&) {}, hub::Throttle::latest(1000),
                               hub::WatchlistDemand, hub::QuotesChannel);
    spin(300);
    REQUIRE(rig.live.diffs.size() == 2);
    CHECK(rig.live.diffs[1].added.isEmpty());
    REQUIRE(rig.live.diffs[1].changed.size() == 1);
    CHECK((rig.live.diffs[1].changed[0].channels & hub::QuotesChannel));
    rig.coord->on_reconnect();
    g = rig.hub.last(hub::LiveGenerationTopic{});
    REQUIRE(g);
    CHECK(*g == rig.coord->generation());
}

TEST_CASE("a thousand updates within 100 ms produce one dataChanged", "[live][ui][model]") {
    Grid g;
    int signals = 0;
    QObject::connect(&g, &QAbstractItemModel::dataChanged, [&] { ++signals; });
    spin(150);  // the 10 Hz window has passed: the next change starts a new one
    QElapsedTimer clock;
    clock.start();
    for (int k = 0; k < 1000; ++k) g.mark_changed(k % 10, k % 4, k % 4);
    CHECK(clock.elapsed() < 100);
    CHECK(signals == 0);  // never emitted synchronously
    spin(150);
    CHECK(signals == 1);
}

TEST_CASE("chain rows beyond the stream capacity are primed once and never rotated", "[live][coordinator][options]") {
    LiveRig rig(1);
    auto chart = rig.want(0, hub::ChartDemand);
    std::vector<hub::Subscription> rows;
    for (int k = 1; k <= 3; ++k)
        rows.push_back(rig.hub.subscribe(hub::OptionTickTopic{rig.ids[k]}, &rig.ctx, [](const hub::OptionTick&) {}, hub::Throttle::latest(100),
                                         hub::ChainDemand, hub::QuotesChannel, true));
    spin(300);
    REQUIRE(rig.live.diffs.size() == 1);
    CHECK(ids_of(rig.live.diffs[0].added) == QVector<InstrumentId>{rig.ids[0]});  // the chart outranks the chain
    auto primed = [&] {
        QHash<InstrumentId, int> n;
        for (const auto& s : rig.live.snaps)
            for (const auto& in : s.batch) ++n[in.id];
        return n;
    };
    for (int k = 1; k <= 3; ++k) CHECK(primed().value(rig.ids[k]) == 1);
    // The rotator refreshes the overflow, but not chain rows: they show as not streaming.
    for (int i = 0; i < 5; ++i) rig.coord->rotator().tick();
    for (int k = 1; k <= 3; ++k) CHECK(primed().value(rig.ids[k]) == 1);
    // A later re-allocation doesn't prime them again.
    rig.coord->apply();
    spin(300);
    for (int k = 1; k <= 3; ++k) CHECK(primed().value(rig.ids[k]) == 1);
}

TEST_CASE("a quote hold keeps an instrument's price while it lasts, and the price goes with the last hold", "[live][quotes]") {
    TempStores ts;
    hub::DataHub hub;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    history::QuoteService quotes(hub, cal);
    const Instrument in = stock(6, "XYZ");  // not on any watchlist: only holds bring it in
    auto trade = [&](double price) {
        hub::TradeEvent e;
        e.instrument = 6;
        e.price = price;
        e.updates = hub::TradeUpdatesLast;
        e.time = 1000;
        hub.publish(hub::TradeTopic{6}, e);
        spin(150);
    };
    trade(20);
    CHECK_FALSE(quotes.snapshot(6));  // nothing holds it: no price in the store
    {
        auto first = quotes.hold(in);
        trade(21);
        REQUIRE(quotes.snapshot(6));
        CHECK(quotes.snapshot(6)->last == 21);
        {
            auto second = quotes.hold(in);
            trade(22);
            CHECK(quotes.snapshot(6)->last == 22);
        }
        trade(23);  // the first hold still keeps it
        CHECK(quotes.snapshot(6)->last == 23);
    }
    trade(24);
    CHECK_FALSE(quotes.snapshot(6));  // the last hold ended
}

TEST_CASE("an option's price comes from its tick while it is held; greeks stay on the tick", "[live][quotes][options]") {
    TempStores ts;
    hub::DataHub hub;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    history::QuoteService quotes(hub, cal);
    Instrument opt;
    opt.id = 7;
    opt.code = "QQQ260116C00500000";
    opt.exchange = "USOPT";
    opt.kind = InstrumentKind::Option;
    opt.multiplier = 100;
    auto tick = [&](hub::FieldOrigin o, Millis t, double bid, double ask, quint64 g = 0) {
        hub::OptionTick k;
        k.instrument = 7;
        k.bid = {bid, t, o};
        k.ask = {ask, t, o};
        k.last = {bid + 0.05, t, o};
        k.volume = {120, t, o};
        k.previous_close = {1.9, t, hub::FieldOrigin::Snapshot};
        k.iv = {0.31, t, hub::FieldOrigin::BrokerModel};  // a Greek: not copied into the snapshot
        k.delta = {0.52, t, hub::FieldOrigin::BrokerModel};
        k.provider = "test";
        k.generation = g;
        hub.publish(hub::OptionTickTopic{7}, k);
        spin(20);
    };
    const Millis now = QDateTime::currentMSecsSinceEpoch();

    SECTION("nothing is published for an option nobody holds") {
        tick(hub::FieldOrigin::Stream, now, 1.00, 1.05);
        CHECK_FALSE(quotes.snapshot(7));
    }
    SECTION("held: the tick's prices, origin and provider are the snapshot") {
        {
            auto hold = quotes.hold(opt);
            tick(hub::FieldOrigin::Stream, now, 1.00, 1.05);
            REQUIRE(quotes.snapshot(7));
            const auto s = *quotes.snapshot(7);
            CHECK(s.bid == 1.00);
            CHECK(s.ask == 1.05);
            CHECK(s.last == Catch::Approx(1.05));
            CHECK(s.volume == 120);
            CHECK(s.previous_close == 1.9);
            CHECK(s.quote_time == now);
            CHECK(s.quote_origin == hub::FieldOrigin::Stream);
            CHECK(s.live);
            CHECK(s.source == "stream");
            CHECK(s.provider == "test");
            CHECK_FALSE(s.quote_delayed);
        }
        CHECK_FALSE(quotes.snapshot(7));  // the last hold ended
    }
    SECTION("a snapshot quote is not live, and never overwrites a newer stream quote") {
        auto hold = quotes.hold(opt);
        tick(hub::FieldOrigin::Stream, now, 1.00, 1.05);
        tick(hub::FieldOrigin::Snapshot, now - 1000, 2.00, 2.05);  // older snapshot quote: ignored
        CHECK(quotes.snapshot(7)->bid == 1.00);
        tick(hub::FieldOrigin::Snapshot, now + 1000, 2.00, 2.05);  // newer: taken, but no longer a stream quote
        CHECK(quotes.snapshot(7)->bid == 2.00);
        CHECK_FALSE(quotes.snapshot(7)->live);
    }
    SECTION("a tick from a previous generation is dropped") {
        auto hold = quotes.hold(opt);
        hub.publish(hub::LiveGenerationTopic{}, quint64(4));
        spin(20);
        tick(hub::FieldOrigin::Stream, now, 3.00, 3.05, 3);
        CHECK_FALSE(quotes.snapshot(7)->bid == 3.00);
    }
}
