// SPDX-License-Identifier: Apache-2.0
// swa_alpaca: trading on Alpaca, phases A0 to A3 of docs/alpaca-trading-plan.md. Decisions: docs/decisions/0013-alpaca-trading.md.
//
// A0 (foundations): the order lane for POST, PATCH and DELETE, the trade_updates connection, the paper flag from the trading host.
// A1 (read-only): the account and its positions, read through the REST scheduler.
// A2: contract lookups for the ticket (stock and standard option), with refusals and tick ladders.
// A3: stock orders on paper (place, amend as a replace, cancel), the trade-updates stream, reconcile, outside orders. The
//   router sends an order only while the account gates pass, the trade-updates stream is up and no reconcile is still being
//   read, and only on the connection generation the op was prepared for.
//
// Threads: REST replies and the account arrive on the GUI thread. The trade_updates connection runs on a
// market::FeedThread; its callbacks run there and the owner marshals them to the GUI thread.
#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVector>

#include <QHash>
#include <QSet>

#include <deque>
#include <functional>
#include <memory>
#include <vector>
#include <optional>

#include "alpaca/alpaca.hpp"
#include "alpaca/alpaca_providers.hpp"
#include "base/inflight.hpp"
#include "hub/hub.hpp"
#include "market/broker.hpp"
#include "market/live_alloc.hpp"
#include "market/net.hpp"
#include "market/reconnect.hpp"
#include "market/registry.hpp"

class QWebSocket;

