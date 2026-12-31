// SPDX-License-Identifier: Apache-2.0
// swa_trading: OrderService (docs/ib-alpaca-trading-plan.md, Phase 8 item 4). The only order validator, the order
// state machine on the neutral OrderState, the bound and expiring confirmation, and the journal-before-dispatch
// path. It routes each order to the router of the broker that owns its account and never branches on a broker id:
// everything broker-specific arrives as neutral fields (PaperFlag, BrokerCapabilities, OrderState,
// Execution::corrects, IOrderRouter::trading_blocked).
#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVector>

#include <array>
#include <atomic>
#include <functional>
#include <deque>
#include <map>
#include <set>
#include <memory>
#include <optional>
#include <vector>

#include "hub/hub.hpp"
#include "market/broker.hpp"
#include "store/setting_keys.hpp"
#include "trading/journal.hpp"
#include "trading/order_state.hpp"

namespace swa::store {
class UserStore;
}

namespace swa::orders {

// One result of validate(). Refusals block Submit; warnings block it until acknowledged (by code); notices and
// passes are shown only.
struct Issue {
    enum Level : std::uint8_t { Refusal, Warning, Notice, Pass };
    Level level{Refusal};
    QString code;     // stable id ("limit.quantity", "duplicate", ...); a warning is acknowledged by its code
    QString text;
    QString setting;  // where to change what caused it ("trading" = Settings → Trading), or ""
    bool highlight{false};  // a notice worth drawing attention to (a wide option spread)
};
bool blocks(const QVector<Issue>& issues, const QSet<QString>& acks);

// The underlying's price to record with a live option fill received at `received` (decision 0016, C1). Nothing from a
// stale snapshot, a delayed feed or a delayed quote (IB delays every tick of a delayed line, the last price too). Else the
// mid of a two-sided quote (positive, not crossed, quoted within 5 s of `received`), else a positive last price traded
// within 5 s of it, else nothing.
std::optional<UnderlyingMark> underlying_mark(const hub::QuoteSnapshot& s, bool feed_delayed, Millis received);

// A place, amend or cancel being prepared. For an amend, `request` is the complete order as it is to be
// (total quantity, new price); for a cancel, only `target_ref` matters.
struct Draft {
    market::OrderOp::Kind kind{market::OrderOp::Place};
    market::OrderRequest request;
    QString target_ref;  // amend / cancel: the order they change
};

// A confirmation is bound to the exact payload, the connection generation, the account and its PaperFlag, and
// expires. submit() re-validates everything against the current state immediately before dispatch.
struct Confirmation {
    Draft draft;
    QByteArray hash;
    quint64 generation{0};
    QString account;
    market::PaperFlag paper{market::PaperFlag::Unknown};
    QSet<QString> acks;
    Millis expires_at{0};
};

// An option bracket's exits (decision 0018, B10): option orders that wait at the broker for the underlying's price, so the
// broker holds them (IB's price conditions) and they work with the app closed. The entry buys the option to open: a call
// for a bracket that gains when the underlying rises, a put for one that gains when it falls. The take profit waits for
// the underlying to reach `target_level`, the stop loss for `stop_level`; each then sells the option at the market or at
// its own limit.
struct OptionExits {
    Instrument underlying;          // the option's underlying stock (the chart's)
    QString underlying_ref;         // its broker identity (IB's conId), what the condition names
    market::TriggerMethod method{market::TriggerMethod::Last};
    bool regular_hours_only{true};
    double target_level{kNaN}, stop_level{kNaN};          // the underlying's prices, on the trigger grid
    market::OrderType exit_type{market::OrderType::Market};  // Market or Limit
    double target_limit{kNaN}, stop_limit{kNaN};         // Limit only: each exit's limit on the option
    // The direction the bracket gains in: up for a call bought, down for a put bought.
    static bool gains_up(const market::OrderRequest& entry);
};

// A bracket being prepared (decision 0018, B2): the entry as a complete request (account, contract, side, quantity, type
// and prices), the take profit's limit, and the stop loss as a stop or a stop-limit. The exits are built from the entry:
// the other side, the same quantity, contract and account, Day. An option bracket (B10) has `option` instead of the stock
// exits' prices: the exits then carry the underlying's price as their trigger. An option bracket on the option's own price
// (decision 0020) has the stock exits' prices, on the option's ladder, and no `option`.
struct BracketDraft {
    market::OrderRequest entry;
    double target_price{kNaN};
    market::OrderType stop_type{market::OrderType::Stop};  // Stop or StopLimit
    double stop_price{kNaN};
    double stop_limit_price{kNaN};  // StopLimit only
    std::optional<OptionExits> option;  // set exactly for an option bracket whose exits wait for the underlying
    // What the exits' prices are in (decision 0020): Own for a stock or an ETF; for an option, Underlying (with `option`)
    // or Premium (without). Said by the caller, never inferred: a draft whose basis and exits disagree is refused, so an
    // option bracket that lost its conditions can never pass as one on the option's own price.
    market::ExitBasis exit_basis{market::ExitBasis::Own};
    // The three requests (entry, take profit, stop loss) with their roles; no ids or refs yet. The entry never carries a
    // trigger; an option bracket's exits carry their own, and a stock bracket's none.
    std::array<market::OrderRequest, 3> legs() const;
};

// One confirmation for the three legs: bound to the three payloads by one hash, and to the account, its paper flag and
// the connection generation, like a single order's. The entry's effect is pinned as a single order's is; the exits' is
// Close, by rule.
struct BracketConfirmation {
    BracketDraft draft;
    std::array<market::OrderRequest, 3> legs;  // as confirmed, effects pinned
    QByteArray hash;
    quint64 generation{0};
    QString account;
    market::PaperFlag paper{market::PaperFlag::Unknown};
    QSet<QString> acks;
    Millis expires_at{0};
};

struct BracketSubmitResult {
    bool sent{false};            // the three handed to the router after one journal commit, none refused while handed over
    QString bracket_id;
    std::array<QString, 3> order_refs;  // entry, take profit, stop loss
    QString message;
    QVector<Issue> issues;
};

// Exits for a position already held (decision 0024): a take profit and a stop loss with no entry, linked at the broker so
// that one filled cancels the other. Prices as in a BracketDraft: a stock's own, an option's own (exit_basis Premium), or
// the underlying's (`option`, Underlying).
struct ExitsDraft {
    QString broker, account;
    Instrument instrument;
    market::BrokerContract contract;
    market::Side side{market::Side::Sell};  // what the exits do: Sell for a position held long, Buy for a stock held short
    double quantity{0};
    double target_price{kNaN};
    market::OrderType stop_type{market::OrderType::Stop};  // Stop or StopLimit
    double stop_price{kNaN};
    double stop_limit_price{kNaN};  // StopLimit only
    std::optional<OptionExits> option;
    market::ExitBasis exit_basis{market::ExitBasis::Own};  // said by the caller, never inferred (as BracketDraft's)
    // The two requests (take profit, stop loss) with their roles, marked exits_only; no ids, refs or effects yet.
    std::array<market::OrderRequest, 2> legs() const;
    // One of the two alone: an ordinary closing order, to be confirmed and submitted as one (OrderRequest::closes_only).
    Draft single(market::BracketRole role) const;
};

// One confirmation for the two, bound as a bracket's is. Both orders' effect is pinned Close.
struct ExitsConfirmation {
    ExitsDraft draft;
    std::array<market::OrderRequest, 2> legs;
    QByteArray hash;
    quint64 generation{0};
    QString account;
    market::PaperFlag paper{market::PaperFlag::Unknown};
    QSet<QString> acks;
    Millis expires_at{0};
};

struct ExitsSubmitResult {
    bool sent{false};  // both handed to the router after one journal commit, none refused while handed over
    // The stop loss went out and the take profit didn't: the position is protected, with no target. `message` says so.
    bool stop_alone{false};
    QString bracket_id;                 // the pair's group: empty when nothing was recorded
    std::array<QString, 2> order_refs;  // take profit, stop loss
    QString message;
    QVector<Issue> issues;
};

struct SubmitResult {
    // Handed to the router after the journal commit, and not refused while it was handed over. The transmit itself is
    // reported later; a refusal that comes later is dispatch_failed. A refusal the router gives at once leaves this false,
    // with its reason in `message` and `order_ref` naming the order it was about.
    bool sent{false};
    QString order_ref;
    QString message;          // why nothing was transmitted
    QVector<Issue> issues;
};

// An order the app tracks: its own (from the journal) and the broker's others (read-only).
struct TrackedOrder {
    QString order_ref;        // the app's id; "ext:<broker>:<id>" for orders from outside the app
    QString broker, account;
    market::PaperFlag paper{market::PaperFlag::Unknown};
    market::OrderRequest request;  // the order as last sent (or as the broker describes an outside order)
    market::OrderState state{market::OrderState::Draft};  // assigned only by order_state.cpp
    QString broker_status, message, warning;
    QString broker_order_id, perm_ref;
    // The API client that placed it, where the broker scopes order ids by client (IB's client id; empty otherwise): from
    // the op that placed it, then from the broker's reports. A broker order id names this order only together with it.
    QString client_id;
    // The last op the app recorded for it (a place, amend or cancel; for an order being replaced, the replace): every event
    // written for it carries it (order_event.op_id), until the next. Empty for an order from outside the app.
    QString last_op;
    // That op was a cancel, and the order hasn't been seen working since: the app asked for the end of it, so a flag doesn't
    // report it (0024). A cancel that was refused, or that came to nothing, stops counting.
    bool last_op_cancel{false};
    bool app_owned{true};
    bool final_from_error{false};  // state is a Rejected that only an error report (or a lookup that found nothing) said; the broker's evidence overrides it
    double status_filled{0};  // what the broker's status says (counts only while no execution has arrived)
    double status_restored{0};  // the part of it read from the journal (O4): the connection's position list has it already
    std::map<QString, market::Execution> executions;  // by exec id; corrections replace what they correct
    std::set<QString> corrected;  // the exec ids a correction replaced: the broker may report one again, and it counts no more
    double filled() const;
    double avg_fill() const;
    // Filled by a status of this run whose execution hasn't arrived: perhaps not in the broker's positions either.
    double status_ahead() const;
    // What the broker's status reported beyond the executions held, when there are some: `filled` is then short of it. Unlike
    // status_ahead, also for what the journal restored: the execution may never come.
    double fills_missing() const;
    std::optional<double> commission() const;
    double remaining() const { return std::max(0.0, request.quantity - filled()); }
    // An amend sent and not yet confirmed by the broker's own details. It stays (and counts in the netting, as the larger
    // quantity) after the wait for its acknowledgement ended in Unknown, until the details match it, the order ends, or an
    // error refuses it: the broker not having changed the order yet is not proof it won't (a TWS precaution dialog).
    std::optional<market::OrderRequest> pending_amend;
    double net_floor{0};          // after a restart: the largest quantity any recorded op asked for, or the broker last reported
    // The most the order can be for at the broker: its quantity, or a larger one while an amend isn't confirmed. What it can
    // still fill, and whether its fills cover it, are measured against this.
    double largest_quantity() const;
    bool amend_waiting{false};    // the wait for the amend's (or replace's) acknowledgement is running
    bool pending_cancel{false};   // a cancel was sent and the order isn't reported cancelled yet
    market::OrderState before_change{market::OrderState::Working};  // the state before the first pending change
    QString replaced_by, replaces;
    // Unknown: what is known about it.
    bool maybe_sent{false};    // recorded, but the app stopped before the transmit was confirmed
    bool resolved{false};      // Unknown, marked resolved by the user (kept, but no longer blocks or alerts)
    bool dispatched{false};
    // An app order whose type the broker now reports differently (changed in TWS, say). It shows the broker's order, and
    // the app refuses to amend it: an amend from the app would send the old type back. Cancel still works.
    bool changed_outside{false};
    // B9: what changed outside is the order's conditions (the broker holds another trigger than the app sent, or conditions
    // the app can't read). changed_outside is set with it.
    bool conditions_outside{false};
    QStringList checked;       // sources the last reconciliation checked
    quint64 reconcile_mark{0}; // the service's reconcile count when this order was added, then when it was sent (B3); 0 for one read from the journal
    Millis created{0}, updated{0};
    bool working() const;
    // A cancel can be sent for it: the app's own order, in a state a cancel applies to, that the broker can name. A cancel
    // goes by the broker's id, so an order the broker hasn't identified yet (not written, or its place not answered) can't
    // be cancelled. The one rule for the Cancel button, Cancel all working and the cancel check.
    bool cancellable() const;
};

class OrderService : public QObject {
    Q_OBJECT
public:
    static constexpr Millis kConfirmationMs = 30000;  // how long a confirmation can be submitted
    struct Limits {
        int max_contracts{store::keys::trading_max_contracts.def};
        int max_shares{store::keys::trading_max_shares.def};
        double max_notional{store::keys::trading_max_notional.def};
        // How old the quote a LIVE market order is priced from may be (seconds, 1-15): its own limit, apart from the
        // display freshness (set_freshness_ms) that paper estimates and notices use.
        int market_quote_max_age_s{store::keys::trading_market_quote_max_age_s.def};
        // Off: a stock sale that would open a short position, or that the app can't tell from one, is refused (short.stock).
        // Options have their own cover warnings.
        bool allow_short_stock{store::keys::trading_allow_short_stock.def};
    };
    // Inputs from outside the order path; tests replace them.
    struct Env {
        std::function<Millis()> now;
        std::function<std::optional<market::MarketQuote>(const Instrument&)> quote;  // default: the hub's last values
        std::function<std::optional<bool>(const Instrument&, Millis)> regular_session;  // nullopt = unknown (refused)
        // The instrument a journal order names, as the current instrument master knows it (matched by code and kind).
        // An id is local to one store file, so a restored order takes this one. nullopt: this store doesn't know the
        // symbol, so the order keeps no instrument id: it can't be priced or amended. Unset: the stored one is kept.
        std::function<std::optional<Instrument>(const Instrument&)> current_instrument;
        // An option's underlying as the instrument master knows it, read only (it never creates an instrument): the
        // stored contract's, else its OCC root's stock; 0 when it knows neither. Asked only for a live option fill whose
        // order doesn't name its underlying (an outside order, or a contract this store doesn't know), to record the
        // underlying's price with the fill (0016, C1). Unset: only the order's own instrument names it.
        std::function<InstrumentId(const QString& option_symbol)> underlying_of;
    };
    // Crash points for the crash gate (tests): returning true stops the path there, as a killed process would.
    enum class CrashPoint { AfterIntent, AfterTransmit };

