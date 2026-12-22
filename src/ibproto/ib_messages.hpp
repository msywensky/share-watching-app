// SPDX-License-Identifier: Apache-2.0
// swa_ibproto: the messages we use. Layouts are for server version 178 only (decision 0009: observed
// on the wire in the Step 0 capture and cross-read against ib_async 2.1.0, BSD-2-Clause). This slice
// holds the connection-level messages; each later message is added with the phase that needs it.
#pragma once

#include <QList>
#include <QMetaType>
#include <QPair>
#include <QString>
#include <QStringList>

#include <optional>

#include "ibproto/ib_wire.hpp"

namespace ibproto {

// The only server version this client speaks. The handshake offers exactly this range, and a server that
// answers with anything else is refused (fail closed).
inline constexpr int kServerVersion = 178;

namespace msg_out {
inline constexpr int ReqContractData = 9;
inline constexpr int ReqCurrentTime = 49;
inline constexpr int ReqHistoricalData = 20;
inline constexpr int CancelHistoricalData = 25;
inline constexpr int ReqHeadTimestamp = 87;
inline constexpr int CancelHeadTimestamp = 90;
inline constexpr int ReqMatchingSymbols = 81;
inline constexpr int ReqSecDefOptParams = 78;
inline constexpr int ReqMarketRule = 91;
inline constexpr int StartApi = 71;
inline constexpr int ReqMktData = 1;
inline constexpr int CancelMktData = 2;
inline constexpr int ReqMarketDataType = 59;
inline constexpr int PlaceOrder = 3;
inline constexpr int CancelOrder = 4;
inline constexpr int ReqExecutions = 7;
inline constexpr int ReqIds = 8;
inline constexpr int ReqAllOpenOrders = 16;
inline constexpr int ReqCompletedOrders = 99;
inline constexpr int ReqPositions = 61;
inline constexpr int CancelPositions = 64;
inline constexpr int ReqAccountUpdates = 6;
inline constexpr int ReqAccountSummary = 62;
inline constexpr int CancelAccountSummary = 63;
inline constexpr int ReqPnl = 92;
inline constexpr int CancelPnl = 93;
inline constexpr int ReqPnlSingle = 94;
inline constexpr int CancelPnlSingle = 95;
inline constexpr int ReqTickByTickData = 97;
inline constexpr int CancelTickByTickData = 98;
}

namespace msg_in {
inline constexpr int Error = 4;
inline constexpr int NextValidId = 9;
inline constexpr int ManagedAccounts = 15;
inline constexpr int ContractData = 10;
inline constexpr int ContractDataEnd = 52;
inline constexpr int CurrentTime = 49;
inline constexpr int HistoricalData = 17;
inline constexpr int HistoricalDataUpdate = 90;
inline constexpr int HeadTimestamp = 88;
inline constexpr int SymbolSamples = 79;
inline constexpr int SecDefOptParam = 75;
inline constexpr int SecDefOptParamEnd = 76;
inline constexpr int MarketRule = 93;
inline constexpr int TickPrice = 1;
inline constexpr int TickSize = 2;
inline constexpr int TickOptionComputation = 21;
inline constexpr int TickGeneric = 45;
inline constexpr int TickString = 46;
inline constexpr int TickSnapshotEnd = 57;
inline constexpr int MarketDataType = 58;
inline constexpr int TickReqParams = 81;
inline constexpr int TickByTick = 99;
inline constexpr int OrderStatus = 3;
inline constexpr int OpenOrder = 5;
inline constexpr int ExecDetails = 11;
inline constexpr int OpenOrderEnd = 53;
inline constexpr int ExecDetailsEnd = 55;
inline constexpr int CommissionReport = 59;
inline constexpr int CompletedOrder = 101;
inline constexpr int CompletedOrdersEnd = 102;
inline constexpr int Position = 61;
inline constexpr int PositionEnd = 62;
inline constexpr int AccountValue = 6;
inline constexpr int PortfolioValue = 7;
inline constexpr int AccountTime = 8;
inline constexpr int AccountDownloadEnd = 54;
inline constexpr int AccountSummary = 63;
inline constexpr int AccountSummaryEnd = 64;
inline constexpr int Pnl = 94;
inline constexpr int PnlSingle = 95;
}  // namespace msg_in

// startApi: message id, version (2), client id, optional capabilities (empty).
FieldWriter encode_start_api(int client_id, const QString& optional_capabilities = {});

// An `error` frame (id 4). It also carries warnings and informational notices (codes 2100-2169).
struct ErrorMsg {
    int id{-1};  // the request or order id it answers; -1 for connection-level notices
    int code{0};
    QString text;
    QString advanced_reject_json;  // empty unless an order was rejected with details
};

// Each decoder reads after the message id has been consumed. They return false if the layout is wrong;
// the caller then treats the frame as malformed. They never leave unread fields to the caller: the
// connection checks `at_end()` itself.
bool decode_error(FieldReader& r, ErrorMsg& out);
bool decode_next_valid_id(FieldReader& r, int& out_id);
bool decode_managed_accounts(FieldReader& r, QStringList& out_accounts);

// ---------------------------------------------------------------- reference data and history
// Layouts: observed in the Step 0 captures at v178 and cross-read against ib_async 2.1.0. Messages whose
// layout was not seen on the wire say so; they are confirmed when a later phase first uses them.

// The fields that identify a contract in a request or a result.
struct Contract {
    qint64 con_id{0};
    QString symbol;
    QString sec_type;               // STK, OPT, ...
    QString last_trade_or_month;    // "20261211" or "202612"; empty for stocks
    double strike{0};
    QString right;                  // "C", "P" or empty
    QString multiplier;
    QString exchange;               // SMART, ...
    QString primary_exchange;
    QString currency;
    QString local_symbol;
    QString trading_class;
};

struct ContractDetails {
    Contract contract;
    QString market_name;
    double min_tick{0};
    QString order_types;
    QString valid_exchanges;
    int price_magnifier{1};
    qint64 under_con_id{0};
    QString long_name;
    QString contract_month;
    QString industry, category, subcategory;
    QString time_zone_id;
    QString trading_hours;
    QString liquid_hours;
    QString ev_rule;
    double ev_multiplier{0};
    QList<QPair<QString, QString>> sec_ids;
    int agg_group{0};
    QString under_symbol, under_sec_type;
    QString market_rule_ids;        // comma-separated, one per valid exchange
    QString real_expiration_date;
    QString stock_type;
    double min_size{0}, size_increment{0}, suggested_size_increment{0};
    QString last_trade_date, last_trade_time;
    int req_id{0};
};

struct HistoricalBar {
    QString time;       // epoch seconds as text for intraday (formatDate 2), or "yyyyMMdd" for daily bars
    double open{0}, high{0}, low{0}, close{0};
    double volume{0};   // -1 where the source has none
    double wap{0};      // -1 where the source has none
    int count{0};       // -1 where the source has none
};

struct HistoricalData {
    int req_id{0};
    QString start, end;
    QList<HistoricalBar> bars;
};

struct HistoricalUpdate {   // keepUpToDate stream. Layout from ib_async only: not seen on the wire
    int req_id{0};
    HistoricalBar bar;
};

struct HeadTimestamp {
    int req_id{0};
    QString time;       // epoch seconds as text when asked with formatDate 2
};

struct SymbolMatch {
    Contract contract;  // con_id, symbol, sec_type, primary_exchange, currency
    QStringList derivative_sec_types;
    QString description, issuer_id;
};
struct SymbolSamples {
    int req_id{0};
    QList<SymbolMatch> matches;
};

struct OptionParams {       // one message per exchange
    int req_id{0};
    QString exchange;
    qint64 underlying_con_id{0};
    QString trading_class, multiplier;
    QStringList expirations;    // "yyyyMMdd"
    QList<double> strikes;
};

struct PriceIncrement {
    double low_edge{0}, increment{0};
};
struct MarketRule {
    int rule_id{0};
    QList<PriceIncrement> increments;
};

// Appends the 12 fields that identify a contract in a request (conId, symbol, secType, lastTradeDate,
// strike, right, multiplier, exchange, primaryExchange, currency, localSymbol, tradingClass).
void put_contract_fields(FieldWriter& w, const Contract& c);

// Requests. Each returns the frame to pass to Connection::send().
FieldWriter encode_req_contract_data(int req_id, const Contract& c, bool include_expired = false);
FieldWriter encode_req_current_time();
// end_time: "" for now / keepUpToDate, otherwise UTC "yyyyMMdd-HH:mm:ss" (plan, Phase 5).
FieldWriter encode_req_historical_data(int req_id, const Contract& c, const QString& end_time,
                                       const QString& duration, const QString& bar_size,
                                       const QString& what_to_show, bool use_rth, int format_date,
                                       bool keep_up_to_date);
FieldWriter encode_cancel_historical_data(int req_id);
FieldWriter encode_req_head_timestamp(int req_id, const Contract& c, const QString& what_to_show, bool use_rth,
                                      int format_date);
FieldWriter encode_cancel_head_timestamp(int req_id);
FieldWriter encode_req_matching_symbols(int req_id, const QString& pattern);
FieldWriter encode_req_sec_def_opt_params(int req_id, const QString& underlying_symbol,
                                          const QString& fut_fop_exchange, const QString& underlying_sec_type,
                                          qint64 underlying_con_id);
FieldWriter encode_req_market_rule(int market_rule_id);

// Decoders (after the message id).
bool decode_contract_data(FieldReader& r, ContractDetails& out);
bool decode_contract_data_end(FieldReader& r, int& req_id);
bool decode_current_time(FieldReader& r, qint64& epoch_seconds);
bool decode_historical_data(FieldReader& r, HistoricalData& out);
bool decode_historical_update(FieldReader& r, HistoricalUpdate& out);
bool decode_head_timestamp(FieldReader& r, HeadTimestamp& out);
bool decode_symbol_samples(FieldReader& r, SymbolSamples& out);
bool decode_sec_def_opt_param(FieldReader& r, OptionParams& out);
bool decode_sec_def_opt_param_end(FieldReader& r, int& req_id);
bool decode_market_rule(FieldReader& r, MarketRule& out);

// ---------------------------------------------------------------- market data
// Observed at v178 on a paper account that has delayed data only for the API (tickPrice, tickSize,
// tickString, tickGeneric, tickOptionComputation, marketDataType, tickReqParams). tickSnapshotEnd and
// tickByTick were not seen on the wire (the account has no tick-by-tick entitlement): their layouts come
// from ib_async only and are confirmed when Phase 5 first uses them. Tick type numbers are not defined
// here: they come from IB's public tick-type table when the adapter needs them.

struct TickPrice {
    int req_id{0};
    int tick_type{0};
    double price{0};
    double size{0};
    int attrib_mask{0};
};
struct TickSize {
    int req_id{0};
    int tick_type{0};
    double size{0};
};
struct TickGeneric {
    int req_id{0};
    int tick_type{0};
    double value{0};
};
struct TickString {
    int req_id{0};
    int tick_type{0};
    QString value;
};
// Option greeks. The server sends -1 or -2 for a value it has not computed (seen on the wire: implied
// volatility -1; delta, gamma, vega and theta -2; option price and underlying price -1). A real put delta
// can be -1, so each field is checked against its own marker only. A missing value is nullopt.
struct OptionComputation {
    int req_id{0};
    int tick_type{0};
    int attrib{0};
    std::optional<double> implied_vol, delta, opt_price, pv_dividend, gamma, vega, theta, und_price;
};
struct MarketDataType {
    int req_id{0};
    int type{0};  // 1 live, 2 frozen, 3 delayed, 4 delayed frozen
};
struct TickReqParams {
    int req_id{0};
    double min_tick{0};
    QString bbo_exchange;
    int snapshot_permissions{0};
};
struct TickByTick {
    enum class Kind { Last, AllLast, BidAsk, MidPoint };
    int req_id{0};
    Kind kind{Kind::Last};
    qint64 time{0};  // epoch seconds
    double price{0}, size{0};          // Last and AllLast
    int attrib_mask{0};                // all kinds
    QString exchange, special_conditions;
    double bid{0}, ask{0}, bid_size{0}, ask_size{0};  // BidAsk
    double mid{0};                     // MidPoint
};

// tick_list: comma-separated generic tick ids ("233,236"); empty for the default set.
FieldWriter encode_req_mkt_data(int req_id, const Contract& c, const QString& tick_list, bool snapshot);
FieldWriter encode_cancel_mkt_data(int req_id);
FieldWriter encode_req_market_data_type(int type);
// tick_type: "Last", "AllLast", "BidAsk" or "MidPoint".
FieldWriter encode_req_tick_by_tick(int req_id, const Contract& c, const QString& tick_type, int number_of_ticks,
                                    bool ignore_size);
FieldWriter encode_cancel_tick_by_tick(int req_id);

bool decode_tick_price(FieldReader& r, TickPrice& out);
bool decode_tick_size(FieldReader& r, TickSize& out);
bool decode_tick_generic(FieldReader& r, TickGeneric& out);
bool decode_tick_string(FieldReader& r, TickString& out);
bool decode_tick_option_computation(FieldReader& r, OptionComputation& out);
bool decode_tick_snapshot_end(FieldReader& r, int& req_id);
bool decode_market_data_type(FieldReader& r, MarketDataType& out);
bool decode_tick_req_params(FieldReader& r, TickReqParams& out);
bool decode_tick_by_tick(FieldReader& r, TickByTick& out);

// ---------------------------------------------------------------- account, positions and P&L
// Observed at v178 on a paper account with no positions: updateAccountValue, updateAccountTime,
// accountDownloadEnd, accountSummary(+End), positionEnd. Not seen on the wire (no positions, and P&L
// answers did not arrive in the capture): position, updatePortfolio, pnl and pnlSingle. Their layouts come
// from ib_async only and are confirmed when Phase 7 first uses them.

struct AccountValue {   // from reqAccountUpdates
    QString key, value, currency, account;
};
struct AccountSummaryRow {
    int req_id{0};
    QString account, tag, value, currency;
};
struct Position {
    QString account;
    Contract contract;  // con_id, symbol, sec_type, last_trade_or_month, strike, right, multiplier, exchange,
                        // currency, local_symbol, trading_class
    double quantity{0}; // signed; may be fractional
    double avg_cost{0};
};
struct PortfolioItem {  // from reqAccountUpdates
    Contract contract;  // con_id, symbol, sec_type, last_trade_or_month, strike, right, multiplier,
                        // primary_exchange, currency, local_symbol, trading_class
    double quantity{0}, market_price{0}, market_value{0}, average_cost{0};
    double unrealized_pnl{0}, realized_pnl{0};
    QString account;
};
struct Pnl {
    int req_id{0};
    std::optional<double> daily, unrealized, realized;  // unset sentinels read as nullopt
};
struct PnlSingle {
    int req_id{0};
    double position{0};
    std::optional<double> daily, unrealized, realized;
    double value{0};
};

FieldWriter encode_req_positions();
FieldWriter encode_cancel_positions();
FieldWriter encode_req_account_updates(bool subscribe, const QString& account);
FieldWriter encode_req_account_summary(int req_id, const QString& group, const QString& tags);
FieldWriter encode_cancel_account_summary(int req_id);
FieldWriter encode_req_pnl(int req_id, const QString& account, const QString& model_code = {});
FieldWriter encode_cancel_pnl(int req_id);
FieldWriter encode_req_pnl_single(int req_id, const QString& account, const QString& model_code, qint64 con_id);
FieldWriter encode_cancel_pnl_single(int req_id);

bool decode_account_value(FieldReader& r, AccountValue& out);
bool decode_account_time(FieldReader& r, QString& time);
bool decode_account_download_end(FieldReader& r, QString& account);
bool decode_account_summary(FieldReader& r, AccountSummaryRow& out);
bool decode_account_summary_end(FieldReader& r, int& req_id);
bool decode_position(FieldReader& r, Position& out);
bool decode_position_end(FieldReader& r);  // [62, 1]: only the version
bool decode_portfolio_value(FieldReader& r, PortfolioItem& out);
bool decode_pnl(FieldReader& r, Pnl& out);
bool decode_pnl_single(FieldReader& r, PnlSingle& out);

// ---------------------------------------------------------------- orders and executions
// placeOrder (out 3, 114 fields for a plain single-leg order) and openOrder (in 5, 135 fields) were
// observed on the wire at v178 with a `whatIf` preview (no order placed). orderStatus, completedOrder,
// execDetails and commissionReport were not seen (no orders on the paper account): their layouts come from
// ib_async only. execDetails and commissionReport are confirmed in Phase 7 (fills from TWS, the portfolio's
// [.ib-live] check), orderStatus and completedOrder in Phase 8 with the first paper orders. Single-leg orders only: no combo
// legs, algos, scale or hedge fields are ever sent. Price conditions are (bracket B9).

// An order condition on a contract's price (bracket B9: an option exit that waits for its underlying). The layout is
// ib_async 2.1.0's (order.py PriceCondition; client.py placeOrder; decoder.py openOrder and completedOrder): the type
// (1), the conjunction, isMore, price, conId, exchange, triggerMethod. Confirmed on paper by the B9 spike
// ("a real paper TWS takes an option bracket whose exits wait for the underlying's price").
struct PriceCondition {
    bool is_more{true};     // met at or above `price` (true), at or below it (false)
    double price{0};
    qint64 con_id{0};       // the contract whose price is watched
    QString exchange;       // where its price is watched
    int trigger_method{0};  // what counts as the price: 0 IB's default; the others in IB's order-condition documentation
    bool or_next{false};    // joined to the next condition with "or" ("o") rather than "and" ("a")

