// SPDX-License-Identifier: Apache-2.0
// swa_ib: IbOrderRouter (docs/ib-alpaca-trading-plan.md, Phase 8 item 3). Places, amends and cancels single-leg
// limit and market orders through TWS or IB Gateway, previews with whatIf, and reconciles from open orders,
// completed orders and executions. Everything IB-specific stays here: order ids (shared with request ids, the floor
// raised above every id seen), status names and error codes mapped to the neutral OrderState, the SMART market rule
// as the tick ladder, Read-Only API and TWS's own link to IB as reasons trading is blocked.
//
// Executions are not published here: IbAccount publishes them (ExecutionsTopic{"ib"}), including the answers to
// the reconciliation's reqExecutions.
#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QTimer>

#include <array>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <optional>

#include "hub/hub.hpp"
#include "ibproto/ib_messages.hpp"
#include "market/broker.hpp"

namespace swa::ib {

class IbClient;
class IbContracts;
struct ResolvedContract;

class IbOrderRouter final : public QObject, public market::IOrderRouter {
    Q_OBJECT
public:
    // Registers its handlers on `client`: construct it before client.start().
    IbOrderRouter(IbClient& client, IbContracts& contracts, hub::DataHub& hub, QObject* parent = nullptr);
    ~IbOrderRouter() override;

    QString broker_id() const override;
    market::BrokerCapabilities capabilities() const override;
    void resolve(const Instrument& in, std::function<void(market::BrokerContract)> done) override;
    void preview(const market::OrderRequest& req, std::function<void(market::OrderPreview)> done) override;
    quint64 connection_generation() const override;
    QString trading_blocked() const override;
    QString client_id() const override { return QString::number(client_id_); }
    void dispatch(const market::OrderOp& op, std::function<void(market::DispatchResult)> done) override;
    void reconcile(std::function<void(market::ReconcileResult)> done) override;
    // A bracket (B3): the entry (transmit false), the take profit and the stop loss (parentId, the OCA group; only the
    // stop's write transmits), written as one block of the outgoing limit in one feed-thread step.
    void dispatch_bracket(const market::OrderOp& entry, const market::OrderOp& take_profit, const market::OrderOp& stop_loss,
                          std::function<void(QVector<market::DispatchResult>)> done) override;

    // IB's status names to the neutral state.
    // A completed order's state: IB gives it as text ("Filled Size: 10", "Rejected by System:\n<reason>", "Cancelled by
    // Trader"). `reason` (optional) gets the text after "Rejected ...:".
    static market::OrderState map_completed(const QString& status, double filled, QString* reason = nullptr);
    static market::OrderState map_status(const QString& status, double filled);
    // An option contract IB describes is standard when it delivers 100 shares of the underlying the OCC root names.
    static bool standard_option(const ibproto::Contract& c, const QString& occ_symbol);
    static market::TickLadder ladder_from(const ibproto::MarketRule& rule);
    void set_timeouts_ms(int preview, int reconcile) { preview_timeout_ms_ = preview, reconcile_timeout_ms_ = reconcile; }  // tests
    // An op that waited longer than this for its contract (IbContracts has no timeout of its own) is refused, not sent
    // late: it was confirmed under conditions that may no longer hold. The confirmation's own lifetime, 30 s.
    void set_dispatch_max_age_ms(int ms) { dispatch_max_age_ms_ = ms; }
    // A whatIf answer can come in two frames: the margins follow the first, by up to a few hundred ms. The first alone is
    // answered after this long, without margins (tests set it short).
    void set_margin_wait_ms(int ms) { preview_margin_wait_ms_ = ms; }
    // Decision 0020: option brackets on the option's own price (OptionBracketMode::Premium: a limit and a stop or stop-limit
    // child attached to the parent). Off by default (the tests check both); the app turns it on (ib_entry.cpp), at the
    // owner's request, for the paper session that runs QB1's spike. Off, the router refuses such a bracket as well as not
    // offering it.
    void set_premium_option_brackets(bool on) { premium_brackets_ = on; }
    // While QB1's answers aren't recorded: only on paper accounts (BrokerCapabilities::premium_option_brackets_paper_only).
    void set_premium_option_brackets_paper_only(bool on) { premium_paper_only_ = on; }

private:
    struct Rec {  // one reconciliation
        int exec_req{-1};
        bool open{false}, completed{false}, execs{false};
        std::vector<std::function<void(market::ReconcileResult)>> waiting;
        std::shared_ptr<QTimer> timer;
    };
    // Feed thread handlers; they hand work to the GUI thread.
    void on_order_status(const ibproto::OrderStatus& s);
    void on_open_order(const ibproto::OpenOrder& o, bool completed);
    void on_error(const ibproto::ErrorMsg& e);
    void on_market_rule(const ibproto::MarketRule& r);
    // GUI thread.
    void publish(market::OrderUpdate u);
    void finish_reconcile(bool ok, const QString& message);
    void finish_partial_preview(int order_id);  // the margin frame never came: answer with the first frame
    void with_contract(const market::OrderRequest& r, std::function<void(std::optional<ibproto::Contract>)> fn);
    void ladder_for(int rule, double min_tick, std::function<void(market::TickLadder)> fn);
    QString ref_of(int order_id) const;
    QString id_text(int order_id, int client_id) const;
    bool own(int client_id) const;
    // Nothing when the request's trigger can't be written (B9): the caller refuses the order rather than send it without.
    std::optional<ibproto::OrderParams> params_for(const market::OrderRequest& r) const;
    // B10: an option order's condition watches the stock the option is on, as IB names it (the contract's underConId).
    // Empty when it does, or when the order has no condition or isn't an option's; why not otherwise. GUI thread, after the
    // option's contract was resolved.
    QString wrong_underlying(const market::OrderRequest& r) const;
    void cancel_inert(const QStringList& accounts);  // feed thread, on a new connection: only orders of these accounts

