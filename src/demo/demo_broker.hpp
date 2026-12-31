// SPDX-License-Identifier: Apache-2.0
// swa_demo: the demo broker (docs/ib-alpaca-trading-plan.md, Phase 8 item 7). A paper account with synthetic fills:
// limit orders fill when the synthetic bid/ask crosses the limit, market orders at the executable side. It feeds
// positions, the account summary and fills, so the whole trading UI runs offline and in tests.
//
// Two amend models: by default it keeps the order id on amend (as IB does); in replace mode an amend makes a new
// order (new id, the old one Replaced), with no commission and no preview (as Alpaca would). Tests can inject
// faults: dropped acknowledgements, duplicated and delayed events.
#pragma once

#include <QHash>
#include <QObject>
#include <QTimer>
#include <QVector>

#include <functional>
#include <map>
#include <optional>

#include "hub/hub.hpp"
#include "market/broker.hpp"

namespace swa::demo {

class DemoMarket;

class DemoBroker final : public QObject, public market::IBrokerAccount, public market::IOrderRouter {
    Q_OBJECT
public:
    struct Options {
        QString id{"demo"};          // broker id (tests run two side by side)
        QString account{"DEMO001"};
        bool replace_mode{false};    // amend = replace with a new order (modify_keeps_id false)
        double cash{100000};
        int fill_interval_ms{500};   // how often working limit orders are checked against the market (0 = only on tick())
        QString client_id;           // an API client id, as IB has (tests): each order is reported with the one it was placed as
        bool position_intent{false}; // tests: report that option orders carry an open-or-close intent (as Alpaca's do)
        bool no_stop_bracket_entry{false};  // tests: a bracket's entry is a limit or market order only (as Alpaca's)
        // Tests (B10): hold an order's price condition on another contract, as IB does (BrokerCapabilities::conditional_exits).
        // Such an order waits until the watched contract's price meets it (the mid stands in for the last trade), then works
        // as its own type. Off, as in the demo itself: the decision keeps option brackets on IB.
        bool conditional_exits{false};
        // Decision 0020: an option bracket's exits on the option's own price, held by the broker, its stop triggered from
        // the option's quotes. On, so --demo shows TP / SL on Quick Trade; a test turns it off to show the refusal.
        bool premium_option_brackets{true};
        // Tests: cancelling one exit cancels the other, the entry staying, as IB does with its OCA group
        // (BrokerCapabilities::exit_cancel_cancels_other).
        bool exit_cancel_cancels_other{false};
        // Decision 0024: a linked take profit and stop loss for a position already held (dispatch_exits). A test turns it off
        // to show the refusal. min_oco_stop_distance is the rule it reports (tests: as Alpaca's).
        bool exit_pairs{true};
        double min_oco_stop_distance{0};
        bool option_one_side{false};             // tests: as IB, which refuses orders on both sides of one option
        bool premium_paper_only{false};          // tests: option-price exits on paper accounts only, as IB says for now
    };
    struct Faults {
        bool drop_acks{false};       // no status after a place, amend or cancel (the order stays unacknowledged)
        bool duplicate_events{false};// every status and execution is published twice
        int delay_ms{0};             // statuses and executions arrive this much later
        bool refuse_dispatch{false}; // the router refuses before transmitting
        bool hold_dispatch{false};   // the router never answers a dispatch (a router waiting on the broker; nothing is sent)
        int delay_dispatch_ms{0};    // the router waits this long before it writes (a contract lookup); past the op's deadline it refuses
        bool status_separate{false}; // trading gated by the router's own checks, not its status (as Alpaca's router is)
        bool keep_orphan_exits{false};  // a bracket entry that ends unfilled leaves its exits working (the app must cancel them)
        int bracket_refuse_leg{-1};     // a broker breaking all-or-none: this leg (0 entry, 1 target, 2 stop) refused, the others written
                                        // (a pair with no entry: 1 leaves the stop alone; 2 refuses both, by dispatch_exits' contract)
        int reject_exit{-1};            // a pair: both written, then the broker rejects this one (1 target, 2 stop) and keeps the other
        bool bracket_short_results{false};  // dispatch_bracket answers for the first two legs only (the third was written)
        int bracket_lose_leg{-1};           // this leg answered sent, with an id, but the broker never got it (a socket that lost it)
        bool reconcile_incomplete{false};   // a reconcile reports what it has but says it didn't finish (TWS timing out)
    };
    // bid, ask for an instrument now; nullopt = no market (orders don't fill).
    using QuoteFn = std::function<std::optional<std::pair<double, double>>(const Instrument&)>;

    DemoBroker(hub::DataHub& hub, Options opts, QObject* parent = nullptr);
    ~DemoBroker() override;

    void set_market(DemoMarket* market) { market_ = market; }
    void set_quote_fn(QuoteFn fn) { quote_fn_ = std::move(fn); }
    void set_faults(const Faults& f) { faults_ = f; }
    void set_paper_flag(market::PaperFlag p);  // tests: publish the account as Live or Unknown
    void set_blocked(const QString& why) { blocked_ = why; }
    void set_client_id(const QString& id) { opts_.client_id = id; }  // tests: connect as another API client from now on