    bool operator==(const PriceCondition&) const = default;
};

// What we choose when placing an order. Everything else is sent as the server's default.
struct OrderParams {
    QString action;                      // "BUY" or "SELL"
    double quantity{0};
    QString order_type;                  // "LMT" or "MKT"
    std::optional<double> lmt_price;
    std::optional<double> aux_price;
    QString tif;                         // "DAY", "GTC", ...
    QString account;
    QString order_ref;
    QString oca_group;
    int oca_type{0};                     // 0: none; 1 cancel, 2 reduce with overfill protection, 3 reduce without
    QString good_till_date;
    int parent_id{0};
    bool transmit{true};
    bool outside_rth{false};
    // The order waits at IB until its conditions are met, then is sent (or, with conditions_cancel_order, cancelled).
    QList<PriceCondition> conditions;
    bool conditions_ignore_rth{false};    // the conditions are also judged outside regular trading hours
    bool conditions_cancel_order{false};  // a met condition cancels the order instead of sending it
};

// A single-leg order only. Returns nothing for a combo (BAG) contract.
std::optional<FieldWriter> encode_place_order(int order_id, const Contract& c, const OrderParams& o, bool what_if);
FieldWriter encode_cancel_order(int order_id);
FieldWriter encode_req_ids();
FieldWriter encode_req_all_open_orders();
FieldWriter encode_req_completed_orders(bool api_only);
struct ExecutionFilter {
    int client_id{0};
    QString account, time, symbol, sec_type, exchange, side;
};
FieldWriter encode_req_executions(int req_id, const ExecutionFilter& f);

struct OrderState {
    QString status;
    std::optional<double> init_margin_before, maint_margin_before, equity_with_loan_before;
    std::optional<double> init_margin_change, maint_margin_change, equity_with_loan_change;
    std::optional<double> init_margin_after, maint_margin_after, equity_with_loan_after;
    std::optional<double> commission, min_commission, max_commission;
    QString commission_currency, warning_text;
    QString completed_time, completed_status;  // completed orders only
};

struct OrderInfo {
    int order_id{0};  // 0 for a completed order
    Contract contract;  // primary_exchange is not sent in these messages
    QString action;
    double quantity{0};
    QString order_type;
    std::optional<double> lmt_price, aux_price;
    QString tif, oca_group, account, open_close;
    QString order_ref;
    int client_id{0};
    qint64 perm_id{0};
    bool outside_rth{false}, hidden{false}, all_or_none{false};
    QString good_after_time, good_till_date;
    int parent_id{0};
    int oca_type{0};        // as IB holds it: 1 cancel, 2 reduce with overfill protection, 3 reduce without
    int trigger_method{0};  // what a stop triggers on, as IB holds it: 0 IB's default (QB1 records what that is for options)
    bool what_if{false};
    double filled_quantity{0};  // completed orders only
    // Conditions. Price conditions are read in full. A condition of any other kind (time, margin, ...: set in TWS) sets
    // `conditions_unread`: the rest of the frame is skipped (the fields above stay valid; price_conditions may hold only
    // those before it), and the caller must not modify the order.
    bool has_conditions{false};
    QList<PriceCondition> price_conditions;
    bool conditions_unread{false};
    bool conditions_ignore_rth{false}, conditions_cancel_order{false};
};

struct OpenOrder {
    OrderInfo order;
    OrderState state;
};

struct OrderStatus {
    int order_id{0};
    QString status;
    double filled{0}, remaining{0}, avg_fill_price{0};
    qint64 perm_id{0};
    int parent_id{0};
    double last_fill_price{0};
    int client_id{0};
    QString why_held;
    double mkt_cap_price{0};
};

struct Execution {
    int req_id{0};
    int order_id{0};
    Contract contract;
    QString exec_id, time, account, exchange, side;
    double shares{0}, price{0};
    qint64 perm_id{0};
    int client_id{0};
    int liquidation{0};
    double cum_qty{0}, avg_price{0};
    QString order_ref, ev_rule, model_code;
    double ev_multiplier{0};
    int last_liquidity{0};
    QString pending_price_revision;
};

struct CommissionReport {
    QString exec_id;
    double commission{0};
    QString currency;
    std::optional<double> realized_pnl;
    std::optional<double> yield;
    int yield_redemption_date{0};
};

bool decode_open_order(FieldReader& r, OpenOrder& out);
bool decode_completed_order(FieldReader& r, OpenOrder& out);
bool decode_order_status(FieldReader& r, OrderStatus& out);
bool decode_open_order_end(FieldReader& r);
bool decode_completed_orders_end(FieldReader& r);
bool decode_exec_details(FieldReader& r, Execution& out);
bool decode_exec_details_end(FieldReader& r, int& req_id);
bool decode_commission_report(FieldReader& r, CommissionReport& out);

}  // namespace ibproto

Q_DECLARE_METATYPE(ibproto::ErrorMsg)
