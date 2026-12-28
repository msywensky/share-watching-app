// SPDX-License-Identifier: Apache-2.0
// SWA tests: the option chain (docs/ib-alpaca-trading-plan.md, Phase 3). Synthetic fixtures only:
// made-up tickers, strikes and quotes; the Alpaca JSON is hand-written in the documented shape.
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTableView>

#include <DockAreaWidget.h>
#include <DockManager.h>
#include <DockWidget.h>
#include <FloatingDockContainer.h>
#include <QScreen>
#include <QSplitter>

#include "app/platform.hpp"
#include "market/symbology.hpp"
#include "options/options.hpp"
#include "test_support.hpp"
#include "ui/chart_prefs.hpp"
#include "ui/column_chooser.hpp"
#include "ui/link_button.hpp"
#include "ui/option_chain.hpp"

namespace {

// 2026-12-08 15:00 UTC: a Tuesday, 10:00 in New York.
const Millis kNow = QDateTime(QDate(2026, 12, 8), QTime(15, 0), QTimeZone::UTC).toMSecsSinceEpoch();

Instrument make_stock(market::InstrumentMaster& master, const QString& code) {
    Instrument in;
    in.code = code;
    in.name = code + " Synthetic Inc";
    in.synthetic = true;
    in.id = master.ensure(in);
    return in;
}

// A chain provider the test drives: strikes 80..120 by 5 for root "AAA" (and "AAA1" when asked);
// `hold` keeps contract answers until release().
struct FakeChain final : market::IOptionChainProvider {
    QString id() const override { return "fake"; }
    QString feed() const override { return "test"; }
    QVector<QDate> exp{QDate(2026, 12, 11), QDate(2026, 12, 18), QDate(2027, 1, 15)};
    QVector<double> strikes{80, 85, 90, 95, 100, 105, 110, 115, 120};
    QVector<market::OptionRoot> roots{{"AAA", 100, true}};
    int spec_calls = 0, contract_calls = 0;
    bool hold = false;
    QVector<std::function<void()>> pending;
    void expiries(const Instrument&, quint64 gen, std::function<void(market::ChainSpec)> done) override {
        ++spec_calls;
        market::ChainSpec s;
        s.provider = id();
        s.feed = feed();
        s.generation = gen;
        s.expiries = exp;
        s.strikes = strikes;
        s.roots = roots;
        done(s);
    }
    void contracts(const Instrument&, const QDate& expiry, const QString& root, quint64 gen,
                   std::function<void(market::ChainContracts)> done) override {
        ++contract_calls;
        auto answer = [this, expiry, root, gen, done] {
            market::ChainContracts r;
            r.generation = gen;
            for (double k : strikes)
                for (QChar right : {QChar('C'), QChar('P')}) {
                    market::ChainContract c;
                    c.instrument.code = market::symbology::occ_compact({root, expiry, right, k});
                    c.instrument.exchange = "USOPT";
                    c.instrument.kind = InstrumentKind::Option;
                    c.instrument.expiry = expiry;
                    c.instrument.strike = k;
                    c.instrument.right = right;
                    c.instrument.multiplier = root == "AAA1" ? 50 : 100;
                    c.instrument.option_root = root;
                    c.instrument.synthetic = true;
                    c.open_interest = 1000 + k;
                    c.oi_date = QDate(2026, 12, 7);
                    r.contracts.push_back(c);
                }
            done(r);
        };
        if (hold) pending.push_back(answer);
        else answer();
    }
    void release(int i) { pending.takeAt(i)(); }
};

hub::QuoteSnapshot snap(InstrumentId id, double last, double prev = 100) {
    hub::QuoteSnapshot q;
    q.instrument = id;
    q.last = last;
    q.previous_close = prev;
    q.time = kNow;
    q.source = "demo";
    return q;
}

}  // namespace

// ================================================================ pure functions
TEST_CASE("expiry labels mark monthlies and count days across a daylight-saving change", "[options]") {
    CHECK(options::is_monthly(QDate(2026, 12, 18)));   // third Friday
    CHECK_FALSE(options::is_monthly(QDate(2026, 12, 11)));
    CHECK_FALSE(options::is_monthly(QDate(2026, 12, 24)));
    CHECK(options::is_monthly(QDate(2025, 4, 17)));    // Good Friday 2025-04-18: the Thursday before
    CHECK_FALSE(options::is_monthly(QDate(2025, 4, 18)));
    // Dates, not hours: 2026-11-01 (DST ends) and 2026-03-08 (DST starts) don't shift the count.
    CHECK(options::days_to_expiry(QDate(2026, 11, 6), QDate(2026, 10, 30)) == 7);
    CHECK(options::days_to_expiry(QDate(2026, 3, 13), QDate(2026, 3, 6)) == 7);
    CHECK(options::days_to_expiry(QDate(2026, 12, 8), QDate(2026, 12, 8)) == 0);
    CHECK(options::expiry_label(QDate(2026, 12, 18), QDate(2026, 12, 4)) == "Fri 18 Dec 2026 · 14d · M");
    CHECK(options::expiry_label(QDate(2026, 12, 11), QDate(2026, 12, 8)).endsWith("3d · W"));
}

TEST_CASE("the strike window stays inside the list at both ends", "[options]") {
    const QVector<double> k{80, 85, 90, 95, 100};
    CHECK(options::nearest_strike(k, 91) == 2);
    CHECK(options::nearest_strike(k, 87.5) == 1);  // a tie takes the lower strike
    CHECK(options::nearest_strike(k, 1000) == 4);
    CHECK(options::nearest_strike(k, kNaN) == -1);
    CHECK(options::nearest_strike({}, 90) == -1);
    CHECK(options::strike_window(9, 4, 4) == QPair<int, int>(2, 6));
    CHECK(options::strike_window(9, 0, 4) == QPair<int, int>(0, 4));  // bottom end
    CHECK(options::strike_window(9, 8, 4) == QPair<int, int>(5, 9));  // top end
    CHECK(options::strike_window(3, 1, 10) == QPair<int, int>(0, 3)); // fewer strikes than asked
    CHECK(options::strike_window(9, 4, 0) == QPair<int, int>(0, 9));  // all
}