    // `user` keeps the per-account switches, the limits and the accounts seen; nullptr keeps them in memory.
    OrderService(hub::DataHub& hub, OrderJournal& journal, store::UserStore* user = nullptr, QObject* parent = nullptr);
    ~OrderService() override;

    // A broker's router: orders for its accounts go to it. Subscribes to its status, positions, orders and executions.
    void add_router(market::IOrderRouter* router);
    market::IOrderRouter* router(const QString& broker) const;
    bool has_router() const { return !brokers_.empty(); }

    void set_env(Env env);
    void set_limits(const Limits& l);
    Limits limits() const { return limits_; }
    void set_freshness_ms(int ms) { freshness_ms_ = ms > 0 ? ms : 15000; }
    int freshness_ms() const { return freshness_ms_; }  // the display freshness (the ticket marks an older quote)
    void set_live_signed_off(bool on) {  // from the data directory's config file only
        live_signed_off_ = on;
        bump_epoch();
    }
    bool live_signed_off() const { return live_signed_off_; }
    void set_crash_hook(std::function<bool(CrashPoint)> hook) { crash_ = std::move(hook); }
    void set_ack_timeout_ms(int ms) { ack_timeout_ms_ = ms; }  // 10 s; tests shorten it

    // ---- accounts (Settings → Trading and the ticket's selector)
    struct AccountChoice {
        QString broker, account;
        market::PaperFlag paper{market::PaperFlag::Unknown};
        bool on_login{false};  // on the current login of its broker
        bool enabled{false};   // trading switched on for it
        QString key() const { return broker + "/" + account; }
    };
    QVector<AccountChoice> accounts() const;  // current logins first, then accounts seen before
    void set_account_enabled(const QString& broker, const QString& account, bool on);
    bool account_enabled(const QString& broker, const QString& account) const;
    market::PaperFlag paper_of(const QString& broker, const QString& account) const;