namespace swa::alpaca::trading {

// =============================================================== pure parsing and mapping
// GET /v2/account: the fields the app shows and the checks read.
struct AccountInfo {
    bool valid{false};
    QString account_number, status, currency, options_approved_level, options_trading_level;
    bool trading_blocked{false}, account_blocked{false}, pattern_day_trader{false};
    double buying_power{kNaN}, cash{kNaN}, equity{kNaN}, options_buying_power{kNaN};
    double last_equity{kNaN};  // equity at the previous trading day's close
};
AccountInfo parse_account(const QByteArray& json);
// The account summary's P&L from Alpaca's own figures (Alpaca reports no realised P&L, so that stays empty):
// - day P&L: equity less last_equity (the previous close's), as Alpaca's dashboard shows the day's change; money moved in
//   or out today is in it too;
// - unrealised: the sum of the positions' unrealized_pl, only from a complete list where every position reports it (a
//   partial sum would look complete). No positions: 0.
std::optional<double> day_pnl_of(const AccountInfo& a);
std::optional<double> unrealised_of(const std::optional<QVector<market::Position>>& positions);

// GET /v2/positions. Shorts are negative (Alpaca reports the side). Options: avg_entry_price is per share of premium,
// multiplier 100 (the docs' example: 2 contracts, average 6.05, cost basis 1210 = 2 x 6.05 x 100).
QVector<market::Position> parse_positions(const QByteArray& json, const QString& account, Millis time);

// An error reply: the HTTP status, Alpaca's numeric code and the message. Decisions use the code; the message is for the
// owner and can change without notice (decision 8).
struct ApiError {
    int status{0};
    int code{0};
    QString message;
    // A refusal Alpaca gave: a 4xx with a body. Anything else (no answer, 5xx, 429) is not a refusal (decision 3).
    bool definite() const { return status >= 400 && status < 500 && status != 429 && code != 0; }
};
ApiError parse_error(int status, const QByteArray& body);

// The paper flag from the trading host (decision 6): paper-api is paper, api is live, anything else is unknown, and an
// unknown host refuses trading.
hub::BrokerPaper paper_of_host(const QString& trading_host);

// One frame of the trade_updates stream as a JSON object: JSON text, or MessagePack (the paper stream sends binary
// frames). An unreadable frame gives an empty object.
QJsonObject frame_json(const QByteArray& frame);

// =============================================================== transport pieces
// Sends POST, PATCH and DELETE on its own transport and token bucket. Nothing is retried and nothing is de-duplicated.
// A request whose deadline has passed, or whose check fails at the write, is not sent. Reads (account, positions,
// lookups) do not use this lane; they go through the REST scheduler (decision 5).
class AlpacaOrderLane final : public QObject {
    Q_OBJECT
public:
    // `check` runs just before the write and returns "" to go ahead, or the reason not to send. `written` runs once:
    // sent = true when the request has gone to the transport, sent = false (with the reason) when it was refused.
    // `reply` runs when the answer arrives. Status 0 means no answer: the request may still have reached Alpaca.
    using Check = std::function<QString()>;
    using Written = std::function<void(bool sent, QString message)>;
    using Reply = std::function<void(const market::HttpResponse&)>;
    // `per_minute` is the bucket's refill rate. Until the trading limit is measured (plan, Still open 2), it is 60.
    explicit AlpacaOrderLane(std::unique_ptr<market::HttpTransport> transport, int per_minute = 60, QObject* parent = nullptr);
    ~AlpacaOrderLane() override;
    void send(market::HttpRequest request, Millis deadline, Check check, Written written, Reply reply);
    int queued() const { return int(queue_.size()); }

private:
    struct Pending {
        market::HttpRequest request;
        Millis deadline{0};
        Check check;
        Written written;
        Reply reply;
    };
    void pump();
    void refill();
    std::unique_ptr<market::HttpTransport> transport_;
    int per_minute_;
    double tokens_;
    Millis last_refill_{0};
    std::deque<Pending> queue_;
    QTimer timer_;
};

// The trade_updates connection: wss://{trading host}/stream, authenticated, then listening to trade_updates. It
// reconnects through ReconnectPolicy. Frames (as JSON objects) go to Callbacks::frame on the feed thread.
class AlpacaTradeStream final : public QObject {
    Q_OBJECT
public:
    enum class State : std::uint8_t { Off, Connecting, Listening, Refused, Lost };
    struct Callbacks {
        std::function<void(const QJsonObject& frame)> frame;  // feed thread: trade_updates frames only
        std::function<void(State, QString message)> state;     // feed thread
    };
    AlpacaTradeStream(Config cfg, Callbacks cb, QObject* parent = nullptr);
    ~AlpacaTradeStream() override;
    void start();
    void stop();
    // "https://host" becomes "wss://host/stream"; "http://127.0.0.1:port" (tests) becomes "ws://127.0.0.1:port/stream".
    static QString url_for(const QString& trading_host);

private:
    void connect_socket();
    void on_text(const QByteArray& frame);
    void set_state(State s, const QString& message);
    void schedule_reconnect();
    Config cfg_;
    Callbacks cb_;
    market::FeedThread feed_;
    QWebSocket* ws_{nullptr};                             // feed thread
    QTimer* reconnect_timer_{nullptr};                    // feed thread
    std::unique_ptr<market::ReconnectPolicy> reconnect_;  // feed thread
    bool running_{false};                                 // GUI thread
};

// =============================================================== broker pieces
// The account (A1): GET /v2/account and GET /v2/positions through the REST scheduler, interactive priority. Publishes
// PositionsTopic{alpaca}, complete only after both reads succeed, and AccountSummaryTopic. Reloaded when the broker
// account starts (the portfolio calls start()), and on request.
class AlpacaAccount final : public QObject, public market::IBrokerAccount {
    Q_OBJECT
public:
    AlpacaAccount(AlpacaRest& rest, hub::DataHub& hub, QObject* parent = nullptr);
    QString broker_id() const override { return kId; }
    // Reads once now. Then, while trading is on for the account, every 30 s until stop() (plan A1, item 3): the portfolio
    // always shows the positions, and the refresh only runs when the account can trade.
    void start() override;
    void stop() override;
    void set_trading_enabled(bool on) override;
    // The number from the last successful account read: a failed read must not make the switch read it as unknown.
    QString account_number() const override { return number_; }
    void reload();
    // The timer's interval and state; tests check them.
    int refresh_interval_ms() const { return refresh_.interval(); }
    bool refresh_running() const { return refresh_.isActive(); }

    // Told the account once it has been read, so the instance can pass the number and paper flag on.
    void set_on_account(std::function<void(const AccountInfo&)> f) { on_account_ = std::move(f); }
    // The router's generation: the list says which connection it was read under. Defaults to 0.
    void set_generation_source(std::function<quint64()> f) { generation_ = std::move(f); }