TEST_CASE("the default option class is the ticker's root with multiplier 100", "[options]") {
    market::ChainSpec s;
    s.roots = {{"AAA1", 100, false}, {"AAA", 100, true}, {"AAA2", 50, false}};
    CHECK(options::default_root(s, "AAA") == "AAA");
    // Not the alphabetically first: an adjusted root never wins over a standard one.
    s.roots = {{"AAA1", 100, false}, {"XAA", 100, true}};
    CHECK(options::default_root(s, "AAA") == "XAA");
    // A long ticker whose root is shortened (OCC roots have at most 6 characters).
    s.roots = {{"LONGTI", 100, true}};
    CHECK(options::default_root(s, "LONGTICK") == "LONGTI");
    s.roots.clear();
    CHECK(options::default_root(s, "AAA").isEmpty());
}

TEST_CASE("a snapshot older than a streamed value never overwrites it", "[options]") {
    hub::OptionTick row, t;
    t.bid = {1.10, 1000, hub::FieldOrigin::Stream};
    CHECK(options::merge_tick(row, t));
    hub::OptionTick old;
    old.bid = {1.00, 900, hub::FieldOrigin::Snapshot};
    old.ask = {1.20, 900, hub::FieldOrigin::Snapshot};
    CHECK(options::merge_tick(row, old));  // the ask is new
    CHECK(row.bid.value == 1.10);
    CHECK(row.ask.value == 1.20);
    hub::OptionTick invalid;  // fields without values change nothing
    CHECK_FALSE(options::merge_tick(row, invalid));
}

// ================================================================ store
TEST_CASE("upsert_chain stores the underlying first and keeps each contract's root and multiplier", "[options][store]") {
    TempStores s;
    market::InstrumentMaster master(*s.market);
    Instrument und;
    und.code = "BBB";
    und.synthetic = true;  // not stored yet: upsert_chain adds it first
    QVector<market::ChainContract> cs;
    for (const auto& [root, mult] : {std::pair{QString("BBB"), 100.0}, std::pair{QString("BBB1"), 50.0}}) {
        market::ChainContract c;
        c.instrument.code = market::symbology::occ_compact({root, QDate(2026, 12, 18), 'C', 40});
        c.instrument.kind = InstrumentKind::Option;
        c.instrument.exchange = "USOPT";
        c.instrument.expiry = QDate(2026, 12, 18);
        c.instrument.strike = 40;
        c.instrument.right = 'C';
        c.instrument.multiplier = mult;
        c.instrument.option_root = root;
        c.open_interest = 321;
        c.oi_date = QDate(2026, 12, 7);
        cs.push_back(c);
    }
    const auto stored = master.upsert_chain(und, QDate(2026, 12, 18), "fake", "test", "BBB", cs, kNow);
    REQUIRE(stored.size() == 2);
    const auto u = master.resolve("BBB");
    REQUIRE(u);
    for (const auto& in : stored) {
        CHECK(in.valid());
        CHECK(in.underlying == u->id);
    }
    CHECK(stored[1].option_root == "BBB1");
    CHECK(stored[1].multiplier == 50);
    const store::ChainKey key{"fake", "test", u->id, QDate(2026, 12, 18), "BBB"};
    CHECK(s.market->chain_fetched_at(key) == kNow);
    const auto rows = s.market->chain(u->id, QDate(2026, 12, 18), "BBB1");
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].open_interest == 321);
    CHECK(rows[0].oi_date == QDate(2026, 12, 7));
}

// ================================================================ service
TEST_CASE("the chain service loads, caches contracts per trading day and centres on the price", "[options][service]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    const Instrument aaa = make_stock(master, "AAA");
    hub.publish(hub::SnapshotTopic{aaa.id}, snap(aaa.id, 101));
    FakeChain fake;
    Millis t = kNow;
    {
        options::OptionChainService svc(hub, master, cal, nullptr, [&t] { return t; });
        svc.set_provider(&fake);
        svc.set_strike_count(4);
        svc.set_underlying(aaa);
        spin(50);
        CHECK(svc.expiry() == QDate(2026, 12, 11));
        CHECK(svc.root() == "AAA");
        REQUIRE(svc.rows().size() == 4);
        CHECK(svc.centre_strike() == 100);
        CHECK(svc.rows()[0].strike == 90);
        CHECK(svc.rows()[3].strike == 105);
        CHECK(svc.rows()[0].call.valid());
        CHECK(svc.rows()[0].put.valid());
        CHECK(svc.rows()[0].call_tick.open_interest.value == 1090);  // OI seeded from the contract list
        CHECK(svc.requests() == 1);
        // An option symbol selects its underlying.
        svc.set_underlying(svc.rows()[0].call);
        CHECK(svc.underlying().id == aaa.id);
    }
    // Another service (a restart) the same trading day: the contracts come from the store.
    {
        options::OptionChainService svc(hub, master, cal, nullptr, [&t] { return t; });
        svc.set_provider(&fake);
        svc.set_underlying(aaa);
        spin(50);
        CHECK(svc.requests() == 0);
        CHECK(fake.contract_calls == 1);
        CHECK_FALSE(svc.rows().isEmpty());
    }
    // The next trading day the list is fetched again.
    t = kNow + 86400000;
    {
        options::OptionChainService svc(hub, master, cal, nullptr, [&t] { return t; });
        svc.set_provider(&fake);
        svc.set_underlying(aaa);
        spin(50);
        CHECK(svc.requests() == 1);
        CHECK(fake.contract_calls == 2);
    }
}

TEST_CASE("an expiry change drops the stale response, and concurrent fetches share one call", "[options][service]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    const Instrument aaa = make_stock(master, "AAA");
    hub.publish(hub::SnapshotTopic{aaa.id}, snap(aaa.id, 101));
    FakeChain fake;
    fake.hold = true;
    auto clock = [] { return kNow; };
    options::OptionChainService a(hub, master, cal, nullptr, clock), b(hub, master, cal, nullptr, clock);
    a.set_provider(&fake);
    b.set_provider(&fake);
    const int merged_before = options::OptionChainService::merged_requests();
    a.set_underlying(aaa);
    b.set_underlying(aaa);
    spin(20);
    CHECK(fake.contract_calls == 1);  // b joined a's request
    CHECK(options::OptionChainService::merged_requests() > merged_before);
    // The user moves a to the next expiry before the first answer arrives (debounced).
    a.set_expiry(QDate(2026, 12, 18));
    CHECK(fake.contract_calls == 1);
    spin(options::OptionChainService::kExpiryDebounceMs + 100);
    REQUIRE(fake.pending.size() == 2);
    fake.release(1);  // the 18 Dec answer first
    spin(20);
    REQUIRE_FALSE(a.rows().isEmpty());
    CHECK(a.rows()[0].call.expiry == QDate(2026, 12, 18));
    fake.release(0);  // then the stale 11 Dec answer: a ignores it, b takes it
    spin(20);
    CHECK(a.rows()[0].call.expiry == QDate(2026, 12, 18));
    REQUIRE_FALSE(b.rows().isEmpty());
    CHECK(b.rows()[0].call.expiry == QDate(2026, 12, 11));
}

