// SPDX-License-Identifier: Apache-2.0
// swa_market: neutral broker types and interfaces (docs/ib-alpaca-trading-plan.md, "New interfaces"
// and "Adding a broker later"). Every broker module converts its own data into these; nothing outside
// a broker module branches on the broker id except for labels. Headers only in Phase 1a (TickLadder
// and the name helpers are implemented in broker.cpp).
#pragma once

#include <QByteArray>
#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include <cstdint>
#include <functional>
#include <optional>

#include "base/types.hpp"
#include "hub/hub.hpp"

namespace swa::market {

enum class Side : std::uint8_t { Buy, Sell };
// Stop and StopLimit (docs/bracket-orders-plan.md, B1): a stop becomes a market order when the market touches its stop
// price; a stop-limit becomes a limit order at its limit price. Both carry OrderRequest::stop_price.
enum class OrderType : std::uint8_t { Limit, Market, Stop, StopLimit };
// The order type has a limit price (Limit, StopLimit) / a stop price (Stop, StopLimit).
inline bool has_limit(OrderType t) { return t == OrderType::Limit || t == OrderType::StopLimit; }
inline bool has_stop(OrderType t) { return t == OrderType::Stop || t == OrderType::StopLimit; }
// The journal's and the UI's short name: LMT, MKT, STP, STP LMT (IB's names; the journal stores them).
QString order_type_code(OrderType t);
std::optional<OrderType> order_type_from_code(const QString& code);

// A bracket's legs (decision 0018, B2): an entry and two exits, a take profit and a stop loss, that share a bracket id.
// The exits wait for the entry to fill, and one exit's fill cancels the other (OCO). None: a single order.
enum class BracketRole : std::uint8_t { None, Entry, TakeProfit, StopLoss };
inline bool is_exit(BracketRole r) { return r == BracketRole::TakeProfit || r == BracketRole::StopLoss; }
QString bracket_role_key(BracketRole r);                          // "entry", "take_profit", "stop_loss"; "" for None
BracketRole bracket_role_from_key(const QString& key);            // None for anything else
// What a bracket's exit prices are in (decision 0020). Own: a stock's or an ETF's exits, their own limit and stop (B2).
// Underlying: an option bracket's exits each wait for the underlying's price (B10). Premium: an option bracket's exits on
// the option's own price, a limit take profit and a stop or stop-limit stop loss. Unknown: a journal row names one this
// build doesn't know. Carried on all three legs of an option bracket (OrderRequest::exit_basis), bound by the hash.
enum class ExitBasis : std::uint8_t { Own, Underlying, Premium, Unknown };
QString exit_basis_key(ExitBasis b);              // "" for Own, "underlying", "premium", "unknown"
ExitBasis exit_basis_from_key(const QString& key);  // "" -> Own; anything this build doesn't know -> Unknown
// How a router can hold an option bracket's exits (decision 0020): waiting for the underlying's price (IB's conditions,
// B10); on the option's own price, both held by the broker (IB's attached children, once the QB1 spike confirms them);
// or the stop at the broker and the target watched by the app (Alpaca, AB).
enum class OptionBracketMode : std::uint8_t { Underlying, Premium, PremiumAppTarget };
enum class Tif : std::uint8_t { Day };

// The price an order waits for at the broker before the broker sends it (decision 0018, B9): IB's price condition on
// another contract. An option bracket's exits wait for the underlying's price (B10). The broker holds the condition, so
// it works with the app closed.
enum class TriggerMethod : std::uint8_t {
    Last,      // the last trade
    Midpoint,  // the midpoint of the bid and the ask
};
QString trigger_method_key(TriggerMethod m);                          // "last", "mid"
std::optional<TriggerMethod> trigger_method_from_key(const QString& key);
struct PriceTrigger {
    InstrumentId instrument{0};   // the watched contract as the app knows it (an option's underlying); 0 where unknown
    QString symbol;               // its symbol, for display
    QString contract_ref;         // its broker identity (IB's conId), from IOrderRouter::resolve()
    bool at_or_above{true};       // met at or above `price` (true), or at or below it (false)
    double price{kNaN};
    TriggerMethod method{TriggerMethod::Last};
    bool regular_hours_only{true};  // judged only in the watched contract's regular trading hours
};
// The same condition at the broker but for its price: both or neither, and then the same contract, direction, method and
// hours. What an amend may not change.
bool same_trigger_shape(const std::optional<PriceTrigger>& a, const std::optional<PriceTrigger>& b);
// The same condition at the broker: the same shape and price (within kEps). Two empty ones are the same.
bool same_trigger(const std::optional<PriceTrigger>& a, const std::optional<PriceTrigger>& b);
// B10: the grid a trigger's level is set on: a US stock's tick, whole cents from $1 and 0.0001 below it. The B9 spike sent
// whole cents, and a level IB rounded would never read back as the level the app sent (an amend would never land).
double trigger_increment(double level);
bool on_trigger_grid(double level);  // a valid price, a whole number of increments (within a millionth of one)
double snap_trigger(double level);   // the nearest level on the grid; NaN stays NaN
// "SPY ≥ 585.50" (the watched symbol, the side and the level). At least `decimals` places, and as many as the grid has (4
// below $1), so the text never rounds the level that is sent.
QString trigger_text(const PriceTrigger& t, int decimals = 2);
// "last trade" or "midpoint", for the confirmation and Settings.
QString trigger_method_name(TriggerMethod m);

// Whether an order opens or closes a position (Alpaca's position_intent, with the side). Decided by OrderService at the
// confirmation from the complete positions, net of the open closing orders, and pinned by the confirmation's hash. Unset
// on an order from outside the app, or one journaled before A4.
enum class PositionEffect : std::uint8_t { Unset, Open, Close };
using PaperFlag = hub::BrokerPaper;  // Paper, Live, Unknown; Unknown always refuses trading

inline size_t qHash(OrderType t, size_t seed = 0) { return ::qHash(int(t), seed); }
inline size_t qHash(Tif t, size_t seed = 0) { return ::qHash(int(t), seed); }
inline size_t qHash(OptionBracketMode m, size_t seed = 0) { return ::qHash(int(m), seed); }

// Minimum price increments by price tier. tiers: (from price, increment), ascending by price.
struct TickLadder {
    QVector<QPair<double, double>> tiers;
    // The increment that applies at `price`; 0 for an empty ladder.
    double increment_at(double price) const;
    // Whether `price` is a whole number of increments above its tier's start (within 1e-9 of one).
    bool on_ladder(double price) const;
    // The next valid price `steps` increments away (negative = down), crossing tier boundaries.
    double step(double price, int steps) const;
};

struct BrokerContract {
    QString ref;             // the broker's own id: IB conId, Alpaca asset id, ...
    bool tradable{false};
    bool standard{true};     // false for adjusted or non-standard deliverables (declined for trading in v1)
    double multiplier{1};
    TickLadder ladder;
    QString message;         // the broker's reason when not tradable
};

struct BrokerCapabilities {
    QSet<OrderType> order_types;
    QSet<Tif> tifs;
    bool preview{false};
    bool fractional_shares{false};
    bool outside_rth{false};
    bool options{false};
    bool multi_leg{false};
    bool reports_commission{false};
    bool modify_keeps_id{true};  // IB: true (same id re-sent); Alpaca: false (replace makes a new order)
    // Brackets (decision 0018, B2): the router takes an entry and two exits in one dispatch_bracket, holds the exits until
    // the entry fills, cancels the other exit when one fills, and cancels the exits with an entry cancelled unfilled.
    bool brackets{false};
    // The entry types a bracket can have here; empty: every type in order_types (Alpaca: limit and market only).
    QSet<OrderType> bracket_entry_types;
    bool bracket_leg_modify{false};  // a working leg can be amended (IB re-sends it; Alpaca may not: D8)
    // Cancelling one order of a bracket cancels the rest of its group (Alpaca): the entry and the other exit with it.
    bool cancel_cancels_bracket{false};
    // Cancelling one exit cancels the other exit, and the entry stays (IB: the two exits are one OCA group; seen on IB
    // paper on 2026-12-22, an option bracket's take profit cancelled after the entry filled).
    bool exit_cancel_cancels_other{false};
    // Decision 0020: option brackets on the option's own price only on paper accounts, while the broker's handling of them
    // is still being checked there (IB until QB1's answers are recorded).
    bool premium_option_brackets_paper_only{false};
    // The broker holds an order until another contract's price meets a trigger (OrderRequest::trigger; B9: IB's price
    // conditions). A router without it refuses an op that carries a trigger (op_problem).
    bool conditional_exits{false};
    // Decision 0020: the ways this router holds an option bracket's exits. Empty: no option brackets. Underlying needs
    // conditional_exits too.
    QSet<OptionBracketMode> option_bracket_modes;
    // Decision 0024: the router takes a take profit and a stop loss for a stock or ETF position already held, in one
    // dispatch_exits, and cancels the one when the other fills. The same for a long option, in the ways named here (empty:
    // none). Whether the option-price way is for paper accounts only is premium_option_brackets_paper_only, as for brackets.
    bool exit_pairs{false};
    QSet<OptionBracketMode> option_exit_modes;
    // How far a pair's stop must be from its take profit and from the market, in price (Alpaca's OCO rule); 0: no such rule.
    double min_oco_stop_distance{0};
    // The broker takes an open-or-close intent with each option order (Alpaca's position_intent). The order service then
    // never guesses one: an option order is refused while the positions aren't loaded, or are older than a fill on that
    // contract (Alpaca plan, decision 7).
    bool position_intent{false};
    // The broker refuses an option order while an order on the other side of the same contract is open (IB, error 201:
    // "Cannot have open orders on both sides of the same US Option contract"; seen on IB paper on 2026-12-24, a buy against
    // a filled bracket's exits). The order service warns before such an order is sent.
    bool option_one_side{false};
};

struct Position {
    QString account;
    // The app's own symbol: a ticker ("BRK.B") or a compact OCC symbol, so InstrumentMaster::resolve() finds it.
    // For a position that is not a stock, ETF or option, the broker's own name for it (shown, never resolved).
    QString symbol;
    // Stock (ETFs too: brokers don't tell them apart) or Option; empty for anything else (cash, futures, bonds, ...),
    // which is shown with the broker's values only: no live mark, no chart.
    std::optional<InstrumentKind> kind;
    QString description;     // the broker's description where the symbol says nothing (other kinds); may be empty
    double qty{0};           // signed: shorts are negative
    // The quantity the broker says is free to sell (Alpaca qty_available: not held for an open order). Empty when the broker
    // doesn't say.
    std::optional<double> available;
    double avg_cost{0};      // per unit of price: per share, or per option premium point (not x multiplier)
    double multiplier{1};
    QString currency;
    std::optional<double> market_price, market_value, unrealised, realised, day_pnl;
    Millis time{0};          // when the broker last valued it (market price, value, P&L); 0 = never
};

// The positions a broker reports, and whether the list is complete for its current connection. An empty list
// that isn't complete means "not loaded yet", never "no position" (a covered close needs a complete list).
struct PositionList {
    QVector<Position> positions;
    bool complete{false};
    // The broker connection the list belongs to: the same value as IOrderRouter::connection_generation() of the same
    // broker while that connection lasts. OrderService uses a list only when the two are equal.
    quint64 generation{0};
    // The list is as of this time, on the local clock: every execution this app received (Execution::received) at or
    // before it is in the quantities. A broker whose positions lag its executions sets it before the execution it hasn't
    // reflected yet; OrderService keeps a closing fill in its netting until a complete list as of a later time arrives.
    Millis time{0};
};

struct Execution {
    QString account, order_ref, exec_id, symbol;
    Side side{Side::Buy};
    double qty{0}, price{0};
    Millis time{0};
    std::optional<double> commission;  // brokers that don't report it leave it empty
    QString broker_order_id;  // the broker's order id (IB: the client's order id) for orders without the app's order_ref
    QString perm_ref;         // the broker's permanent order reference (IB permId; Alpaca: the order id)
    QString client_id;        // the API client that placed the order, where the broker scopes order ids by client (IB)
    double cum_qty{0};        // cumulative quantity of the order after this execution, where reported
    // When this app's broker module received the execution live, on the local clock (never the broker's); 0 for a replay
    // (the answer to a request for earlier executions) or one read from the journal. OrderService keeps a closing fill in
    // its netting while a position list is not yet as of a later local time than this.
    Millis received{0};
    // The exec id this execution replaces (a broker's correction); empty for none. Set by the broker module, which
    // knows its own id scheme; the journal follows it and never parses ids.
    QString corrects;
};

struct OrderHandle {
    QString broker, order_ref, broker_order_id;  // strings, never broker integers
};

enum class OrderState : std::uint8_t {
    Draft, Previewed, Submitting, Working, PartiallyFilled, PendingReplace, Replaced,
    PendingCancel, Filled, Cancelled, Rejected, Unknown
};
QString order_state_name(OrderState s);  // the label the UI shows
QString order_state_key(OrderState s);   // the stable name the journal stores ("working", "filled", ...)
std::optional<OrderState> order_state_from_key(const QString& key);
bool order_state_terminal(OrderState s);  // Filled, Cancelled, Rejected, Replaced

// An order as the broker describes it (for orders from outside the app and for reconciliation).
struct OrderDetails {
    QString symbol;           // the app's symbol form
    Side side{Side::Buy};
    double quantity{0};       // total
    OrderType type{OrderType::Limit};
    double limit_price{kNaN};
    Tif tif{Tif::Day};
    double stop_price{kNaN};  // Stop and StopLimit (last, so brace initialisers written before B1 keep their meaning)
    // A bracket's child as the broker reports it (B3): the broker's id of its parent, and its one-cancels-other group
    // (IB's OCA group, Alpaca's group_id). B4: the leg's role, where the broker says it (Alpaca's group_role).
    QString parent_broker_id, oca_group;
    BracketRole bracket_role{BracketRole::None};
    // B9: the order's condition as the broker holds it, where the app can read it (one price condition, a method it
    // knows). conditions_unread: the order has conditions the app can't represent (several, another kind, a condition
    // that cancels the order, ...); `trigger` is then empty.
    std::optional<PriceTrigger> trigger;
    bool conditions_unread{false};
};

struct OrderUpdate {
    OrderHandle handle;
    OrderState state{OrderState::Unknown};
    double filled{0}, avg_fill{0};
    std::optional<OrderHandle> replaced_by;  // set when an amend created a new broker order
    QString broker_status, message;          // raw broker status, for display and the journal
    QString account;
    QString perm_ref;                        // the broker's permanent order reference, when known
    // The API client that placed the order, where the broker scopes its order ids by client (IB's client id); empty for a
    // broker that doesn't, and where the report doesn't say. A broker order id names an order only together with it.
    QString client_id;
    // What the broker says is still to fill, where its report carries it (IB's orderStatus). Journaled for diagnosis only:
    // the app derives what remains from the quantity and the executions, and never reads this.
    std::optional<double> remaining;
    // false for orders this app didn't place (entered in TWS, another API client): shown read-only.
    bool app_owned{true};
    std::optional<OrderDetails> details;     // where the broker sent them (open and completed orders)
    // Where the update came from: open_order | order_status | completed_order | error | local | lookup (a broker's lookup
    // by client order id answered that the order doesn't exist: Alpaca's replacement not found; its later reports outrank it).
    QString source;
    // A warning that leaves the order live (e.g. IB 399): shown, never a state change.
    bool warning_only{false};
    // With warning_only and source "error": the broker refused an amend or cancel, or reported an error on an order it
    // had already acknowledged. The order itself is as it was: a pending change is undone, and the orders are reconciled.
    bool change_refused{false};
    // Which change a refusal is about, when the broker says: a cancel (IB 161, 10147-10149), or either (most errors).
    // With both an amend and a cancel pending and nothing said, neither is undone (the wait ends in Unknown).
    enum class Refused : std::uint8_t { Unspecified, Cancel };
    Refused refused{Refused::Unspecified};
    // The broker's error is a known refusal of the change (IB: a cancel's 161 and 10147-10149, a modify's 104, 105, 135,
    // 110 and 111; Alpaca's replace and cancel rejections and definite answers). Without it the error only says something
    // is wrong with an acknowledged order: a pending amend stops being waited for but may still land, so it stays in the
    // netting (and blocks a second amend) until details match it, a certain refusal arrives, or the order ends.
    bool refusal_certain{false};
    Millis time{0};
};

struct OrderRequest {
    QString broker, account;
    Instrument instrument;
    BrokerContract contract;  // exact broker identity from IOrderRouter::resolve()
    Side side{Side::Buy};
    double quantity{0};       // contracts or shares; for an amend, the new total (filled + remaining)
    OrderType type{OrderType::Limit};
    double limit_price{kNaN};  // Limit and StopLimit
    double stop_price{kNaN};   // Stop and StopLimit: the trigger price
    Tif tif{Tif::Day};
    QString order_ref;        // the app's UUID for the order, stable across amends
    PositionEffect effect{PositionEffect::Unset};  // open or close; an amend keeps the original's
    // A bracket's leg (B2): the id its three legs share (empty for a single order), its role, and on an exit the entry's
    // order_ref. Set by OrderService::submit_bracket; carried in the journal payload, so a restart knows the bracket.
    QString bracket_id;
    BracketRole bracket_role{BracketRole::None};
    QString parent_ref;
    // B9: the order waits at the broker for this price on another contract (an option bracket's exit, B10). Bound by the
    // confirmation's hash and journaled. A router without BrokerCapabilities::conditional_exits refuses it.
    std::optional<PriceTrigger> trigger;
    // Decision 0020: what an option bracket's exit prices are in, on all three of its legs (Own on everything else). Bound
    // by the confirmation's hash and journaled, so a restart and an amend know the bracket's kind without guessing it from
    // the triggers.
    ExitBasis exit_basis{ExitBasis::Own};
    // Decision 0024: a take profit or a stop loss for a position already held, one of a pair with no entry. On both orders of
    // the pair, or neither: a bracket whose entry is missing doesn't have it, so it is never taken for a pair. Bound by the
    // confirmation's hash and journaled.
    bool exits_only{false};
    // Decision 0024: one exit alone, for a position already held. The order is refused unless it closes that position and
    // fits in what is free to close, at the confirmation, at submit and at every later change (close.only), so it can never
    // open one; a limit the market has already reached is refused (that is a close now); and an option's may wait for its
    // underlying's price. Bound by the hash and journaled. The app's own rule: a router needs nothing from it.
    bool closes_only{false};
};

// What is wrong with three requests as one bracket's entry, take profit and stop loss, or "" (decision 0020, "Allowed
// shapes"): the roles; one basis on all three that fits the instrument (Own for a stock or an ETF, Underlying or Premium
// for an option); no trigger on the entry; the exits on the other side; and the exits' types and triggers the basis calls
// for. An option bracket buys to open at a limit or at the market. The contract, quantity and ids are the router's checks.
QString bracket_shape_problem(const OrderRequest& entry, const OrderRequest& take_profit, const OrderRequest& stop_loss);

// What is wrong with two requests as the exits of a position already held, or "" (decision 0024): both marked exits_only, with
// no parent; their roles; one contract, side and basis; and the types and triggers the basis calls for, as a bracket's exits
// have them. An option's exits sell it. `as_placed`: their quantities are equal too. Not asked of a pair that is working,
// because a broker may lower one order's quantity as the other fills.
QString exits_shape_problem(const OrderRequest& take_profit, const OrderRequest& stop_loss, bool as_placed = true);

struct OrderPreview {
    bool ok{false};
    // Empty where the broker reports nothing usable (e.g. IB's DBL_MAX outside hours).
    std::optional<double> init_margin_change, maint_margin_change, equity_with_loan;
    std::optional<double> commission_min, commission_max;
    QString currency, warning, message;
};

// A usable price: finite and above zero.
inline bool valid_price(double v) { return std::isfinite(v) && v > 0; }
// A whole number of shares or contracts, within the comparison tolerance.
inline bool whole_number(double v) { return std::abs(v - std::round(v)) < kEps; }

struct OrderOp {
    enum Kind : std::uint8_t { Place, Amend, Cancel };
    QString op_id;            // UUID, committed to the journal BEFORE dispatch
    Kind kind{Place};
    OrderRequest request;     // for an amend: the complete order as it is to be (total quantity)
    QByteArray payload_hash;
    QString profile, account;
    PaperFlag paper{PaperFlag::Unknown};
    quint64 connection_generation{0};
    QString broker_order_id;  // amend and cancel: the broker's id of the order they change
    QString replaces_ref;     // amend on a broker that replaces (modify_keeps_id false): the order it replaces
    QString client_id;        // the API client the op is sent as (IOrderRouter::client_id); empty where the broker has none
    // Wall clock (ms since the epoch) after which the router must not transmit this op: it refuses it with a definite
    // answer instead of sending it late, after the owner has been told it wasn't sent. 0 = no deadline.
    Millis deadline{0};
    // The router's last look, just before the write (and again when the op waits in a queue): "" = still valid, else why it
    // isn't. It may run on the router's thread, so it may read only copies and atomics, never the order service's state.
    // Unset for a cancel, which is always sent.
    std::function<QString()> still_valid;
};

// The checks a router makes before it writes an op, in one place (every router calls it, at the front and at the write):
// a trigger the router can't hold, the op's connection generation against the current one, a block on trading, the
// deadline, then the order service's still_valid. "" = it may be written; otherwise the reason it may not. `late` is the
// reason given once the deadline has passed. `conditional_exits` is the router's capability: a router that doesn't pass it
// refuses every place or amend that carries a trigger, because sent without its trigger an exit would go to the market as
// soon as its entry fills.
QString op_problem(const OrderOp& op, quint64 current_generation, const QString& blocked, Millis now, Millis deadline,
                   const QString& late, bool conditional_exits = false);

// What happened when a router was handed an op. `sent` means the bytes went to the broker (the socket write,
// or the HTTP request); refused ops were never transmitted.
struct DispatchResult {
    bool sent{false};
    QString broker_order_id;  // the id the broker will report the order under
    QString message;          // why it was refused
};

// What a reconciliation checked; orders not found in any source stay Unknown.
struct ReconcileResult {
    bool ok{false};
    QStringList sources;      // e.g. "open orders", "completed orders", "executions"
    QString message;
};

// ---------------------------------------------------------------- prices for order checks
// A quote as the order checks see it, from whichever provider supplies it (QuoteService's snapshot for stocks,
// the option tick for options).
struct MarketQuote {
    double bid{kNaN}, ask{kNaN}, last{kNaN};
    Millis bid_time{0}, ask_time{0}, last_time{0};
    bool stream{false};       // the bid/ask came from a real-time stream (not a snapshot)
    bool delayed{false};      // the provider says the data is delayed
    QString provider;         // of the last trade
    QString quote_provider;   // of bid/ask
    QString feed;             // the instrument's feed status ("live", "offline", ...); empty when none was published
};
enum class Strictness : std::uint8_t {
    Strict,    // live market orders: the executable side only, real-time stream, fresh, finite, positive, not crossed
    Estimate,  // paper notional and notices: the executable side if valid, else the mid, else the last, any age
};
struct PriceCheck {
    std::optional<double> price;
    QString reason;           // why there is none (Strict), for the ticket
};
// The price an order on `side` would trade at. Strict refuses missing, stale (older than freshness_ms), delayed,
// snapshot and crossed quotes, with no fallback to the last or the mid.
PriceCheck price_for(const MarketQuote& q, Side side, Strictness strictness, Millis now, Millis freshness_ms);

// ---------------------------------------------------------------- hub topics with broker payloads
// (declared here rather than in swa_hub because the payload types live in this module)
struct AccountSummary {
    QString broker, account, currency;
    std::optional<double> net_liquidation, cash, buying_power, maintenance_margin, day_pnl, unrealised, realised;
    Millis time{0};
};
struct PositionsTopic {
    using Payload = PositionList;
    QString broker;
    static constexpr const char* kind = "positions";
    QString key() const { return broker; }
};
struct AccountSummaryTopic {
    using Payload = AccountSummary;
    QString broker, account;
    static constexpr const char* kind = "accountsummary";
    QString key() const { return broker + "/" + account; }
};
struct OrdersTopic {
    using Payload = OrderUpdate;
    QString broker;
    static constexpr const char* kind = "orders";
    QString key() const { return broker; }
};
struct ExecutionsTopic {
    using Payload = Execution;
    QString broker;
    static constexpr const char* kind = "executions";
    QString key() const { return broker; }
};

class IBrokerAccount {
public:
    virtual ~IBrokerAccount() = default;
    virtual QString broker_id() const = 0;  // "ib" | "alpaca" | "demo"
    // Positions, account summary, P&L and executions are published on the hub; BrokerStatusTopic
    // carries a PaperFlag per account.
    virtual void start() = 0;
    virtual void stop() = 0;
    // The account the user is looking at ("" = all). Brokers that stream per-position values for one account at a
    // time (IB's reqAccountUpdates) switch to it; others ignore it.
    virtual void set_detail_account(const QString& account) { (void)account; }
    // The account's number as the broker reports it; "" until known. OrderService's trading switches are keyed by it.
    virtual QString account_number() const { return {}; }
    // Settings → Trading: trading is on or off for this account. Only Alpaca reacts (its refresh runs while trading is on,
    // plan A1 item 3); the others ignore it.
    virtual void set_trading_enabled(bool on) { (void)on; }
};

// Routers publish OrdersTopic{broker} (OrderUpdate, already mapped to the neutral OrderState). Executions come
// from the broker's ExecutionsTopic, which its IBrokerAccount publishes. Every callback runs on the GUI thread.
class IOrderRouter {
public:
    virtual ~IOrderRouter() = default;
    virtual QString broker_id() const = 0;
    virtual BrokerCapabilities capabilities() const = 0;
    virtual void resolve(const Instrument& in, std::function<void(BrokerContract)> done) = 0;
    virtual void preview(const OrderRequest& req, std::function<void(OrderPreview)> done) = 0;  // only if capabilities().preview
    virtual quint64 connection_generation() const = 0;  // changes on every reconnect or session/account switch
    // Why no order can be sent on this connection now ("" = it can): not connected, a remote host, a read-only
    // session, the broker's own link down. OrderService refuses every order while it says so.
    virtual QString trading_blocked() const = 0;
    // True (the default) when the status topic is the connection trading depends on. A router that gates trading by its own
    // checks (its account read and its own order stream) returns false: its status topic is another connection (Alpaca's is
    // the market-data stream), and that connection's state must not refuse orders or hide positions.
    virtual bool status_gates_trading() const { return true; }
    // The API client this router sends orders as, where the broker scopes order ids by client (IB's client id): an order
    // placed as one client can't be changed by its id as another. Empty (the default) for a broker without clients.
    virtual QString client_id() const { return {}; }
    // place / amend / cancel; called only by OrderService after the journal commit. Never retried,
    // de-duplicated or replayed: order traffic doesn't go through RequestScheduler. An op whose
    // connection_generation is no longer current, or whose deadline has passed, is refused, not sent. `done` reports the
    // transmit, exactly once, and no later than the op's deadline: sent (bytes written) or refused (nothing was written).
    virtual void dispatch(const OrderOp& op, std::function<void(DispatchResult)> done) = 0;
    // A bracket (B2): the entry and its two exits, as one unit. All three are written or none: the op_problem checks run on
    // every leg first, and one that fails refuses all three with its reason. `done` is called once, with the three results
    // in the order entry, take profit, stop loss. Default (a router without capabilities().brackets): all three refused.
    virtual void dispatch_bracket(const OrderOp& entry, const OrderOp& take_profit, const OrderOp& stop_loss,
                                  std::function<void(QVector<DispatchResult>)> done) {
        (void)entry, (void)take_profit, (void)stop_loss;
        const DispatchResult no{false, {}, QStringLiteral("This broker doesn't take bracket orders here.")};
        done({no, no, no});
    }
    // Decision 0024: a take profit and a stop loss for a position already held, linked so that one filled cancels the other
    // (and one partly filled leaves no more than the rest to the other). Refused unless exits_shape_problem finds nothing and
    // op_problem passes both; then neither is written. **The take profit is never sent when the stop loss isn't**: the
    // router writes the stop loss first, or both in one message. The other way round can happen (the connection drops after
    // the stop): the stop then works alone, and only the take profit is refused. `done` is called once, with the results in
    // the order take profit, stop loss. Default (a router without exit_pairs and option_exit_modes): both refused.
    virtual void dispatch_exits(const OrderOp& take_profit, const OrderOp& stop_loss,
                                std::function<void(QVector<DispatchResult>)> done) {
        (void)take_profit, (void)stop_loss;
        const DispatchResult no{false, {}, QStringLiteral("This broker doesn't take a linked take profit and stop loss here.")};
        done({no, no});
    }
    // Open orders, completed orders (where supported) and executions, published on the topics; then `done`.
    virtual void reconcile(std::function<void(ReconcileResult)> done) = 0;
    // The app's orders that OrderService holds as not ended on this broker (working, pending, or Unknown and unresolved;
    // not those still being sent), given when the router is added and before each reconcile the service asks for. A
    // router whose reconcile reads can miss an order that ended while it was disconnected (Alpaca's closed orders are read
    // by submit time) looks each missing one up. Default: unused.
    struct WatchedOrder {
        QString order_ref, account;
        bool unknown{false};  // the service holds it as Unknown: a lookup that finds nothing changes nothing
        // B4: a bracket's exit, and the broker's id for it when known. On Alpaca an exit has no client order id of the
        // app's: it is known by its id, and looked up by it.
        QString broker_order_id;
        BracketRole bracket_role{BracketRole::None};
        QString parent_ref;  // an exit's entry: the router names the bracket's legs by it after a restart
        // Decision 0024: one of a pair with no entry (parent_ref is empty). Its stop loss is named by the take profit's ref.
        bool exits_only{false};
        QString take_profit_ref;
    };
    virtual void watch_orders(const QVector<WatchedOrder>& orders) { (void)orders; }
};

}  // namespace swa::market