    // ---- checks and sending
    QVector<Issue> validate(const Draft& d, const QSet<QString>& acks = {}) const;
    // The confirmation for a draft, or the issues that stop it.
    std::optional<Confirmation> confirm(const Draft& d, const QSet<QString>& acks, QVector<Issue>* issues = nullptr);
    SubmitResult submit(const Confirmation& c);
    // Cancel needs no confirmation dialog; it still goes through the journal and the checks. Cancelling only reduces
    // risk, so it ignores the account's trading switch and the live sign-off (not the router's block or the connection).
    SubmitResult cancel(const QString& order_ref);
    // App-owned, cancellable orders in one account, one by one (never a broker-wide cancel). Returns the refs sent.
    QStringList cancel_all_working(const QString& broker, const QString& account);
    void preview(const market::OrderRequest& r, std::function<void(market::OrderPreview)> done);
    // Builds an amend draft from an order (new total quantity and price).
    // A stop price given changes a stop order's stop (B1); NaN keeps it. The limit price applies to Limit and StopLimit.
    // A trigger level given moves the level of the price the order waits for (B10: a dragged option exit); NaN keeps it.
    std::optional<Draft> amend_draft(const QString& order_ref, double total_quantity, double limit_price, double stop_price = kNaN,
                                     double trigger_level = kNaN) const;