TEST_CASE("switch gate: late answers from a previous provider or class are never shown", "[options][service]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    const Instrument aaa = make_stock(master, "AAA");
    hub.publish(hub::SnapshotTopic{aaa.id}, snap(aaa.id, 100));
    FakeChain a, b;
    b.strikes = {60, 70, 80, 90, 100, 110, 120, 130, 140};  // tells B's rows from A's
    struct Named final : market::IOptionChainProvider {
        FakeChain& f;
        explicit Named(FakeChain& x) : f(x) {}
        QString id() const override { return "fake-b"; }
        QString feed() const override { return "test"; }
        void expiries(const Instrument& u, quint64 g, std::function<void(market::ChainSpec)> d) override { f.expiries(u, g, std::move(d)); }
        void contracts(const Instrument& u, const QDate& e, const QString& r, quint64 g, std::function<void(market::ChainContracts)> d) override {
            f.contracts(u, e, r, g, std::move(d));
        }
    } pb(b);
    a.hold = b.hold = true;
    options::OptionChainService svc(hub, master, cal, nullptr, [] { return kNow; });
    svc.set_strike_count(0);
    svc.set_provider(&a);
    svc.set_underlying(aaa);
    spin(20);
    REQUIRE(a.pending.size() == 1);
    // Switch to B and back to A with the first request still in flight, same expiry.
    svc.set_provider(&pb);
    spin(20);
    REQUIRE(b.pending.size() == 1);
    b.release(0);
    spin(20);
    REQUIRE_FALSE(svc.rows().isEmpty());
    CHECK(svc.rows().front().strike == 60);  // B's chain
    a.release(0);                            // A's late answer: dropped, B's rows stay
    spin(20);
    CHECK(svc.rows().front().strike == 60);
    // A different class while its answer is in flight: the old class's answer is dropped too.
    a.roots = {{"AAA", 100, true}, {"AAA1", 50, false}};
    svc.set_provider(&a);
    spin(20);
    REQUIRE(a.pending.size() == 1);
    svc.set_root("AAA1");
    spin(20);
    REQUIRE(a.pending.size() == 2);
    a.release(1);  // AAA1
    spin(20);
    REQUIRE_FALSE(svc.rows().isEmpty());
    CHECK(svc.rows().front().call.option_root == "AAA1");
    a.release(0);  // the late AAA answer
    spin(20);
    CHECK(svc.rows().front().call.option_root == "AAA1");
    // A switch of the live provider clears streamed values; contract-list OI stays.
    hub.publish(hub::LiveGenerationTopic{}, quint64(1));  // the start-up generation: nothing to clear
    spin(20);
    hub::OptionTick t;
    t.instrument = svc.rows().front().call.id;
    t.bid = {1.0, kNow, hub::FieldOrigin::Stream};
    svc.set_active(true);
    hub.publish(hub::OptionTickTopic{t.instrument}, t);
    spin(200);
    REQUIRE(svc.rows().front().call_tick.bid.valid());
    hub.publish(hub::LiveGenerationTopic{}, quint64(2));  // a live-provider switch
    spin(50);
    CHECK_FALSE(svc.rows().front().call_tick.bid.valid());
    CHECK(svc.rows().front().call_tick.open_interest.valid());
}

TEST_CASE("the chain re-centres only after the price stays a strike away for ten seconds", "[options][service]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    const Instrument aaa = make_stock(master, "AAA");
    hub.publish(hub::SnapshotTopic{aaa.id}, snap(aaa.id, 100));
    FakeChain fake;
    Millis t = kNow;
    options::OptionChainService svc(hub, master, cal, nullptr, [&t] { return t; });
    svc.set_provider(&fake);
    svc.set_strike_count(4);
    svc.set_underlying(aaa);
    svc.set_active(true);
    spin(50);
    REQUIRE(svc.centre_strike() == 100);
    // One strike away: no re-centre at all.
    hub.publish(hub::SnapshotTopic{aaa.id}, snap(aaa.id, 104));
    spin(400);
    t += options::OptionChainService::kRecentreHoldMs + 1;
    svc.check_recentre();
    CHECK(svc.centre_strike() == 100);
    // Two strikes away: held for less than ten seconds, then longer.
    hub.publish(hub::SnapshotTopic{aaa.id}, snap(aaa.id, 111));
    spin(400);
    t += 5000;
    svc.check_recentre();
    CHECK(svc.centre_strike() == 100);
    t += options::OptionChainService::kRecentreHoldMs;
    svc.check_recentre();
    CHECK(svc.centre_strike() == 110);
}

TEST_CASE("the chain doesn't re-centre while held, and does soon after the hold ends", "[options][service][quicktrade]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    const Instrument aaa = make_stock(master, "AAA");
    hub.publish(hub::SnapshotTopic{aaa.id}, snap(aaa.id, 100));
    FakeChain fake;
    Millis t = kNow;
    options::OptionChainService svc(hub, master, cal, nullptr, [&t] { return t; });
    svc.set_provider(&fake);
    svc.set_strike_count(4);
    svc.set_underlying(aaa);
    svc.set_active(true);
    spin(50);
    REQUIRE(svc.centre_strike() == 100);
    svc.hold_recentre(true);  // the pointer is over the chain
    hub.publish(hub::SnapshotTopic{aaa.id}, snap(aaa.id, 111));
    spin(400);
    svc.check_recentre();
    t += options::OptionChainService::kRecentreHoldMs + 1;
    svc.check_recentre();
    CHECK(svc.centre_strike() == 100);  // due, but held
    svc.hold_recentre(false);
    svc.check_recentre();
    CHECK(svc.centre_strike() == 110);  // the drift kept its start: at once
    svc.hold_recentre(true);
    svc.centre_now();  // the Centre button is never held
    CHECK(svc.centre_strike() == 110);
}

