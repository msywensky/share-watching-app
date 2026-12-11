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
#include <QVector>

#include <cstdint>
#include <functional>
#include <optional>

#include "base/types.hpp"
#include "hub/hub.hpp"

namespace swa::market {

enum class Side : std::uint8_t { Buy, Sell };
enum class OrderType : std::uint8_t { Limit, Market };
enum class Tif : std::uint8_t { Day };
using PaperFlag = hub::BrokerPaper;  // Paper, Live, Unknown; Unknown always refuses trading

inline size_t qHash(OrderType t, size_t seed = 0) { return ::qHash(int(t), seed); }
inline size_t qHash(Tif t, size_t seed = 0) { return ::qHash(int(t), seed); }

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
    double avg_cost{0};      // per unit of price: per share, or per option premium point (not x multiplier)
    double multiplier{1};
    QString currency;
    std::optional<double> market_price, market_value, unrealised, realised, day_pnl;
    Millis time{0};          // when the broker last valued it (market price, value, P&L); 0 = never
};

struct Execution {
    QString account, order_ref, exec_id, symbol;
    Side side{Side::Buy};
    double qty{0}, price{0};
    Millis time{0};
    std::optional<double> commission;  // brokers that don't report it leave it empty
};

struct OrderHandle {
    QString broker, order_ref, broker_order_id;  // strings, never broker integers
};

enum class OrderState : std::uint8_t {
    Draft, Previewed, Submitting, Working, PartiallyFilled, PendingReplace, Replaced,
    PendingCancel, Filled, Cancelled, Rejected, Unknown
};
QString order_state_name(OrderState s);
bool order_state_terminal(OrderState s);  // Filled, Cancelled, Rejected, Replaced

struct OrderUpdate {
    OrderHandle handle;
    OrderState state{OrderState::Unknown};
    double filled{0}, avg_fill{0};
    std::optional<OrderHandle> replaced_by;  // set when an amend created a new broker order
    QString broker_status, message;          // raw broker status, for display and the journal
};

struct OrderRequest {
    QString broker, account;
    Instrument instrument;
    BrokerContract contract;  // exact broker identity from IOrderRouter::resolve()
    Side side{Side::Buy};
    double quantity{0};       // contracts or shares; for an amend, the new total (filled + remaining)
    OrderType type{OrderType::Limit};
    double limit_price{kNaN};
    Tif tif{Tif::Day};
    QString order_ref;        // the app's UUID for the order, stable across amends
};

struct OrderPreview {
    bool ok{false};
    // Empty where the broker reports nothing usable (e.g. IB's DBL_MAX outside hours).
    std::optional<double> init_margin_change, maint_margin_change, equity_with_loan;
    std::optional<double> commission_min, commission_max;
    QString currency, warning, message;
};

struct OrderOp {
    enum Kind : std::uint8_t { Place, Amend, Cancel };
    QString op_id;            // UUID, committed to the journal BEFORE dispatch
    Kind kind{Place};
    OrderRequest request;
    QByteArray payload_hash;
    QString profile, account;
    PaperFlag paper{PaperFlag::Unknown};
    quint64 connection_generation{0};
};

// ---------------------------------------------------------------- hub topics with broker payloads
// (declared here rather than in swa_hub because the payload types live in this module)
struct AccountSummary {
    QString broker, account, currency;
    std::optional<double> net_liquidation, cash, buying_power, maintenance_margin, day_pnl, unrealised, realised;
    Millis time{0};
};
struct PositionsTopic {
    using Payload = QVector<Position>;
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
};

class IOrderRouter {
public:
    virtual ~IOrderRouter() = default;
    virtual QString broker_id() const = 0;
    virtual BrokerCapabilities capabilities() const = 0;
    virtual void resolve(const Instrument& in, std::function<void(BrokerContract)> done) = 0;
    virtual void preview(const OrderRequest& req, std::function<void(OrderPreview)> done) = 0;  // only if capabilities().preview
    virtual quint64 connection_generation() const = 0;  // changes on every reconnect or session/account switch
    // place / amend / cancel; called only by OrderService after the journal commit. Never retried,
    // de-duplicated or replayed: order traffic doesn't go through RequestScheduler.
    virtual void dispatch(const OrderOp& op) = 0;
    virtual void reconcile() = 0;  // open orders, completed orders (where supported) and executions
};

}  // namespace swa::market