    // ---- brackets (decision 0018, B2)
    // Each leg's checks (an exit's are the ones that apply to an order held until the entry fills) and the bracket's own:
    // the prices in order (a buy's stop < entry < target), the broker's capabilities, a stop-limit exit's warning. An
    // exit's issues carry its role in their code ("take_profit.price.tick") and text.
    QVector<Issue> validate_bracket(const BracketDraft& d, const QSet<QString>& acks = {}) const;
    std::optional<BracketConfirmation> confirm_bracket(const BracketDraft& d, const QSet<QString>& acks, QVector<Issue>* issues = nullptr);
    // Re-checks everything, records the three ops in one journal transaction (none sent if it fails), then hands them to
    // the router in one dispatch_bracket.
    BracketSubmitResult submit_bracket(const BracketConfirmation& c);
    // ---- exits for a position already held (decision 0024)
    // The pair closes a position and can never open one: it needs this connection's positions, the position on the side it
    // closes, and a quantity that is free (net of every other closing order). The stop loss and the take profit must each be
    // on its own side of the market now, on a live account by a strict, fresh quote. An exit's own refusals carry its role in
    // their code, as a bracket's do.
    QVector<Issue> validate_exits(const ExitsDraft& d, const QSet<QString>& acks = {}) const;
    std::optional<ExitsConfirmation> confirm_exits(const ExitsDraft& d, const QSet<QString>& acks, QVector<Issue>* issues = nullptr);
    // As submit_bracket: everything checked again, both ops in one journal transaction, one dispatch_exits.
    ExitsSubmitResult submit_exits(const ExitsConfirmation& c);
    // Whether a bracket id names such a pair: no entry, and both orders marked exits_only. A bracket that lost its entry isn't
    // one.
    bool is_exit_pair(const QString& bracket_id) const;
    // The refs of a bracket's legs, as the orders hold them (derived: rebuilt from the orders at load, never stored).
    QStringList bracket_orders(const QString& bracket_id) const;
    // An exit waiting for its entry: the entry isn't final and hasn't filled anything. A label, not a state (the order is
    // Working).
    bool held(const TrackedOrder& o) const;
    // "Position 40, exits for 100" when the positions are complete and the bracket's working exits (counted once) are more
    // than the position plus what its working entry may still add; before it, "Stop loss cancelled: the entry would fill
    // with no stop" (or the shares held, or both exits) when an exit ended unfilled (cancelled outside the app, or refused)
    // while the entry may still fill, an Unknown entry included (B8); empty otherwise. The app never resizes or cancels
    // anything for a flag. For exits with no entry (0024): "Stop loss refused: 100 have no stop" while the other exit is open
    // ("cancelled" only when the app didn't ask for it), and the size flag.
    QString bracket_flag(const QString& bracket_id) const;
    // What available_to_close would be for the bracket's symbol once this bracket's own exits ended: every other closing
    // order (another bracket's exits, a working sale) still netted. Flatten checks it before it cancels anything (B8).
    double available_without_exits(const QString& bracket_id) const;
    // A bracket's order in a role; null when it has none (read-only, for the chart's order lines too).
    const TrackedOrder* bracket_leg(const QString& bracket_id, market::BracketRole role) const;
    // Why a bracket's orders, as the app holds them now (after a restart too), aren't one the app places (decision 0020,
    // "Allowed shapes"): a leg missing, legs that disagree on their basis, an exit without the trigger its basis needs, a
    // basis this build doesn't know. Empty when they are. An option bracket with a problem is never amended; it can always
    // be cancelled.
    QString bracket_problem(const QString& bracket_id) const;