TEST_CASE("the chain holds live demand only while active, pinned at chain priority", "[options][service]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    const Instrument aaa = make_stock(master, "AAA");
    hub.publish(hub::SnapshotTopic{aaa.id}, snap(aaa.id, 100));
    FakeChain fake;
    options::OptionChainService svc(hub, master, cal, nullptr, [] { return kNow; });
    svc.set_provider(&fake);
    svc.set_strike_count(2);
    svc.set_underlying(aaa);
    spin(50);
    REQUIRE(svc.rows().size() == 2);
    const QString call = QString::number(svc.rows()[0].call.id);
    CHECK(hub.demand_priority("optiontick", call) == hub::NoDemand);
    svc.set_active(true);
    CHECK(hub.demand_priority("optiontick", call) == hub::ChainDemand);
    CHECK(hub.demand_pinned("optiontick", call));
    CHECK(hub.demand_channels("optiontick", call) == hub::QuotesChannel);
    CHECK(hub.demand_priority("snapshot", QString::number(aaa.id)) == hub::ChainUnderlyingDemand);
    svc.set_row_channels(hub::QuotesChannel | hub::TradesChannel);
    CHECK(hub.demand_channels("optiontick", call) == (hub::QuotesChannel | hub::TradesChannel));
    svc.set_active(false);
    CHECK(hub.demand_priority("optiontick", call) == hub::NoDemand);
    CHECK(hub.demand_priority("snapshot", QString::number(aaa.id)) == hub::NoDemand);
}

TEST_CASE("pinned chain rows take at most half a pool and then compete as unpinned", "[options][live]") {
    market::ResourceAllocator alloc;
    alloc.set_pools({{"option_quotes", 10}});
    alloc.set_cost([](const market::LiveDemand&) { return QVector<market::ResourceCost>{{"option_quotes", 1}}; });
    QVector<market::LiveDemand> ds;
    for (int i = 1; i <= 8; ++i) {
        market::LiveDemand d;
        d.instrument.id = i;
        d.priority = hub::ChainDemand;
        d.channels = hub::QuotesChannel;
        d.pinned = true;
        ds.push_back(d);
    }
    for (int i = 100; i < 104; ++i) {
        market::LiveDemand d;
        d.instrument.id = i;
        d.priority = hub::WatchlistDemand;
        d.channels = hub::QuotesChannel;
        ds.push_back(d);
    }
    const auto r = alloc.allocate(ds);
    CHECK(r.granted.size() == 10);
    int chain = 0;
    for (const auto& g : r.granted) chain += g.priority == hub::ChainDemand;
    CHECK(chain == 8);  // beyond the pinned half, chain rows still outrank the watchlist
    CHECK(r.overflow.size() == 2);
}

// ================================================================ Alpaca
TEST_CASE("Alpaca option contracts and snapshots parse from the documented shapes", "[options][alpaca]") {
    const QByteArray contracts = R"({"option_contracts":[
        {"id":"00000000-0000-0000-0000-000000000001","symbol":"ZZZ261218C00050000","name":"ZZZ Dec 18 2026 50 Call",
         "status":"active","tradable":true,"expiration_date":"2026-12-18","root_symbol":"ZZZ","underlying_symbol":"ZZZ",
         "type":"call","style":"american","strike_price":"50","multiplier":"100","size":"100",
         "open_interest":"1234","open_interest_date":"2026-12-07"},
        {"id":"00000000-0000-0000-0000-000000000002","symbol":"ZZZ1261218P00050000","status":"active","tradable":true,
         "expiration_date":"2026-12-18","root_symbol":"ZZZ1","underlying_symbol":"ZZZ","type":"put","style":"american",
         "strike_price":"50","multiplier":"100","size":"150"}],
        "next_page_token":"tok2"})";
    const auto page = alpaca::parse_option_contracts(contracts);
    REQUIRE(page.ok);
    CHECK(page.next_page == "tok2");
    REQUIRE(page.contracts.size() == 2);
    const auto& c = page.contracts[0];
    CHECK(c.contract.instrument.code == "ZZZ261218C00050000");
    CHECK(c.contract.instrument.right == 'C');
    CHECK(c.contract.instrument.strike == 50);
    CHECK(c.contract.instrument.expiry == QDate(2026, 12, 18));
    CHECK(c.contract.instrument.option_root == "ZZZ");
    CHECK(c.contract.open_interest == 1234);
    CHECK(c.contract.oi_date == QDate(2026, 12, 7));
    CHECK(c.standard());
    CHECK_FALSE(page.contracts[1].standard());  // adjusted root and deliverable
    CHECK(std::isnan(page.contracts[1].contract.open_interest));

    const QByteArray snaps = R"({"snapshots":{"ZZZ261218C00050000":{
        "latestQuote":{"t":"2026-12-08T15:00:00Z","bp":1.1,"bs":5,"ap":1.2,"as":7},
        "latestTrade":{"t":"2026-12-08T14:59:00Z","p":1.15,"s":2},
        "dailyBar":{"v":321},"prevDailyBar":{"c":1.05},
        "impliedVolatility":0.31,"greeks":{"delta":0.52,"gamma":0.04,"theta":-0.02,"vega":0.08}}},
        "next_page_token":null})";
    const auto sp = alpaca::parse_option_snapshots(snaps);
    REQUIRE(sp.ok);
    REQUIRE(sp.snapshots.size() == 1);
    const auto& o = sp.snapshots[0];
    CHECK(o.symbol == "ZZZ261218C00050000");
    CHECK(o.bid == Catch::Approx(1.1));
    CHECK(o.ask == Catch::Approx(1.2));
    CHECK(o.last == Catch::Approx(1.15));
    CHECK(o.volume == 321);
    CHECK(o.previous_close == Catch::Approx(1.05));
    CHECK(o.iv == Catch::Approx(0.31));
    CHECK(o.delta == Catch::Approx(0.52));
    CHECK(o.quote_time == kNow);
    CHECK(sp.next_page.isEmpty());
}

