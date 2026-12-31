// SPDX-License-Identifier: Apache-2.0
// Shared by the Phase 8 order-service tests: OrderService over the demo broker (TradeRig) and helpers that publish
// broker updates and executions by hand. Synthetic only.
#pragma once

#include "test_support.hpp"

#include "demo/demo_broker.hpp"
#include "trading/journal.hpp"
#include "trading/order_service.hpp"

namespace swa_test {

using namespace swa;
using market::OrderState;
using market::Side;
using swa::orders::Issue;


inline bool has(const QVector<Issue>& list, const QString& code, Issue::Level level) {
    for (const auto& i : list)
        if (i.code == code && i.level == level) return true;
    return false;
}

inline QString codes(const QVector<Issue>& list) {
    QStringList out;
    for (const auto& i : list) out << QString("%1:%2").arg(int(i.level)).arg(i.code);
    return out.join(", ");
}

// Stock sales that open a short position are refused by default (0013): for a test that sells what isn't held.
inline void allow_short_stock(swa::orders::OrderService& svc, bool on = true) {
    auto l = svc.limits();
    l.allow_short_stock = on;
    svc.set_limits(l);
}

struct TradeRig {
    QTemporaryDir dir;
    std::unique_ptr<store::UserStore> user = store::UserStore::open(dir.path() + "/user2.db");
    hub::DataHub hub;
    std::unique_ptr<demo::DemoBroker> broker;
    std::unique_ptr<swa::orders::OrderJournal> journal;
    std::unique_ptr<swa::orders::OrderService> svc;
    Millis clock{1'800'000'000'000};
    double bid{10.00}, ask{10.05};
    Millis quote_age{0};
    bool stream{true}, delayed{false}, have_quote{true}, session{true};
    bool session_known{true};  // false: the calendar can't say whether the regular session is open
    bool hub_quotes{false};    // true: OrderService reads quotes through its own path (the hub), not the injected function
    // The instrument lookup of the store this app runs on (what main.cpp gives OrderService). Unset: stored ids are kept.
    std::function<std::optional<Instrument>(const Instrument&)> master_lookup;
    QString broker_id{"demo"}, account{"DEMO001"};