    // ---- orders
    const std::deque<TrackedOrder>& orders() const { return orders_; }
    // Every execution of a broker's orders, as the orders hold them (corrections applied, commissions merged).
    QVector<market::Execution> executions_of(const QString& broker_id) const;
    const TrackedOrder* order(const QString& order_ref) const;
    int unknown_count() const;
    void reconcile(const QString& broker = {});  // all brokers when empty
    void mark_resolved(const QString& order_ref);
    Millis last_reconcile(const QString& broker) const;

    // ---- positions (for the ticket's opens/closes/adds and the covered-close rule)
    std::optional<double> position(const QString& broker, const QString& account, const QString& symbol) const;  // only if complete
    bool positions_complete(const QString& broker) const;
    // The time the broker's positions are as of (PositionList::time, on the router's clock), while they are complete; 0
    // otherwise. An execution received at or before it is in the quantities: a caller sizing a close from position() after
    // a fill waits until this reaches the fill's Execution::received (B7's Flatten).
    Millis positions_as_of(const QString& broker) const;
    // How much of a position can still be closed: |position| minus every working, pending and Unknown closing order,
    // and minus the closing fills newer than the position list (the broker's positions lag its executions).
    double available_to_close(const QString& broker, const QString& account, const QString& symbol,
                              const QString& exclude_ref = {}) const;
    // How much of a symbol's position the working bracket exits on `side` hold back, each bracket counted once at the larger
    // remaining of its two exits (QB3: Quick Trade's held line). Never position − available_to_close, which also holds other
    // closing orders and fills the positions haven't caught up with.
    // The service's clock (its Env's now): when a confirmation it gave expires is on this clock.
    Millis clock_now() const { return now(); }
    double bracket_exits_holding(const QString& broker, const QString& account, const QString& symbol,
                                 market::Side side = market::Side::Sell) const {
        return bracket_exit_hold(broker, account, symbol, side);
    }
    // Whether an order opens or closes a position (Alpaca plan A4, item 2), as confirm() pins it into the request: a close
    // is an order against a complete position on the other side that fits in what is free to close (the covered-close rule);
    // anything else opens. An amend keeps its order's.
    market::PositionEffect position_effect(const Draft& d) const;
    // Why a new order for this account would be refused before any of its own checks (no router, unknown or live and not
    // signed off, trading off, a store newer than the build), or nothing. Flatten asks it before cancelling any exit: a close
    // it couldn't then place would leave the position without exits (B10).
    std::optional<Issue> place_refusal(const QString& broker_id, const QString& account) const {
        return account_refusal(broker_id, account, false);
    }
    std::optional<market::MarketQuote> quote(const Instrument& in) const;
    // The price an order is estimated at (its cost, before a fill): the executable side at any age, else the mid or the
    // last. The ticket shows it; validation uses the same rule.
    std::optional<double> estimate_price(const Instrument& in, market::Side side) const;