TEST_CASE("local greeks recover the volatility a Black-Scholes price was made with", "[options][alpaca]") {
    market::bs::Inputs in;
    in.spot = 100;
    in.strike = 105;
    in.years = 30.0 / 365;
    in.rate = 0.04;
    in.vol = 0.3;
    in.call = true;
    const double price = market::bs::price(in);
    const auto g = alpaca::local_greeks(100, 105, 30.0 / 365, 0.04, true, price);
    REQUIRE(g);
    CHECK(g->iv == Catch::Approx(0.3).epsilon(0.001));
    CHECK(g->delta > 0);
    CHECK(g->delta < 0.5);
    CHECK(g->gamma > 0);
    CHECK(g->theta < 0);
    CHECK(g->vega > 0);
    // A mid below intrinsic value has no volatility.
    CHECK_FALSE(alpaca::local_greeks(100, 80, 30.0 / 365, 0.04, true, 5.0));
}

// ================================================================ UI
namespace {
struct ChainUi {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal{*s.market, SWA_TEST_TZDATA};
    market::InstrumentMaster master{*s.market};
    history::HistoryService hist{*s.market, cal, master, hub};
    history::QuoteService quotes{hub, cal};
    indicators::IndicatorHost host{hist, master, cal, SWA_TEST_TZDATA};
    QTemporaryDir tmp;
    scripting::BuildService builds{tmp.path() + "/sdk", tmp.path() + "/builds"};
    FakeChain fake;
    options::OptionChainService chain{hub, master, cal, nullptr, [] { return kNow; }};
    ui::AppContext ctx;
    Instrument aaa, bbb;
    ChainUi() {
        ctx.hub = &hub;
        ctx.market = s.market.get();
        ctx.user = s.user.get();
        ctx.calendar = &cal;
        ctx.master = &master;
        ctx.history = &hist;
        ctx.quotes = &quotes;
        ctx.indicators = &host;
        ctx.builds = &builds;
        ctx.chain = &chain;
        ctx.option_capacity = [] { return 12; };
        chain.set_provider(&fake);
        aaa = make_stock(master, "AAA");
        bbb = make_stock(master, "BBB");
        hub.publish(hub::SnapshotTopic{aaa.id}, snap(aaa.id, 101));
        hub.publish(hub::SnapshotTopic{bbb.id}, snap(bbb.id, 99));
    }
};
}  // namespace

TEST_CASE("the chain keeps the user's column order when its fields change, and converts an older version's", "[options][ui][columns]") {
    ChainUi u;
    {
        // As an older version left it: stretched columns, the put Bid dragged to the front.
        ui::OptionChainModel model(u.chain);
        QTableView old;
        old.setModel(&model);
        old.horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        old.horizontalHeader()->setFirstSectionMovable(true);
        old.horizontalHeader()->moveSection(8, 0);
        u.s.user->set_setting("chain_columns", QString::fromLatin1(old.horizontalHeader()->saveState().toBase64()));
    }
    ui::OptionChainPanel p(u.ctx);
    p.resize(1200, 500);
    p.show();
    p.follow(u.aaa);
    spin(80);
    auto* h = p.view()->horizontalHeader();
    auto order = [&] { return p.columns()->order(); };
    CHECK_FALSE(u.s.user->has_setting("chain_columns"));
    REQUIRE(order().size() == 15);
    CHECK(order().mid(0, 2) == QStringList{"Put Bid", "Call Delta"});
    CHECK(h->logicalIndex(0) == 8);
    // Another field: the order stays.
    auto fields = ui::default_chain_fields();
    fields.push_back(ui::ChainField::Gamma);
    p.model()->set_fields(fields);
    CHECK(order().size() == 17);
    CHECK(order().contains("Put Gamma"));
    CHECK(order().indexOf("Put Bid") < order().indexOf("Call Delta"));
    // Bid taken out and put back returns to its place.
    fields.removeAll(ui::ChainField::Bid);
    p.model()->set_fields(fields);
    CHECK_FALSE(order().contains("Put Bid"));
    p.model()->set_fields(ui::default_chain_fields());
    spin(600);
    CHECK(order().mid(0, 2) == QStringList{"Put Bid", "Call Delta"});
    CHECK(order().indexOf("Call Bid") + 1 == order().indexOf("Strike"));
    // The columns still stretch across the window: their widths are never saved.
    const auto saved = QJsonDocument::fromJson(u.s.user->setting("chain_layout").toString().toUtf8()).object();
    CHECK(saved["order"].toArray().size() >= 15);
    CHECK(saved["widths"].toObject().isEmpty());
    CHECK(h->length() >= h->viewport()->width() - 1);
}

TEST_CASE("the chain window shows calls, strike and puts, and marks counts beyond capacity", "[options][ui]") {
    ChainUi u;
    ui::OptionChainPanel p(u.ctx);
    p.resize(1000, 500);
    p.show();
    p.follow(u.aaa);
    spin(80);
    auto* m = p.model();
    REQUIRE(m->rowCount() == 9);  // 10 asked, the fake lists 9 strikes
    REQUIRE(m->columnCount() == 15);  // 7 fields a side and the strike
    CHECK(m->strike_column() == 7);
    CHECK(m->headerData(6, Qt::Horizontal, Qt::DisplayRole).toString() == "Bid");  // calls mirrored: Bid by the strike
    CHECK(m->headerData(0, Qt::Horizontal, Qt::DisplayRole).toString() == "Delta");
    CHECK(m->headerData(8, Qt::Horizontal, Qt::DisplayRole).toString() == "Bid");
    CHECK(m->cell_text(4, 7) == "100");
    CHECK(m->cell_text(4, 2) == "1,100");  // call OI (column 2 is OI when mirrored)
    CHECK(m->contract_at(4, 6).right == 'C');
    CHECK(m->contract_at(4, 8).right == 'P');
    CHECK_FALSE(m->contract_at(4, 7).valid());
    CHECK(m->price_row() == 4);  // 100 <= 101 < 105
    // Strike counts: 2 x count contracts against a capacity of 12.
    auto* sb = p.strikes_box();
    CHECK(sb->itemText(sb->findData(6)) == "6");
    CHECK(sb->itemText(sb->findData(10)).contains(QString::fromUtf8("⚠")));
    CHECK_FALSE(p.class_box()->isVisibleTo(&p));  // one class: no class menu
    // The footer names the selected contract and its multiplier.
    p.view()->setCurrentIndex(m->index(4, 6));
    CHECK(p.footer()->text().contains(QString::fromUtf8("×100")));
    // A ticker with an adjusted class shows the class menu.
    u.fake.roots = {{"BBB", 100, true}, {"BBB1", 50, false}};
    p.follow(u.bbb);
    spin(80);
    CHECK(p.class_box()->isVisibleTo(&p));
    CHECK(p.class_box()->count() == 2);
    CHECK(u.chain.root() == "BBB");
    // Hidden (closed, another tab): every demand is released.
    const QString call = QString::number(u.chain.rows()[0].call.id);
    CHECK(u.hub.demand_priority("optiontick", call) == hub::ChainDemand);
    p.hide();
    CHECK(u.hub.demand_priority("optiontick", call) == hub::NoDemand);
}

