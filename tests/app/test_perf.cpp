// SPDX-License-Identifier: Apache-2.0
// [perf] load test (docs/ib-alpaca-trading-plan.md, "Streams first and performance"): 5,000
// messages a second for SWA_PERF_SECONDS (default 10; ctest's swa_perf runs 60) over 200 stocks and
// an 80-row option chain, published from a feed thread. Ordered consumers must receive every trade
// in order (nothing dropped) with a bounded backlog; display consumers are coalesced. Hidden from the
// default run: `swa_tests "[perf]"`.
#include <QElapsedTimer>

#include <algorithm>

#include "demo/demo.hpp"
#include "options/options.hpp"
#include "test_support.hpp"

TEST_CASE("5000 messages a second reach ordered consumers in order with bounded latency", "[.][perf]") {
    const int seconds = std::max(1, qEnvironmentVariableIntValue("SWA_PERF_SECONDS") > 0 ? qEnvironmentVariableIntValue("SWA_PERF_SECONDS") : 10);
    hub::DataHub hub;
    QObject ctx;
    demo::LoadGenerator::Config cfg;  // 200 symbols, 80 chain rows, 5000/s
    demo::LoadGenerator gen(hub, cfg);
    std::vector<hub::Subscription> subs;
    qint64 trades = 0, quotes_seen = 0, ticks_seen = 0, out_of_order = 0;
    QHash<InstrumentId, Millis> last_time;
    std::vector<qint64> latency;
    latency.reserve(size_t(seconds) * 3000);
    for (int i = 0; i < cfg.symbols; ++i) {
        const InstrumentId id = cfg.first_id + i;
        // Bar building and final bars: ordered, never dropped.
        subs.push_back(hub.subscribe(hub::TradeTopic{id}, &ctx, [&, id](const hub::TradeEvent& e) {
            ++trades;
            if (e.time < last_time.value(id)) ++out_of_order;
            last_time[id] = e.time;
            latency.push_back(QDateTime::currentMSecsSinceEpoch() - e.time);
        }, hub::Throttle::ordered()));
        // A watchlist row: display only, at most 10 updates a second.
        subs.push_back(hub.subscribe(hub::QuoteTopic{id}, &ctx, [&](const hub::QuoteEvent&) { ++quotes_seen; }, hub::Throttle::latest(100)));
    }
    for (int i = 0; i < cfg.chain_rows; ++i)
        subs.push_back(hub.subscribe(hub::OptionTickTopic{cfg.first_id + cfg.symbols + i}, &ctx,
                                     [&](const hub::OptionTick&) { ++ticks_seen; }, hub::Throttle::latest(100)));
    gen.start();
    qint64 max_backlog = 0;
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < seconds * 1000LL) {
        spin(50);
        max_backlog = std::max(max_backlog, gen.trades() - trades);
    }
    gen.stop();
    wait_until([&] { return trades == gen.trades(); }, 10000);
    const qint64 published = gen.trades() + gen.quotes() + gen.option_ticks();
    std::sort(latency.begin(), latency.end());
    auto pct = [&](double p) { return latency.empty() ? 0 : latency[std::min(latency.size() - 1, size_t(p * double(latency.size())))]; };
    const qint64 coalesced = gen.quotes() + gen.option_ticks() - quotes_seen - ticks_seen;
    WARN("perf: " << seconds << " s, " << published << " messages (" << published / seconds << "/s); trades " << gen.trades()
                  << " delivered " << trades << "; coalesced display updates " << coalesced << "; max ordered backlog " << max_backlog
                  << "; latency p50 " << pct(0.5) << " ms, p95 " << pct(0.95) << " ms, p99 " << pct(0.99) << " ms, max "
                  << (latency.empty() ? 0 : latency.back()) << " ms; generator late by at most " << gen.max_lateness_ms() << " ms");
    CHECK(published >= qint64(seconds) * 5000 * 8 / 10);  // the generator kept (most of) its rate
    CHECK(trades == gen.trades());                         // zero dropped ordered events
    CHECK(out_of_order == 0);
    CHECK(max_backlog < 20000);                            // the ordered queue stays bounded (< 8 s of trades)
    CHECK(coalesced > 0);                                  // display consumers coalesce
    CHECK(quotes_seen <= qint64(cfg.symbols) * 11 * seconds);
    CHECK(pct(0.5) < 100);
    CHECK(pct(0.99) < 500);
}

TEST_CASE("a 200-row option chain keeps up with the load while the stocks stay ordered", "[.][perf]") {
    const int seconds = std::max(1, qEnvironmentVariableIntValue("SWA_PERF_SECONDS") > 0 ? qEnvironmentVariableIntValue("SWA_PERF_SECONDS") : 10);
    hub::DataHub hub;
    QObject ctx;
    demo::LoadGenerator::Config cfg;
    cfg.chain_rows = 200;  // e.g. 100 strikes, calls and puts
    demo::LoadGenerator gen(hub, cfg);
    std::vector<hub::Subscription> subs;
    qint64 trades = 0, ticks_seen = 0;
    for (int i = 0; i < cfg.symbols; ++i)
        subs.push_back(hub.subscribe(hub::TradeTopic{cfg.first_id + i}, &ctx, [&](const hub::TradeEvent&) { ++trades; }, hub::Throttle::ordered()));
    // The chain's rows merge each tick field by field, as OptionChainService does, at 10 updates a second.
    QVector<hub::OptionTick> rows(cfg.chain_rows);
    for (int i = 0; i < cfg.chain_rows; ++i)
        subs.push_back(hub.subscribe(hub::OptionTickTopic{cfg.first_id + cfg.symbols + i}, &ctx, [&, i](const hub::OptionTick& t) {
            ++ticks_seen;
            options::merge_tick(rows[i], t);
        }, hub::Throttle::latest(100)));
    gen.start();
    qint64 max_backlog = 0;
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < seconds * 1000LL) {
        spin(50);
        max_backlog = std::max(max_backlog, gen.trades() - trades);
    }
    gen.stop();
    wait_until([&] { return trades == gen.trades(); }, 10000);
    int filled = 0;
    for (const auto& r : rows) filled += r.bid.valid() || r.last.valid();
    WARN("perf (200-row chain): " << gen.option_ticks() << " option ticks, " << ticks_seen << " delivered to rows, " << filled
                                  << " rows filled; trades " << gen.trades() << " delivered " << trades << "; max ordered backlog " << max_backlog);
    CHECK(trades == gen.trades());
    CHECK(max_backlog < 20000);
    CHECK(filled == cfg.chain_rows);                                // every row got values
    CHECK(ticks_seen <= qint64(cfg.chain_rows) * 11 * seconds);     // coalesced to 10 a second per row
}