    struct Leg {  // a bracket child of ours: what TWS knows it by, re-sent with every modify
        int parent_id{0};
        QString oca_group;
    };
    struct Conditions {  // an order of ours: its conditions as TWS last reported them (B9)
        std::optional<market::PriceTrigger> trigger;
        bool unread{false};
    };
    struct Inert {  // an order of ours TWS may hold untransmitted
        QString ref, account;
    };
    struct Group {  // a bracket written whole on this connection, its stop (the transmitting write) not yet reported by TWS
        std::array<int, 3> ids{};
        std::array<QString, 3> refs;
        QString account;
    };

    IbClient& client_;
    IbContracts& contracts_;
    hub::DataHub& hub_;
    int client_id_;
    int preview_timeout_ms_{10000}, reconcile_timeout_ms_{15000}, preview_margin_wait_ms_{1500};
    int dispatch_max_age_ms_{30000};
    bool premium_brackets_{false};
    bool premium_paper_only_{false};
    std::atomic<bool> read_only_{false}, link_down_{false};

    mutable std::mutex m_;
    QHash<int, QString> refs_;                                        // order id -> the app's order_ref (cleared when the connection is lost)
    QSet<int> acked_;                                                 // order ids IB has reported on: an error about one is not a rejection
    std::map<int, std::function<void(market::OrderPreview)>> previews_;  // whatIf order id -> callback
    std::map<int, market::OrderPreview> preview_partial_;             // whatIf order id -> its first frame, when that had no margins
    // Kept across connections (order ids are this client's, and TWS keeps the orders):
    QHash<int, Leg> legs_;                // bracket child order id -> its parent and OCA group (written, or as TWS reports it)
    // Order id of ours -> its conditions as TWS last reported them (B9). A modify re-sends the whole order: one whose
    // conditions differ in shape from these (changed in TWS since the app last looked) is refused at the write.
    QHash<int, Conditions> conditions_;
    // Order id -> ref and account: TWS may hold it untransmitted (the bracket's stop never reached TWS, or never was
    // confirmed before the connection was lost). Cancelled on the next connection to the same accounts; never amended.
    QHash<int, Inert> inert_;
    QHash<int, Group> unconfirmed_;       // the stop's id -> its bracket; this connection only (moved to inert_ when it is lost)
    QSet<int> cleaning_;                  // ids the router cancelled itself: an error about one is only a notice; never amended

    // GUI thread.
    QHash<QString, ibproto::Contract> contracts_by_ref_;              // conId -> the contract orders are sent for
    QHash<QString, qint64> under_by_ref_;                             // an option's conId -> its underlying's (B10)
    QHash<int, market::TickLadder> rules_;                            // market rule id -> ladder
    QHash<int, std::vector<std::function<void(market::TickLadder)>>> rule_waiting_;
    std::unique_ptr<Rec> rec_;
    // Reconciles asked for while one runs: they get a new one after it, never the answer to a request sent before they
    // asked (the order service counts on a reconcile seeing everything sent before it was requested, B3).
    std::vector<std::function<void(market::ReconcileResult)>> rec_next_;
};

}  // namespace swa::ib