    std::optional<AccountInfo> info() const { return info_; }
    // The last complete list; nullopt until a complete read has succeeded.
    std::optional<QVector<market::Position>> complete_positions() const { return positions_; }
    // Signed quantity held of a symbol in the complete list (0 when absent); nullopt when the list is not complete.
    std::optional<double> held(const QString& symbol) const;
    // A fill the app received (signed: a sell is negative). The list is "as of" a time after it only once a read shows
    // the position moved by it: Alpaca's positions can lag its fill event, and a read already under way when the fill
    // came returns the position before it. Until then the list keeps its earlier time, so the order service still counts
    // the fill as not in the positions, and the account reads again every second, for up to kSettleTries reads.
    void expect_fill(const QString& symbol, double signed_qty);
    static constexpr int kSettleTries = 10;
    static constexpr int kSettleMs = 1000;

private:
    void publish();
    AlpacaRest& rest_;
    hub::DataHub& hub_;
    QTimer refresh_;  // GUI thread
    bool started_{false};       // GUI thread: start() called and not stop()ped
    bool trading_on_{false};    // GUI thread: Settings → Trading for this account
    std::function<quint64()> generation_;
    std::function<void(const AccountInfo&)> on_account_;
    std::optional<AccountInfo> info_;
    QString number_;  // GUI thread: the account number of the last successful account read; kept across failed reads
    std::optional<QVector<market::Position>> positions_;
    // GUI thread: the connection generation positions_ was read on (when its read was sent). The list carries it, so a
    // read that straddles a reconnect reads as the old connection's list, which the order service doesn't trust.
    quint64 positions_generation_{0};
    bool reading_{false};
    bool again_{false};
    // GUI thread. as_of_: when the read the list is trusted as of was sent (PositionList::time). expected_: the position
    // each fill not yet seen in a read should leave, by symbol. settle_tries_: reads since the first unseen fill.
    Millis as_of_{0};
    QHash<QString, double> expected_;
    int settle_tries_{0};
};

// ---------------------------------------------------------------- orders (phase A3)
// One order as Alpaca's order object describes it. REST replies and trade_updates events carry the same fields.
struct TradeOrder {
    QString id, client_order_id, symbol, side, type, status, replaced_by, replaces, asset_class, time_in_force;
    double qty{0}, filled_qty{0}, filled_avg_price{kNaN}, limit_price{kNaN}, stop_price{kNaN};
    Millis time{0};  // updated_at (or submitted_at, created_at), local ms
    // A bracket (B4): Alpaca's group of the entry and its legs, and this order's role in it ("entry", "take_profit",
    // "stop_loss"). The legs, when the record nests them (a POST reply, a nested read); a leg's own client id is Alpaca's.
    QString order_class, group_id, group_role;
    std::vector<TradeOrder> legs;
};
// A group_role as the neutral role; None when it is none of the three.
market::BracketRole bracket_role_from_alpaca(const QString& group_role);
TradeOrder parse_trade_order(const QJsonObject& o);
// Alpaca's name for an order type ("market", "limit", "stop", "stop_limit"), and back. Another Alpaca type (trailing_stop)
// reads as nothing; the details then call it a limit order, as before B1.
QString alpaca_order_type(market::OrderType t);
std::optional<market::OrderType> order_type_from_alpaca(const QString& type);
// The neutral state for an order status or a trade_updates event name. Anything not in the table is Unknown and visible,
// never guessed (plan A3, item 5). `accepted` is Working, not Submitting: OrderService turns a Submitting order that gets
// no change into Unknown after 10 s, and an order Alpaca holds (an off-hours DAY order) is acknowledged.
market::OrderState state_for_status(const QString& status);
// Whether a client_order_id is one the app generated (a UUID, the order ref). Other orders are outside orders (plan A3, item 7).
bool is_app_order_ref(const QString& client_order_id);  // the app's prefix and a UUID after it
QString wire_client_id(const QString& ref);             // the client_order_id Alpaca receives: the app's prefix and the ref
QString ref_from_client_id(const QString& client_order_id);  // the ref for an app order; an outside order keeps its client id
// The bodies for POST /v2/orders and for PATCH /v2/orders/{id} (qty and limit price, with the new client_order_id).
QJsonObject place_body(const market::OrderRequest& r);
// POST /v2/orders for a bracket (B4): the entry's body with order_class "bracket", take_profit.limit_price and
// stop_loss.stop_price (and limit_price for a stop-limit).
QJsonObject bracket_body(const market::OrderRequest& entry, const market::OrderRequest& take_profit, const market::OrderRequest& stop_loss);
QJsonObject amend_body(const market::OrderRequest& r);
// One trade_updates frame, mapped to what the router publishes. `update` is empty for a frame that carries no order.
struct TradeEvent {
    TradeOrder order;  // the order the frame carries (the router maps a bracket's leg by it, B4)
    std::optional<market::OrderUpdate> update;
    std::optional<market::Execution> exec;  // fill and partial_fill only
};
TradeEvent map_trade_event(const QJsonObject& frame, const QString& account, Millis now);

// The order router. Phase A3: place (POST), amend (PATCH, a replace with a new id) and cancel (DELETE) on the order lane,
// which never retries. The state comes from the trade_updates stream, which the router owns, and from reconcile (open
// and closed orders, fills). An answer that is unclear (no answer, 5xx, an unreadable reply) leaves the order Unknown and
// is looked up by client_order_id; nothing is resent. The blocked reason applies the account gates (A1, item 2).
class AlpacaOrderRouter final : public QObject, public market::IOrderRouter {
    Q_OBJECT
public:
    // `user` is the store whose broker_contract table caches the contracts; null means no cache (tests). The order lane
    // sends over `order_transport`, which must not be the REST scheduler's (its requests are never retried).
    AlpacaOrderRouter(AlpacaAccount& account, AlpacaRest& rest, hub::DataHub& hub, store::UserStore* user,
                      std::unique_ptr<market::HttpTransport> order_transport, QObject* parent = nullptr);
    ~AlpacaOrderRouter() override;
    QString broker_id() const override { return kId; }
    market::BrokerCapabilities capabilities() const override;
    void resolve(const Instrument& in, std::function<void(market::BrokerContract)> done) override;
    void preview(const market::OrderRequest& req, std::function<void(market::OrderPreview)> done) override;
    // Changes on every change of the trade-updates connection (up or down): an op from an earlier one is refused.
    quint64 connection_generation() const override { return generation_; }
    QString trading_blocked() const override;
    // The status topic is the market-data stream's: trading is gated by the account read and the trade-updates stream here.
    bool status_gates_trading() const override { return false; }
    void dispatch(const market::OrderOp& op, std::function<void(market::DispatchResult)> done) override;
    // A bracket (B4): one POST with order_class "bracket". Alpaca makes the two legs and names them; the router maps them
    // to the app's exit refs by their group_role.
    void dispatch_bracket(const market::OrderOp& entry, const market::OrderOp& take_profit, const market::OrderOp& stop_loss,
                          std::function<void(QVector<market::DispatchResult>)> done) override;
    void reconcile(std::function<void(market::ReconcileResult)> done) override;
    // The order service's app orders not yet ended: replaces the set the next reconcile looks up when its reads miss one.
    void watch_orders(const QVector<WatchedOrder>& orders) override;
    // The trade-updates connection. Reconcile starts it too; it's idempotent.
    void start_stream();
    bool listening() const { return listening_; }
    // A read of Alpaca's orders and fills is under way after a connection (or one failed): writes wait for it.
    bool reconciling() const { return reconciling_; }

private:
    void place(const market::OrderOp& op, std::function<void(market::DispatchResult)> done);
    void amend(const market::OrderOp& op, std::function<void(market::DispatchResult)> done);
    // Why a live market or stop order can't go out on this feed; empty when it can (place and amend).
    QString live_feed_problem(const market::OrderOp& op) const;
    void cancel(const market::OrderOp& op, std::function<void(market::DispatchResult)> done);
    // GET /v2/orders:by_client_order_id for an order whose answer was unclear. found = true when Alpaca has it (published).
    void lookup(const QString& ref, std::function<void(bool found, int status)> done);  // by client order id; status: HTTP
    // A GET through the REST scheduler (reads are retried there; order writes are not).
    void read(const QString& path_and_query, market::RequestPriority priority, std::function<void(const market::HttpResponse&)> done);
    void publish_record(const TradeOrder& o, market::OrderState state, const QString& source, const QString& message = {});
    // An order record and the legs it nests, each published through annotate.
    void publish_tree(const TradeOrder& o, const QString& source);
    // A bracket's order (B4): its group and role on the details; a leg of the app's bracket gets its exit ref and is the
    // app's. False: a leg whose group's entry the router hasn't seen yet (the caller holds it back until it has).
    bool annotate(const TradeOrder& o, market::OrderUpdate& u);
    // A leg held until its entry is seen, with its fill if the frame carried one (published after the leg's update).
    void hold_leg(const TradeOrder& o, market::OrderUpdate u, std::optional<market::Execution> exec = std::nullopt);
    void flush_legs(const QString& group_id);  // one group's legs, now that its entry is known
    // Legs held since before `before` whose entry never came: published as they are (outside orders). Never while a
    // bracket's answer or a reconcile is outstanding (busy_): its entry may still come.
    void release_stale(Millis before);
    void emit_fill(market::Execution x);         // once per fill (new_fill), with the position's reload
    void emit_leg_fill(market::Execution x);     // a bracket leg's fill: after its update has reached every subscriber
    void read_nested(const QString& entry_id);   // an entry with its legs nested: names the legs a reply or lookup left out
    void publish_update(market::OrderUpdate u);
    void publish_execution(market::Execution x);
    void on_frame(const QJsonObject& frame);
    bool new_fill(const market::Execution& x);  // true once per fill: by cumulative quantity, across stream and reconcile
    QString write_gate();                        // why an order write must wait: account gates, then the trade-updates stream
    void on_stream_state(AlpacaTradeStream::State s, const QString& message);
    void reconcile_reads(std::function<void(market::ReconcileResult)> done);
    // GET the FILL activities since `after`, oldest first, page after page into `acc`; then `done`.
    static constexpr int kFillsPageSize = 100;   // Alpaca's largest page
    static constexpr int kFillsMaxPages = 100;   // past this a reconcile fails (writes wait) rather than read on
    void read_fills(const QString& after, const QString& page_token, std::shared_ptr<std::vector<market::Execution>> acc, int pages,
                    std::function<void(bool ok, const QString& message)> done);