    // The finished orders from before this year stay in the journal at a restart; this reads them in (the Orders panel's
    // "Show earlier orders"). Orders already in memory are not changed. False: they can't be read, and none were added.
    bool show_earlier();

Q_SIGNALS:
    void orders_changed();
    void order_changed(const QString& order_ref);
    void accounts_changed();
    void unknown_changed(int count);
    // The executions the orders hold changed (a new or corrected execution, a commission, earlier orders read in): what
    // executions_of returns. Coalesced: one emission per event-loop turn, however many executions arrived in it.
    void executions_changed();
    // A router refused an op before transmitting it. `order_ref` is the op's own order: the new order for a place or a
    // replace, else the order being amended or cancelled (what SubmitResult::order_ref named).
    void dispatch_failed(const QString& order_ref, const QString& message);
    void positions_changed(const QString& broker_id);  // a broker's positions arrived (what a bracket's flag reads)

private:
    struct Broker {
        market::IOrderRouter* router{nullptr};
        QString id;
        hub::BrokerStatus status;
        // A fingerprint of the holdings of the last positions publish. The list itself is the hub's last value
        // (positions_of): the service keeps no copy of it, only what it needs to tell a holding change from a mark change.
        QByteArray holdings_key;
        quint64 reconciled_generation{0};
        Millis last_reconcile{0};
        // The number of the last reconcile that read everything it asks for (B3): a leg added before it was requested, that
        // it didn't find, is absent from the broker.
        quint64 reconciled_ok_seq{0};
        hub::Subscription status_sub, positions_sub, orders_sub, executions_sub;
    };
    Broker* broker(const QString& id) const;
    // The broker's last published positions (empty and incomplete until it publishes).
    market::PositionList positions_of(const QString& broker_id) const;
    Millis now() const;
    TrackedOrder* find(const QString& ref);
    TrackedOrder* match_exit(const QString& broker_id, const market::OrderDetails& d);
    TrackedOrder* match(const QString& broker, const QString& order_ref, const QString& broker_order_id, const QString& perm_ref,
                        const QString& account, const QString& client_id);
    bool load_journal(bool startup);  // false: not read whole
    void journal_not_read();  // a read of the journal broke off: see journal_unread_
    // The order as its journal events fold to it, as a restart reads it in.
    TrackedOrder from_journal(const JournalOrder& j) const;
    // An app order a broker reports that isn't in memory, read back from the journal and added; nullptr if the journal
    // doesn't hold it (DEF-08).
    TrackedOrder* restore(const QString& broker_id, const QString& order_ref);
    // A journal request with its instrument resolved against the current store (see Env::current_instrument).
    market::OrderRequest current_request(market::OrderRequest r) const;
    void on_status(const QString& broker, const hub::BrokerStatus& s);
    void on_update(const QString& broker, const market::OrderUpdate& u);
    void on_execution(const QString& broker, const market::Execution& x);
    // The underlying's price for a new live fill of `o` (0016, C1): nothing for a stock, an underlying it can't name, or a
    // quote the rule refuses. Never throws: the fill is journaled the same either way.
    std::optional<UnderlyingMark> underlying_mark_for(const TrackedOrder& o, const market::Execution& x) const;
    void set_state(TrackedOrder& o, market::OrderState s, const QString& message = {}, bool journal = true);
    // A state the app decided (a timeout, a refusal, a resolution, the fills' total) as a local event, so the journal's
    // replay reaches the state the app holds.
    void journal_local(const TrackedOrder& o, market::OrderState s, const QString& message, const QString& broker_status = {});
    // Tells the views an order changed. The epoch moves only if something validation reads changed (order_keys_): a
    // message, a check's sources or an unchanged echo must not refuse the ops waiting at a router.
    void changed(const TrackedOrder& o);
    void schedule_executions_changed();
    // Every change that an order's validity can depend on (an order, a position, an account's switch, a trading limit,
    // the live sign-off) bumps the epoch. A router checks it at its last look, on its own thread, so it is shared and atomic.
    void bump_epoch() { ++*epoch_; }
    // The router's last look at an order (OrderOp::still_valid): refuses it if anything changed since this call, or a market
    // order's quote is no longer fresh. Nothing for a cancel.
    std::function<QString()> transmit_check(const Draft& d, market::PaperFlag paper) const;
    std::shared_ptr<std::atomic<quint64>> epoch_ = std::make_shared<std::atomic<quint64>>(0);
    void arm_ack_timer(const QString& ref);
    void stop_ack_timer(const QString& ref);
    void ack_timeout(const QString& ref);
    // The broker refused a pending amend or cancel (`which`: the one it names; Unspecified = the only one pending): that
    // change is dropped, and the order shows what is still pending, else what it was (journaled). A restored pending
    // state keeps its acknowledgement timer running.
    enum class Change { Unspecified, Amend, Cancel };
    void undo_pending(TrackedOrder& o, const QString& message, Change which, bool certain);
    market::OrderState settled_state(const TrackedOrder& o) const;  // pending cancel, else pending amend, else before_change
    void clear_pending_amend(TrackedOrder& o);
    void end_pending_amend(TrackedOrder& o, market::OrderState ended);  // the order ended: was it the amended one?
    void restore_pending(TrackedOrder& o, const QString& message);
    void on_warning(TrackedOrder& o, const market::OrderUpdate& u);
    // The account-level checks every order action shares (a cancel skips the trading switch and the live sign-off).
    std::optional<Issue> account_refusal(const QString& broker_id, const QString& account, bool for_cancel) const;
    void remember_account(const QString& broker, const QString& account);
    // `as_leg`: a leg checked by validate_bracket or validate_exits. A Place carrying bracket fields is refused otherwise:
    // only submit_bracket and submit_exits place such orders (B2, 0024).
    QVector<Issue> validate_order(const Draft& d, const QSet<QString>& acks, bool as_leg = false) const;
    // The covered-close rule's inputs for an order: whether it is against a complete position on the other side, how much
    // is held and still free to close, and how much the order would close (an amend: its new total less what has filled).
    struct CloseCheck {
        bool against{false};
        double held{0}, available{0}, need{0};
        bool fits() const;
    };
    CloseCheck close_check(const QString& broker_id, const QString& account, const market::OrderRequest& r, const TrackedOrder* target) const;
    // Decision 9 (A4; every broker): a warning to acknowledge for an option sold to open without cover (a call needs the
    // shares, a put the cash), and for a stock sell that would leave a short call uncovered. Cover is netted against the
    // short calls and puts held and the working orders that use it.
    void cover_issues(QVector<Issue>& out, const QString& broker_id, const QString& account, const market::OrderRequest& r,
                      const TrackedOrder* target) const;
    // Checks that hold for a single order and for a pair of exits alike (0024), each with its own codes: more than is free to
    // close (close.over), an Unknown order on the same side (unknown.duplicate), the option's other side (option.one_side).
    Issue close_over_issue(const QString& broker_id, const QString& account, const market::OrderRequest& r, const CloseCheck& cc) const;
    void unknown_duplicate_issues(QVector<Issue>& out, const QString& account, const market::OrderRequest& r, const QString& except_ref) const;
    void one_side_issues(QVector<Issue>& out, const QString& broker_id, const QString& account, const market::OrderRequest& r) const;
    void duplicate_issues(QVector<Issue>& out, const QString& key) const;
    void remember_sent(const QString& key);
    // Gives the router the app's orders not ended on it (IOrderRouter::watch_orders): when it is added, and before each
    // reconcile the service asks for.
    void watch_open_orders(Broker& b) const;
    SubmitResult send(const Draft& d, const QJsonObject& acks, const QByteArray& hash, quint64 generation,
                      market::PaperFlag paper);
    BracketSubmitResult send_bracket(const std::array<market::OrderRequest, 3>& legs, const QJsonObject& acks, const QByteArray& hash,
                                     quint64 generation, market::PaperFlag paper);
    // Orders sent as one group: a bracket's three, or the two exits of a position held (0024). One id, one journal
    // transaction, one dispatch.
    struct GroupResult {
        QString id;            // empty: nothing was recorded, nothing sent
        QStringList refs;      // in the order given
        QVector<bool> taken;   // which the router took while it was handed them (false: refused, or not answered yet)
        QString refused;       // why, when one was refused or left unanswered while handed over
        QString message;       // why nothing was handed over
    };
    GroupResult send_group(QVector<market::OrderRequest> legs, const QJsonObject& acks, const QByteArray& hash, quint64 generation,
                           market::PaperFlag paper);