namespace {
struct MainUi : ChainUi {
    std::unique_ptr<ui::MainWindow> owner;
    MainUi() { owner = std::make_unique<ui::MainWindow>(ctx); }
    ~MainUi() {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        owner.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
};
}  // namespace

TEST_CASE("the chain follows its link colour, picks up a new colour's symbol and never sends", "[options][ui][integration]") {
    MainUi u;
    auto& mw = *u.owner;
    mw.restore_workspace("no-such-workspace");
    REQUIRE(mw.chart_windows().size() == 1);
    auto* red = mw.chart_windows()[0];
    REQUIRE(red->set_instrument(u.aaa));
    auto* chain = mw.option_chain();
    REQUIRE(chain);
    CHECK(chain->link_group() == ui::MainWindow::kDefaultLinkGroup);  // new workspaces: Red
    // A symbol sent to Red (here from the watchlist) reaches the chain.
    mw.send_to_charts(ui::MainWindow::kDefaultLinkGroup, u.bbb, false);
    CHECK(u.chain.underlying().id == u.bbb.id);
    CHECK(red->instrument().id == u.bbb.id);
    // An option sent to the colour: the chain shows its underlying, and so does the chart.
    spin(50);
    REQUIRE_FALSE(u.chain.rows().isEmpty());
    const Instrument opt = u.chain.rows()[0].call;
    auto* green = mw.new_chart_window("AAA");
    REQUIRE(green);
    green->set_link_group(2);
    REQUIRE(green->set_instrument(u.aaa));
    mw.send_to_charts(ui::MainWindow::kDefaultLinkGroup, opt, false);
    CHECK(u.chain.underlying().id == u.bbb.id);
    CHECK(red->instrument().id == u.bbb.id);
    // Choosing Green loads Green's symbol at once.
    Q_EMIT chain->link_button()->group_chosen(2);
    CHECK(chain->link_group() == 2);
    CHECK(u.chain.underlying().id == u.aaa.id);
    // The chain never sends: typing a symbol into it leaves the charts alone.
    chain->follow(u.bbb);
    CHECK(green->instrument().id == u.aaa.id);
    // A colour without a chart keeps the chain's symbol.
    Q_EMIT chain->link_button()->group_chosen(4);
    CHECK(u.chain.underlying().id == u.bbb.id);
    // The link and symbol are saved with the workspace.
    mw.save_workspace("chain");
    chain->set_link_group(0);
    mw.restore_workspace("chain");
    CHECK(mw.option_chain()->link_group() == 4);
    CHECK(u.chain.underlying().id == u.bbb.id);
}

TEST_CASE("a watchlist option row sends its underlying ticker", "[options][ui]") {
    ChainUi u;
    u.chain.set_underlying(u.aaa);
    spin(50);
    REQUIRE_FALSE(u.chain.rows().isEmpty());
    const Instrument opt = u.chain.rows()[0].put;
    ui::WatchlistPanel w(u.ctx);
    CHECK(w.chart_target(opt).id == u.aaa.id);
    CHECK(w.chart_target(u.bbb).id == u.bbb.id);
    QVector<Instrument> sent;
    QObject::connect(&w, &ui::WatchlistPanel::open_symbol, [&sent](const Instrument& in, bool) { sent << in; });
    w.add_symbol(opt);
    spin(20);
    REQUIRE(w.model()->rowCount() >= 1);
    const int row = w.model()->rowCount() - 1;
    CHECK(w.model()->cell_text(row, "Symbol") == opt.display_name());
    Q_EMIT w.view()->doubleClicked(w.model()->index(row, 0));
    REQUIRE(sent.size() == 1);
    CHECK(sent[0].id == u.aaa.id);
}

TEST_CASE("the chain opens docked below the charts by default, or floating", "[options][ui][integration]") {
    MainUi u;
    auto& mw = *u.owner;
    mw.resize(1400, 900);
    mw.show();
    mw.restore_workspace("no-such-workspace");
    spin(50);
    REQUIRE(mw.chain_dock()->isClosed());
    mw.open_option_chain();
    spin(50);
    auto* d = mw.chain_dock();
    CHECK_FALSE(d->isClosed());
    CHECK_FALSE(d->isFloating());
    // Below the charts: the chain's area shares a vertical splitter with the chart, not the panels.
    auto* area = d->dockAreaWidget();
    REQUIRE(area);
    auto* column = qobject_cast<QSplitter*>(area->parentWidget());
    REQUIRE(column);
    CHECK(column->orientation() == Qt::Vertical);
    auto* chart_dock = mw.chart_dock(mw.chart_windows()[0]);
    CHECK(column->isAncestorOf(chart_dock));
    CHECK_FALSE(column->isAncestorOf(mw.watchlist()));
    CHECK(area->geometry().top() > 0);  // under the chart
    // Settings -> Charts: Floating.
    auto prefs = ui::load_chart_prefs(*u.s.user);
    prefs.chain_floating = true;
    ui::save_chart_prefs(*u.s.user, prefs);
    d->toggleView(false);
    mw.open_option_chain();
    spin(50);
    CHECK(d->isFloating());
    CHECK_FALSE(d->isClosed());
    // A usable size, not the size of the area it left (it was once a thin strip across the charts).
    auto* f = d->floatingDockContainer();
    REQUIRE(f);
    CHECK(f->width() >= std::min(ui::MainWindow::kChainFloatMin.width(), f->screen()->availableGeometry().width()));
    CHECK(f->height() >= std::min(ui::MainWindow::kChainFloatMin.height(), f->screen()->availableGeometry().height()));
}

TEST_CASE("a chain docked below the charts stays below all of them through every layout preset", "[options][ui][integration]") {
    MainUi u;
    auto& mw = *u.owner;
    mw.resize(1600, 1000);
    mw.show();
    mw.restore_workspace("no-such-workspace");
    spin(50);
    mw.open_option_chain();
    spin(50);
    auto* chain = mw.chain_dock();
    REQUIRE_FALSE(chain->isFloating());
    auto rect_of = [&](QWidget* w) { return QRect(w->mapTo(&mw, QPoint(0, 0)), w->size()); };
    // The chain spans the chart area only: under every chart, as wide as all of them, left of the panels.
    auto check_below = [&](const QString& preset) {
        INFO(preset.toStdString());
        REQUIRE(chain->dockAreaWidget());
        const QRect c = rect_of(chain->dockAreaWidget());
        int left = INT_MAX, right = INT_MIN, bottom = INT_MIN;
        for (auto* w : mw.chart_windows()) {
            auto* d = mw.chart_dock(w);
            if (!d->isVisible()) continue;  // a tab behind another
            const QRect r = rect_of(d->dockAreaWidget());
            left = std::min(left, r.left());
            right = std::max(right, r.right());
            bottom = std::max(bottom, r.bottom());
        }
        CHECK(c.top() > bottom);
        CHECK(std::abs(c.left() - left) <= 8);
        CHECK(std::abs(c.right() - right) <= 8);
        CHECK(c.right() < rect_of(mw.watchlist()).left());
        CHECK(rect_of(mw.watchlist()).top() < c.top());  // the panel column keeps its full height
    };
    check_below("opened");
    const int height = chain->dockAreaWidget()->height();
    for (const QString p : {"2 side by side", "2x2", "2 stacked", "1+2", "1+3", "2x3", "2x4", "1"}) {
        mw.apply_layout_preset(p);
        spin(80);
        CHECK_FALSE(chain->isClosed());
        check_below(p);
        CHECK(std::abs(chain->dockAreaWidget()->height() - height) <= 12);  // keeps its height
    }
    // Closed while the layout changes: it reopens below the new grid.
    chain->toggleView(false);
    mw.apply_layout_preset("2x2");
    spin(80);
    CHECK(chain->isClosed());
    mw.open_option_chain();
    spin(80);
    check_below("2x2, reopened");
    // Every chart closed, then a new one: it opens above the chain, not beside it.
    for (auto* w : mw.chart_windows()) mw.chart_dock(w)->closeDockWidget();
    spin(80);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    REQUIRE(mw.chart_windows().isEmpty());
    REQUIRE(mw.new_chart_window());
    spin(80);
    check_below("first chart after closing all");
    // A chain moved by hand (a tab beside the watchlist) is left where it was put.
    chain->dockManager()->addDockWidgetTabToArea(chain, mw.panel_docks()[0]->dockAreaWidget());
    spin(50);
    mw.apply_layout_preset("1+2");
    spin(80);
    CHECK(chain->dockAreaWidget() == mw.panel_docks()[0]->dockAreaWidget());
}

TEST_CASE("the side panels keep the sizes the owner gave them after a restart", "[ui][layout][integration]") {
    MainUi u;
    // As main.cpp starts: the workspace is restored before the event loop runs and before the window is shown.
    auto start = [&](const QString& name) {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        u.owner.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        u.owner = std::make_unique<ui::MainWindow>(u.ctx);
        u.owner->restore_workspace(name);
        u.owner->show();
        u.owner->resize(1600, 1000);
        spin(80);
        return u.owner.get();
    };
    // The column of side panels, and the splitter that holds it beside the charts.
    auto column = [&] { return qobject_cast<QSplitter*>(u.owner->panel_docks()[0]->dockAreaWidget()->parentWidget()); };
    auto beside_charts = [&] {
        auto* chart = u.owner->chart_dock(u.owner->chart_windows()[0]);
        for (QWidget* w = column()->parentWidget(); w; w = w->parentWidget())
            if (auto* s = qobject_cast<QSplitter*>(w); s && s->orientation() == Qt::Horizontal && s->isAncestorOf(chart)) return s;
        return static_cast<QSplitter*>(nullptr);
    };
    // Each part's share of its splitter, in percent.
    auto shares = [](const QSplitter* s) {
        QList<double> out;
        double total = 0;
        for (int v : s->sizes()) total += v;
        for (int v : s->sizes()) out << 100.0 * v / total;
        return out;
    };
    auto check_shares = [&](const QSplitter* s, const QList<double>& want) {
        REQUIRE(s);
        const QList<double> got = shares(s);
        REQUIRE(got.size() == want.size());
        for (int i = 0; i < got.size(); ++i) {
            CAPTURE(i);
            CHECK(std::abs(got[i] - want[i]) < 1.0);
        }
    };

    // A new workspace: Watchlist, Portfolio and Trigger events at 3 : 4 : 1.
    start("no-such-workspace");
    REQUIRE(column());
    REQUIRE(column()->orientation() == Qt::Vertical);
    check_shares(column(), {37.5, 50.0, 12.5});

    // The owner makes the Watchlist taller and the column wider, then closes the app.
    column()->setSizes({580, 260, 140});
    REQUIRE(beside_charts());
    beside_charts()->setSizes({1000, 600});
    spin(20);
    const QList<double> heights = shares(column());
    const QList<double> widths = shares(beside_charts());
    REQUIRE(heights[0] > 50);
    REQUIRE(widths[1] > 30);
    u.owner->close();
    for (int restart = 1; restart <= 2; ++restart) {
        CAPTURE(restart);
        start("__autosave__");
        check_shares(column(), heights);
        check_shares(beside_charts(), widths);
        u.owner->close();
    }
}

TEST_CASE("the chain reopens where Settings says and at a usable size, after a restart or closed while floating", "[options][ui][integration]") {
#if defined(__linux__)
    // Tests run on Qt's offscreen platform, which has no native windows: destroying a MainWindow that still
    // holds a floated dock segfaults in the plugin's backing store (Linux CI only). Not a user-visible path.
    SKIP("floated dock teardown crashes in Qt's offscreen platform plugin on Linux");
#endif
    MainUi u;
    auto make = [&] {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        u.owner.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        u.owner = std::make_unique<ui::MainWindow>(u.ctx);
        u.owner->resize(1600, 1000);
        u.owner->show();
        u.owner->restore_workspace();
        spin(80);
        return u.owner.get();
    };
    auto* mw = make();
    auto usable = [&](const char* when) {
        INFO(when);
        auto* chain = mw->chain_dock();
        REQUIRE_FALSE(chain->isClosed());
        CHECK_FALSE(chain->isFloating());
        auto* area = chain->dockAreaWidget();
        REQUIRE(area);
        auto* column = qobject_cast<QSplitter*>(area->parentWidget());
        REQUIRE(column);
        CHECK(column->orientation() == Qt::Vertical);
        CHECK(column->isAncestorOf(mw->chart_dock(mw->chart_windows()[0])));
        CHECK(area->height() >= std::min(ui::MainWindow::kChainDockedMin, column->height() / 2));
    };
    mw->open_option_chain();
    spin(80);
    usable("first opened");
    // Closed, then a restart: the layout keeps it at height 0, and reopening must not show only its title bar.
    mw->chain_dock()->toggleView(false);
    mw->save_workspace();
    mw = make();
    REQUIRE(mw->chain_dock()->isClosed());
    mw->open_option_chain();
    spin(80);
    usable("reopened after a restart");
    // Floated by hand and closed: docked is the default, so it reopens docked, at a usable size.
    mw->chain_dock()->setFloating();
    spin(80);
    REQUIRE(mw->chain_dock()->isFloating());
    mw->chain_dock()->toggleView(false);
    spin(50);
    mw->open_option_chain();
    spin(80);
    usable("reopened after closing it floating");
    // The same across a restart.
    mw->chain_dock()->setFloating();
    spin(50);
    mw->chain_dock()->toggleView(false);
    mw->save_workspace();
    mw = make();
    mw->open_option_chain();
    spin(80);
    usable("reopened after closing it floating, then a restart");
}

TEST_CASE("where windows cannot float (native Wayland) the chain opens docked and windows stay docked", "[options][ui][integration]") {
    ui::MainWindow::set_floating_supported(false);
    struct Reset { ~Reset() { ui::MainWindow::set_floating_supported(std::nullopt); } } reset;
    MainUi u;
    auto& mw = *u.owner;
    mw.resize(1400, 900);
    mw.show();
    mw.restore_workspace("no-such-workspace");
    spin(50);
    auto prefs = ui::load_chart_prefs(*u.s.user);
    prefs.chain_floating = true;
    ui::save_chart_prefs(*u.s.user, prefs);
    mw.open_option_chain();
    spin(50);
    auto* d = mw.chain_dock();
    CHECK_FALSE(d->isClosed());
    CHECK_FALSE(d->isFloating());
    CHECK_FALSE(d->features().testFlag(ads::CDockWidget::DockWidgetFloatable));
    for (auto* p : mw.panel_docks()) CHECK_FALSE(p->features().testFlag(ads::CDockWidget::DockWidgetFloatable));
    CHECK_FALSE(mw.chart_dock(mw.chart_windows()[0])->features().testFlag(ads::CDockWidget::DockWidgetFloatable));
}

TEST_CASE("on a Wayland desktop the app runs through XWayland unless the platform is chosen", "[ui]") {
    CHECK(app::linux_platform_override("", "wayland", "wayland-0", ":0") == "xcb");
    CHECK(app::linux_platform_override("", "", "wayland-0", ":0") == "xcb");
    CHECK(app::linux_platform_override("", "Wayland", "", ":1") == "xcb");
    CHECK(app::linux_platform_override("wayland", "wayland", "wayland-0", ":0").isEmpty());  // the user's choice
    CHECK(app::linux_platform_override("", "wayland", "wayland-0", "").isEmpty());          // no XWayland
    CHECK(app::linux_platform_override("", "x11", "", ":0").isEmpty());
}

TEST_CASE("the demo lists a synthetic chain and models option quotes with local greeks", "[options][demo]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    demo::DemoMarket dm(hub, cal);
    for (const auto& in : dm.instruments()) master.ensure(in);
    const auto und = master.resolve("DEMO2");
    REQUIRE(und);
    options::OptionChainService svc(hub, master, cal);
    svc.set_provider(&dm);
    svc.set_strike_count(6);
    svc.set_underlying(*und);
    REQUIRE(wait_until([&] { return !svc.rows().isEmpty(); }, 5000));
    CHECK(svc.rows().size() == 6);
    CHECK(svc.spec().roots.size() == 2);  // DEMO2 also lists an adjusted class
    CHECK(svc.root() == "DEMO2");         // the default is the ticker's standard root
    for (const auto& d : svc.expiries()) CHECK(d.dayOfWeek() <= Qt::Friday);
    // The greeks are read on the last expiry: on an expiry day's afternoon the nearest one has a minute left (the model's
    // floor), and an in-the-money call's delta is then exactly 1 (it failed so on Friday 2026-12-18).
    const auto expiries = svc.expiries();
    REQUIRE(expiries.size() >= 2);
    const QDate later = expiries.back();
    svc.set_expiry(later);
    svc.flush_expiry();
    REQUIRE(wait_until([&] { return svc.rows().size() == 6 && svc.rows()[3].call.expiry == later; }, 5000));
    const Instrument call = svc.rows()[3].call;
    REQUIRE(call.valid());
    CHECK(call.synthetic);
    CHECK(call.multiplier == 100);
    // Snapshots of option contracts come back as option ticks with a model IV.
    QVector<hub::OptionTick> ticks;
    auto sub = hub.subscribe(hub::OptionTickTopic{call.id}, &svc, [&ticks](const hub::OptionTick& t) { ticks << t; });
    dm.snapshot({call}, hub::QuotesChannel, QDateTime::currentMSecsSinceEpoch() + 5000, [](QVector<market::SnapshotResult>) {});
    REQUIRE(wait_until([&] { return !ticks.isEmpty(); }, 5000));
    const auto& t = ticks.back();
    CHECK(t.bid.valid());
    CHECK(t.ask.value >= t.bid.value);
    CHECK(t.iv.origin == hub::FieldOrigin::LocalModel);
    CHECK(t.delta.value > 0);
    CHECK(t.delta.value < 1);
    CHECK(t.previous_close.valid());
}