    AlpacaAccount& account_;
    AlpacaRest& rest_;
    hub::DataHub& hub_;
    std::unique_ptr<market::BrokerContractCache> cache_;            // GUI thread; null without a store
    base::InflightMerger<QString, market::BrokerContract> merger_;  // concurrent lookups of one symbol share one request
    AlpacaOrderLane lane_;                                          // order writes: POST, PATCH, DELETE; never retried
    std::unique_ptr<AlpacaTradeStream> stream_;                     // declared after lane_: destroyed first (joins its thread)
    quint64 generation_{1};                                         // GUI thread
    bool listening_{false};                                         // GUI thread
    bool refused_{false};                                           // GUI thread: Alpaca refused the trade-updates connection
    bool reconciling_{false};                                       // GUI thread: writes wait for a reconcile that succeeds
    Millis last_reconcile_{0};                                      // GUI thread; 0 = never
    QSet<QString> seen_execs_;                                      // execution ids already published from trade updates
    QHash<QString, double> filled_hw_;                              // highest cumulative fill published per broker order id
    // GUI thread: the app's orders not yet ended, by order ref, as last published or as the order service last gave them
    // (watch_orders). A reconcile looks up those of this account that its order reads don't return. `touched` is when the
    // router last published the order (0 = given by the service): a lookup's "not found" is dropped for an order
    // published after its pass started, and for one already Unknown.
    struct Watched {
        QString account;
        bool unknown{false};
        Millis touched{0};
        QString broker_id;  // B4: an exit is looked up by its Alpaca id, never by a client id (it has none of the app's)
        bool exit{false};
    };
    QHash<QString, Watched> open_refs_;
    // Brackets (B4), GUI thread. A group: its entry's Alpaca id and ref, and the app's refs for its legs.
    struct Group {
        QString entry_id, entry_ref;
        bool app{false};
        QString take_profit_ref, stop_loss_ref;
    };
    QHash<QString, Group> groups_;                                 // by group_id
    QHash<QString, std::pair<QString, QString>> bracket_refs_;     // the app's entry ref -> its take profit and stop loss refs (sent this run)
    QHash<QString, QString> exit_refs_;                            // a leg's Alpaca id -> the app's exit ref
    struct HeldLeg {
        TradeOrder order;
        market::OrderUpdate update;
        std::optional<market::Execution> exec;
        Millis since{0};
    };
    QHash<QString, std::vector<HeldLeg>> held_legs_;               // by group_id: legs seen before their entry
    QTimer held_flush_;                                            // checks for legs held back too long (release_stale)
    int busy_{0};  // bracket answers, entry lookups and reconcile passes outstanding: held legs wait for them
    // Liveness token: reply callbacks hold a weak_ptr and return once the router is gone (a reply can outlive it in the lane or scheduler).
    std::shared_ptr<int> alive_{std::make_shared<int>(0)};
};

// Whether a market order may go out on an account with this feed: a live account needs a real-time feed, SIP for a stock
// (plan A2, item 4) and OPRA for an option (A4, item 3; Basic's indicative feed is not the NBBO). Paper accepts any feed.
// Checked at the write (phase A3).
bool market_order_feed_ok(const QString& feed, bool paper, bool option = false);
// Alpaca's position_intent for an option order, from its side and the open or close the order service decided (A4,
// item 2): empty for a stock, or for an option with none decided (such an order is refused at the write).
QString position_intent(const market::OrderRequest& r);

}  // namespace swa::alpaca::trading