    hub::DataHub& hub_;
    OrderJournal& journal_;
    store::UserStore* user_;
    std::vector<std::unique_ptr<Broker>> brokers_;
    // A deque: push_back keeps every TrackedOrder address valid, so a pointer held across a push stays valid.
    std::deque<TrackedOrder> orders_;
    // Indexes over orders_ (orders are never removed, so a pointer into it stays valid). by_ref_ finds an order by its
    // ref; unknown_refs_ holds the refs of the unknown orders that the Orders dock counts.
    QHash<QString, TrackedOrder*> by_ref_;
    QSet<QString> unknown_refs_;
    // Per order: a fingerprint of the fields validation reads, as of the last epoch bump for it (see changed()).
    QHash<QString, QByteArray> order_keys_;
    bool executions_pending_{false};  // an executions_changed is scheduled for the next event-loop turn
    TrackedOrder& add_order(TrackedOrder o);
    void track_unknown(const TrackedOrder& o);
    Env env_;
    Limits limits_;
    int freshness_ms_{15000};
    int ack_timeout_ms_{10000};
    bool live_signed_off_{false};
    // The start's read of the journal broke off, or the one of an order the broker reported (a damaged file), so open orders
    // may be missing here: places and amends are refused (journal.unread) until a later start reads it whole.
    bool journal_unread_{false};
    std::function<bool(CrashPoint)> crash_;
    QHash<QString, bool> enabled_;           // broker/account -> trading on
    QStringList seen_;                       // broker/account seen on any login
    QHash<QString, std::shared_ptr<QTimer>> ack_timers_;
    // Duplicate guard: what was last sent (instrument, side, quantity, price) and when.
    struct Recent {
        QString key;
        Millis at{0};
    };
    std::vector<Recent> recent_;
    // Brackets (B2): bracket id -> its legs' refs, kept by add_order (orders are never removed).
    QHash<QString, QStringList> brackets_;
    // The entry's price range for the bracket's price rule: a limit's or a stop's price, a stop-limit's stop and limit, a
    // market order's executable side now. nullopt: none to check against.
    std::optional<std::pair<double, double>> entry_range(const market::OrderRequest& entry) const;
    // The price rule over a bracket's legs (entry range, target, stop trigger); `entry_filled` drops the entry from it.
    void bracket_price_issues(QVector<Issue>& out, const market::OrderRequest& entry, const market::OrderRequest& tp,
                              const market::OrderRequest& sl, bool entry_filled) const;
    // An entry that trades at once (a market order, a limit through the market) fills now: its stop loss must already be on
    // the right side of the market. Strict on a live account. For a new bracket and for an amend of a held bracket's entry.
    void entry_fill_stop_issues(QVector<Issue>& out, const market::OrderRequest& entry, const market::OrderRequest& sl) const;
    // B10. The watched stock's price now as the trigger reads it (the last trade, or the mid), when the app sees it live from
    // the broker that holds the condition: its quote from that broker, not delayed, two-sided from the stream and fresh.
    // Otherwise nothing, with why in `why`.
    std::optional<double> watched_price(const Instrument& in, const QString& broker_id, market::TriggerMethod method, QString* why) const;
    // An option bracket's own rules (B10): bought to open at a limit or at the market, the exits watching the option's own
    // underlying, the
    // levels on the trigger grid, in order, and not yet reached by the underlying seen live from the broker.
    void option_bracket_issues(QVector<Issue>& out, const OptionExits& o, const std::array<market::OrderRequest, 3>& legs) const;
    // An option bracket on the option's own price (decision 0020): bought to open at a limit or at the market; stop < entry
    // < target in premium; the stop below the bid whatever the entry; on a live account the option's quote from this
    // broker, streaming and strict; the warnings for a stop on an option's quote and for a stop-limit.
    void premium_bracket_issues(QVector<Issue>& out, const std::array<market::OrderRequest, 3>& legs) const;
    // Why the option's quote can't check a live premium bracket's stop (empty on paper, or when it can): it must be this
    // broker's own, streaming now, and two-sided and fresh by the strict rule (decision 0020, part 3).
    QString premium_quote_problem(const market::OrderRequest& entry) const;
    // A premium stop at or above the option's bid now (stop_loss.stop.side), whatever the entry: an entry resting inside
    // the spread fills when the ask comes down to it, and the stop would then trigger at once. Live on the strict bid,
    // paper on the estimate; no bid, no check (premium_quote_problem refuses a live bracket without one).
    void premium_stop_bid_issues(QVector<Issue>& out, const market::OrderRequest& entry, const market::OrderRequest& stop_loss) const;
    // The group guard of a live premium bracket (decision 0020): the option's quote as it is now, copied, must still be
    // fresh (its bid, and its ask for a market entry) when the router writes the entry; otherwise none of the three is
    // written. Runs on the router's thread: it reads only the copy and the clock.
    std::function<QString()> premium_write_check(const market::OrderRequest& entry) const;
    // A trigger against the underlying now: refused (code.data, code.side) without live data from the broker or when its level
    // is already reached. `name` prefixes the text ("Take profit"). True when it passes.
    bool trigger_now_issues(QVector<Issue>& out, const market::PriceTrigger& t, const QString& broker_id, const QString& code,
                            const QString& name) const;
    // An amend that moves a trigger's level (a dragged exit line): on the grid, and on its side of the underlying now.
    void trigger_move_issues(QVector<Issue>& out, const market::OrderRequest& r, const QString& broker_id) const;
    // bracket_flag's "Position 40, exits for 100" part. `any`: an order of the bracket, for its account and symbol.
    QString bracket_size_flag(const QString& bracket_id, const TrackedOrder& any, market::Side exit_side) const;
    QString exit_pair_flag(const QString& bracket_id) const;
    // 0024. Whether the position two exits (or one) close is there now: complete positions, and a position on the side they
    // close. Refuses with close.only.
    bool held_position_issues(QVector<Issue>& out, const QString& broker_id, const QString& account, const market::OrderRequest& r) const;
    // An amend of a bracket's exit once the other exit has filled: what it has left fits in what the bracket bought (or its
    // entry may still buy) less what both exits sold. The broker's report that it lowered this one may still be on its way,
    // and a change sends the quantity again. Refuses with close.over.
    void bracket_exit_left_issues(QVector<Issue>& out, const market::OrderRequest& r, const TrackedOrder& target) const;
    // An amend of one exit of a pair: both confirmed by the broker, the pair still one the app places, the position still
    // there, the prices in order and the changed one on its side of the market. Never its quantity.
    void exit_pair_amend_issues(QVector<Issue>& out, const market::OrderRequest& r, const TrackedOrder& target) const;
    // A take profit the market has already reached (exits.target.side): a close now, not an exit.
    void target_reached_issues(QVector<Issue>& out, const market::OrderRequest& r, const std::optional<double>& market) const;
    // The levels and prices of an option's exits that wait for its underlying: its own underlying, on the grid, in order.
    // True when the levels can be compared with the market.
    bool option_level_issues(QVector<Issue>& out, const OptionExits& o, const Instrument& option, bool up) const;
    void option_exit_notes(QVector<Issue>& out, const OptionExits& o) const;
    // What cancelling one exit of a pair leaves (bracket.exit_alone), or nothing.
    QString exit_pair_cancel_text(const TrackedOrder& target) const;
    // How much a symbol's working bracket exits hold back, counted once per bracket at the larger remaining of its exits.
    // `exclude_ref`: an order left out (an amend's own); `exclude_bracket`: a bracket whose exits are left out (Flatten's check).
    double bracket_exit_hold(const QString& broker_id, const QString& account, const QString& symbol, market::Side side,
                             const QString& exclude_ref = {}, const QString& exclude_bracket = {}) const;
    double closable(const QString& broker_id, const QString& account, const QString& symbol, const QString& exclude_ref,
                    const QString& exclude_bracket) const;
    // Exits whose entry ended with nothing filled are cancelled by the app (queued: checked once the event loop turns).
    void schedule_orphan_check(const QString& bracket_id);
    void reconciled(const QString& broker_id, quint64 asked, const market::ReconcileResult& r);  // a reconcile's answer, applied
    void cancel_orphans(const QString& bracket_id);
    // What a bracket's legs in one role have filled, across a replace chain.
    double role_filled(const QString& bracket_id, market::BracketRole role) const;
    // An open order on the other side of `r`'s contract, or nullptr (BrokerCapabilities::option_one_side).
    const TrackedOrder* open_other_side(const QString& broker_id, const QString& account, const market::OrderRequest& r) const;
    QSet<QString> orphan_checks_;
    bool in_orphan_check_{false};  // the check's own changes don't queue it again (a refused cancel would retry each turn)
    quint64 reconcile_seq_{0};     // reconciles requested so far, all brokers (B3)
};

}  // namespace swa::orders