    explicit TradeRig(demo::DemoBroker::Options o = {}) {
        o.fill_interval_ms = 0;
        broker_id = o.id;
        account = o.account;
        broker = std::make_unique<demo::DemoBroker>(hub, o);
        broker->set_quote_fn([this](const Instrument&) -> std::optional<std::pair<double, double>> {
            if (!have_quote) return std::nullopt;
            return std::pair{bid, ask};
        });
        broker->start();
        make_service();
        svc->set_account_enabled(o.id, o.account, true);
        // Ready: the service has the account's paper/live flag and a position list of this connection.
        REQUIRE(spin_until([this] { return svc->paper_of(broker_id, account) == market::PaperFlag::Paper && svc->positions_complete(broker_id); }));
    }
    ~TradeRig() {
        svc.reset();
        broker->stop();
    }
    void make_service() {
        journal = std::make_unique<swa::orders::OrderJournal>(*user);
        svc = std::make_unique<swa::orders::OrderService>(hub, *journal, user.get());
        svc->set_env(make_env());
        // The router must write an op within most of this wait, which starts before the journal's commit: 200 ms was too short
        // for a slow disk (CI). A test that waits for Unknown waits this long.
        svc->set_ack_timeout_ms(1500);
        svc->add_router(broker.get());
    }
    swa::orders::OrderService::Env make_env() {
        swa::orders::OrderService::Env env;
        env.now = [this] { return clock; };
        if (!hub_quotes)
            env.quote = [this](const Instrument&) -> std::optional<market::MarketQuote> {
                if (!have_quote) return std::nullopt;
                market::MarketQuote q;
                q.bid = bid;
                q.ask = ask;
                q.last = (bid + ask) / 2;
                q.bid_time = q.ask_time = q.last_time = clock - quote_age;
                q.stream = stream;
                q.delayed = delayed;
                return q;
            };
        env.regular_session = [this](const Instrument&, Millis) -> std::optional<bool> {
            if (!session_known) return std::nullopt;
            return session;
        };
        env.current_instrument = master_lookup;
        return env;
    }
    // From here OrderService::quote() reads what the providers published on the hub (SnapshotTopic, OptionTickTopic,
    // FeedStatusTopic), the path the app uses, instead of the injected quote function.
    void use_hub_quotes() {
        hub_quotes = true;
        svc->set_env(make_env());
    }
    // The app stops (as a killed process would) and starts again on the same database.
    void restart() {
        svc.reset();
        journal->flush();
        journal.reset();
        // A new process has an empty hub: the last report isn't given to the new service.
        hub.clear_last(market::OrdersTopic{broker_id});
        hub.clear_last(market::ExecutionsTopic{broker_id});
        make_service();
        spin_until([this] { return svc->paper_of(broker_id, account) != market::PaperFlag::Unknown; });
    }
    static Instrument stock(const QString& code = "DEMO1") {
        Instrument in;
        in.id = 1;
        in.code = code;
        return in;
    }
    static Instrument option(const QString& code = "DEMO1260116C00010000") {
        Instrument in;
        in.id = 2;
        in.code = code;
        in.exchange = "USOPT";
        in.kind = InstrumentKind::Option;
        in.multiplier = 100;
        return in;
    }
    market::OrderRequest request(const Instrument& in, Side side, double qty, double limit = kNaN) {
        market::OrderRequest r;
        r.broker = "demo";
        r.account = "DEMO001";
        r.instrument = in;
        broker->resolve(in, [&r](market::BrokerContract c) { r.contract = c; });
        r.side = side;
        r.quantity = qty;
        r.type = std::isfinite(limit) ? market::OrderType::Limit : market::OrderType::Market;
        r.limit_price = limit;
        return r;
    }
    swa::orders::Draft place(const Instrument& in, Side side, double qty, double limit = kNaN) {
        swa::orders::Draft d;
        d.request = request(in, side, qty, limit);
        return d;
    }
    QVector<Issue> issues(const swa::orders::Draft& d) { return svc->validate(d); }
    // Confirmed and handed to the router, with no turn of the event loop: a router that waits before it writes hasn't
    // written yet when this returns, however slow the machine is.
    swa::orders::SubmitResult submit(const swa::orders::Draft& d, const QSet<QString>& acks = {}) {
        QVector<Issue> list;
        auto c = svc->confirm(d, acks, &list);
        if (!c) {
            swa::orders::SubmitResult r;
            r.issues = list;
            r.message = "not confirmed: " + codes(list);
            return r;
        }
        return svc->submit(*c);
    }
    // submit(), and time for the answer.
    swa::orders::SubmitResult send(const swa::orders::Draft& d, const QSet<QString>& acks = {}) {
        auto r = submit(d, acks);
        spin(30);
        return r;
    }
    const swa::orders::TrackedOrder& order(const QString& ref) {
        const auto* o = svc->order(ref);
        REQUIRE(o);
        return *o;
    }
    template <class F>
    bool spin_until(F done, int ms = 5000) {
        for (int i = 0; i < ms / 10 && !done(); ++i) spin(10);
        return done();
    }
    // The broker publishes the account as `flag` and the service has taken it.
    void set_paper_flag(market::PaperFlag flag) {
        broker->set_paper_flag(flag);
        REQUIRE(spin_until([&] { return svc->paper_of(broker_id, account) == flag; }));
    }
    // The service has a complete position list with this quantity (0 when the symbol isn't held).
    void wait_position(const QString& symbol, double qty) {
        REQUIRE(spin_until([&] { return svc->position(broker_id, account, symbol) == std::optional<double>(qty); }));
    }
    void wait_positions_incomplete() { REQUIRE(spin_until([&] { return !svc->positions_complete(broker_id); })); }
    // After broker->reconnect(): the service holds a position list of the new connection again.
    void wait_reconnected() { REQUIRE(spin_until([&] { return svc->positions_complete(broker_id); })); }
    void go_live() {
        set_paper_flag(market::PaperFlag::Live);
        svc->set_live_signed_off(true);
    }
};


inline market::OrderUpdate update_for(TradeRig& rig, const QString& ref, OrderState state, const QString& source = "order_status") {
    market::OrderUpdate u;
    u.handle = {"demo", ref, rig.order(ref).broker_order_id};
    u.state = state;
    u.account = "DEMO001";
    u.source = source;
    u.app_owned = true;
    u.time = QDateTime::currentMSecsSinceEpoch();
    return u;
}

inline market::OrderDetails details_of(double qty, double limit) {
    return market::OrderDetails{"DEMO1", Side::Buy, qty, market::OrderType::Limit, limit, market::Tif::Day};
}

inline void publish(TradeRig& rig, const market::OrderUpdate& u) {
    rig.hub.publish(market::OrdersTopic{"demo"}, u);
    spin(30);
}

inline market::Execution exec_for(const QString& id, const QString& broker_order_id, const QString& perm, double qty, Millis time = 0) {
    market::Execution x;
    x.account = "DEMO001";
    x.exec_id = id;
    x.symbol = "DEMO1";
    x.side = Side::Buy;
    x.qty = qty;
    x.price = 9.00;
    x.time = time ? time : QDateTime::currentMSecsSinceEpoch();
    x.received = x.time;  // a live report: the app's receipt time on the local clock
    x.broker_order_id = broker_order_id;
    x.perm_ref = perm;
    return x;
}

}  // namespace swa_test