    // IBrokerAccount and IOrderRouter
    QString broker_id() const override { return opts_.id; }
    void start() override;
    void stop() override;
    market::BrokerCapabilities capabilities() const override;
    void resolve(const Instrument& in, std::function<void(market::BrokerContract)> done) override;
    void preview(const market::OrderRequest& req, std::function<void(market::OrderPreview)> done) override;
    quint64 connection_generation() const override { return generation_; }
    QString trading_blocked() const override;
    bool status_gates_trading() const override { return !faults_.status_separate; }
    QString client_id() const override { return opts_.client_id; }
    void dispatch(const market::OrderOp& op, std::function<void(market::DispatchResult)> done) override;
    void dispatch_bracket(const market::OrderOp& entry, const market::OrderOp& take_profit, const market::OrderOp& stop_loss,
                          std::function<void(QVector<market::DispatchResult>)> done) override;
    void dispatch_exits(const market::OrderOp& take_profit, const market::OrderOp& stop_loss,
                        std::function<void(QVector<market::DispatchResult>)> done) override;
    void reconcile(std::function<void(market::ReconcileResult)> done) override;
    void watch_orders(const QVector<WatchedOrder>& orders) override { watched_ = orders; ++watch_calls_; }
    const QVector<WatchedOrder>& watched() const { return watched_; }  // tests: the last list the order service gave
    int watch_calls() const { return watch_calls_; }

    // Tests and the demo.
    void tick();                                   // checks working limit orders against the market now
    void fill(const QString& broker_order_id, double qty, double price);  // a (partial) fill at a price
    void reconnect();                              // a new connection: generation + 1, positions reloaded
    void set_position(const QString& symbol, double qty, double avg_cost, double multiplier = 1, bool option = false);
    void publish_positions_incomplete();           // as after a disconnect, before the reload
    void correct_execution(const QString& exec_id, double qty);  // a broker correction of an earlier execution
    // The order changed outside the app, as in TWS: a new type and prices, reported with its details.
    void change_outside(const QString& broker_order_id, market::OrderType type, double limit, double stop);
    // The order cancelled outside the app (in TWS, say): a bracket entry's held exits go with it, unless keep_orphan_exits.
    void cancel_outside(const QString& broker_order_id);
    int open_orders() const;
    int dispatched() const { return dispatched_; }
    QString last_broker_order_id() const { return last_id_; }

private:
    QVector<WatchedOrder> watched_;
    int watch_calls_{0};
    struct Order {
        QString id, order_ref, account;
        QString client_id;  // the client it was placed as (IB reports that one, whoever asks)
        market::OrderRequest request;
        market::OrderState state{market::OrderState::Working};
        double filled{0}, value{0};
        QString replaced_by;
        bool triggered{false};  // a stop or stop-limit whose stop the market has touched (B1)
        bool condition_met{false};  // its price condition was met (B10): from then on it works as its own type
        // A bracket's exit (B2): its entry's broker id and the OCA group the two exits share. Held while the entry has
        // filled nothing; it fills at most what the entry filled, less what both exits filled; one filled cancels the other.
        QString parent_id, oca;
    };
    struct Holding {
        double qty{0}, avg_cost{0}, multiplier{1};
        bool option{false};
        QString symbol;
    };
    void publish_status();
    void publish_positions();
    void publish_order(const Order& o, const QString& source = "order_status");
    void publish_exec(const market::Execution& x);
    void later(std::function<void()> fn);
    void execute(Order& o, double qty, double price);
    void dispatch_bracket_now(QVector<market::OrderOp> ops, std::function<void(QVector<market::DispatchResult>)> done);
    bool held(const Order& o) const;
    double exit_capacity(const Order& o) const;  // what a bracket exit, or a held position's (0024), may still fill
    void dispatch_exits_now(QVector<market::OrderOp> ops, std::function<void(QVector<market::DispatchResult>)> done);
    void group_dispatch(const QVector<market::OrderOp>& ops, std::function<void()> now, const std::function<void(QVector<market::DispatchResult>)>& done);
    QString group_problem(const QVector<market::OrderOp>& ops) const;  // why none of a group can be written now
    void parent_ended(const Order& parent);      // a bracket entry ended: cancel or shrink its exits
    Order place_order(const market::OrderOp& op);
    std::optional<std::pair<double, double>> quote(const Instrument& in) const;
    market::BrokerContract contract_for(const Instrument& in) const;

    hub::DataHub& hub_;
    Options opts_;
    Faults faults_;
    DemoMarket* market_{nullptr};
    QuoteFn quote_fn_;
    market::PaperFlag paper_{market::PaperFlag::Paper};
    QString blocked_;
    bool running_{false};
    quint64 generation_{1};
    int next_id_{1};
    int exec_seq_{1};
    int dispatched_{0};
    void dispatch_now(const market::OrderOp& op, std::function<void(market::DispatchResult)> done);
    QString last_id_;
    double cash_{0};
    std::map<QString, Order> orders_;              // by broker order id
    std::map<QString, Holding> holdings_;          // by symbol
    std::map<QString, market::Execution> execs_;   // by exec id
    QTimer fill_timer_;
};

}  // namespace swa::demo
