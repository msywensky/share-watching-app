// SPDX-License-Identifier: Apache-2.0
// swa_ibproto: order and execution messages (see ib_messages.hpp for provenance and what was seen on the
// wire). Decoders consume every field of a frame so that the connection can fail closed on a layout it
// does not know. The one exception is an order with a condition of a kind we don't know: see
// OrderInfo::conditions_unread.
#include "ibproto/ib_messages.hpp"

namespace ibproto {

namespace {

constexpr int kMaxCount = 10000;  // legs, parameters: a count beyond this is a corrupt frame

void skip(FieldReader& r, int n) {
    for (int i = 0; i < n; ++i) r.raw();
}

// "The server has nothing here": the unset marker, or an empty field.
bool is_set_double(const std::optional<double>& v) {
    return v.has_value() && *v > 0;
}

// The fields shared by openOrder and completedOrder after the delta-neutral order type: combo legs,
// order legs and routing parameters. Returns false on a corrupt count.
bool skip_combo_sections(FieldReader& r) {
    const int n_legs = r.i32();
    if (r.failed() || n_legs < 0 || n_legs > kMaxCount) return false;
    skip(r, 8 * n_legs);  // conId, ratio, action, exchange, openClose, shortSaleSlot, designatedLocation, exemptCode
    const int n_order_legs = r.i32();
    if (r.failed() || n_order_legs < 0 || n_order_legs > kMaxCount) return false;
    skip(r, n_order_legs);  // price
    const int n_params = r.i32();
    if (r.failed() || n_params < 0 || n_params > kMaxCount) return false;
    skip(r, 2 * n_params);  // tag, value
    return true;
}

// scale: initLevelSize, subsLevelSize, priceIncrement, then seven more when the increment is set.
void skip_scale(FieldReader& r) {
    r.raw();
    r.raw();
    const auto increment = r.f64_opt();
    if (is_set_double(increment)) skip(r, 7);
}

bool skip_hedge(FieldReader& r) {
    const QString hedge_type = r.text();
    if (!hedge_type.isEmpty()) r.raw();  // hedgeParam
    return !r.failed();
}

bool skip_algo(FieldReader& r) {
    const QString strategy = r.text();
    if (!strategy.isEmpty()) {
        const int n = r.i32();
        if (r.failed() || n < 0 || n > kMaxCount) return false;
        skip(r, 2 * n);
    }
    return !r.failed();
}

void read_order_state_margins(FieldReader& r, OrderState& st) {
    st.status = r.text();
    st.init_margin_before = r.f64_opt();
    st.maint_margin_before = r.f64_opt();
    st.equity_with_loan_before = r.f64_opt();
    st.init_margin_change = r.f64_opt();
    st.maint_margin_change = r.f64_opt();
    st.equity_with_loan_change = r.f64_opt();
    st.init_margin_after = r.f64_opt();
    st.maint_margin_after = r.f64_opt();
    st.equity_with_loan_after = r.f64_opt();
    st.commission = r.f64_opt();
    st.min_commission = r.f64_opt();
    st.max_commission = r.f64_opt();
    st.commission_currency = r.text();
    st.warning_text = r.text();
}

// The conditions section of openOrder and completedOrder (ib_async 2.1.0, decoder.py; the layouts in order.py): the
// count, then each condition as its type and that type's fields, then conditionsIgnoreRth and conditionsCancelOrder (only
// when there are conditions). Only price conditions are read: their layout is confirmed on paper (bracket B9). Any other
// kind sets conditions_unread and skips the rest of the frame, as every condition did before B9; the caller then stops
// reading. Returns false on a corrupt frame.
bool read_conditions(FieldReader& r, OrderInfo& o) {
    const int n = r.i32();
    if (r.failed() || n < 0 || n > kMaxCount) return false;
    if (n == 0) return true;
    o.has_conditions = true;
    for (int i = 0; i < n; ++i) {
        const int type = r.i32();
        if (r.failed()) return false;
        if (type != 1) {
            o.conditions_unread = true;
            r.skip_rest();
            return true;
        }
        PriceCondition c;  // conjunction, isMore, price, conId, exchange, triggerMethod
        c.or_next = r.text() == QStringLiteral("o");
        c.is_more = r.boolean();
        c.price = r.f64();
        c.con_id = r.i64();
        c.exchange = r.text();
        c.trigger_method = r.i32();
        if (r.failed()) return false;
        o.price_conditions.push_back(c);
    }
    o.conditions_ignore_rth = r.boolean();
    o.conditions_cancel_order = r.boolean();
    return !r.failed();
}

void read_contract_11(FieldReader& r, Contract& c) {
    c.con_id = r.i64();
    c.symbol = r.text();
    c.sec_type = r.text();
    c.last_trade_or_month = r.text();
    c.strike = r.f64();
    c.right = r.text();
    c.multiplier = r.text();
    c.exchange = r.text();
    c.currency = r.text();
    c.local_symbol = r.text();
    c.trading_class = r.text();
}

}  // namespace

// ---- requests

std::optional<FieldWriter> encode_place_order(int order_id, const Contract& c, const OrderParams& o, bool what_if) {
    if (c.sec_type == QStringLiteral("BAG")) return std::nullopt;
    FieldWriter w;
    w.put_int(msg_out::PlaceOrder).put_int(order_id);
    put_contract_fields(w, c);
    w.put_empty().put_empty();  // secIdType, secId
    w.put_str(o.action).put_decimal(o.quantity).put_str(o.order_type);
    w.put_double_or_unset(o.lmt_price.value_or(kUnsetDouble));
    w.put_double_or_unset(o.aux_price.value_or(kUnsetDouble));
    w.put_str(o.tif).put_str(o.oca_group).put_str(o.account);
    w.put_str(QStringLiteral("O"));  // openClose: the server's default for a non-combo order
    w.put_int(0);                    // origin: customer
    w.put_str(o.order_ref).put_bool(o.transmit).put_int(o.parent_id);
    w.put_bool(false)  // blockOrder
        .put_bool(false)  // sweepToFill
        .put_int(0)       // displaySize
        .put_int(0)       // triggerMethod
        .put_bool(o.outside_rth)
        .put_bool(false);  // hidden
    w.put_empty();         // deprecated shares allocation
    w.put_double(0.0);     // discretionaryAmt
    w.put_empty().put_str(o.good_till_date);  // goodAfterTime, goodTillDate
    w.put_empty().put_empty().put_empty();    // faGroup, faMethod, faPercentage
    w.put_empty();                            // modelCode
    w.put_int(0).put_empty().put_int(-1);     // shortSaleSlot, designatedLocation, exemptCode
    w.put_int(o.oca_type).put_empty().put_empty();  // ocaType, rule80A, settlingFirm
    w.put_bool(false);                        // allOrNone
    w.put_empty().put_empty();                // minQty, percentOffset
    w.put_bool(false).put_bool(false);        // eTradeOnly, firmQuoteOnly
    w.put_empty();                            // nbboPriceCap
    w.put_int(0);                             // auctionStrategy
    w.put_empty().put_empty().put_empty().put_empty().put_empty();  // startingPrice, stockRefPrice, delta, stockRange*
    w.put_bool(false);                        // overridePercentageConstraints
    w.put_empty().put_empty();                // volatility, volatilityType
    w.put_empty().put_empty();                // deltaNeutralOrderType, deltaNeutralAuxPrice
    w.put_bool(false).put_empty();            // continuousUpdate, referencePriceType
    w.put_empty().put_empty();                // trailStopPrice, trailingPercent
    w.put_empty().put_empty().put_empty();    // scaleInitLevelSize, scaleSubsLevelSize, scalePriceIncrement
    w.put_empty().put_empty().put_empty();    // scaleTable, activeStartTime, activeStopTime
    w.put_empty();                            // hedgeType
    w.put_bool(false);                        // optOutSmartRouting
    w.put_empty().put_empty();                // clearingAccount, clearingIntent
    w.put_bool(false);                        // notHeld
    w.put_bool(false);                        // delta-neutral contract present
    w.put_empty().put_empty();                // algoStrategy, algoId
    w.put_bool(what_if);
    w.put_empty();                            // orderMiscOptions
    w.put_bool(false).put_bool(false).put_bool(false);  // solicited, randomizeSize, randomizePrice
    // Conditions (ib_async 2.1.0, client.py placeOrder): the count; each condition as its type and fields; then, only when
    // there are any, conditionsIgnoreRth and conditionsCancelOrder.
    w.put_int(int(o.conditions.size()));
    for (const PriceCondition& c : o.conditions) {
        w.put_int(1)  // a price condition
            .put_str(c.or_next ? QStringLiteral("o") : QStringLiteral("a"))
            .put_bool(c.is_more)
            .put_double(c.price)
            .put_i64(c.con_id)
            .put_str(c.exchange)
            .put_int(c.trigger_method);
    }
    if (!o.conditions.isEmpty()) w.put_bool(o.conditions_ignore_rth).put_bool(o.conditions_cancel_order);
    w.put_empty().put_empty().put_empty().put_empty().put_empty().put_empty();  // adjusted order fields
    w.put_int(0);                             // adjustableTrailingUnit
    w.put_empty();                            // extOperator
    w.put_empty().put_empty();                // softDollarTier name, value
    w.put_empty();                            // cashQty
    w.put_empty().put_empty().put_empty().put_empty();  // mifid2 fields
    w.put_bool(false).put_bool(false).put_bool(false).put_bool(false);  // dontUseAutoPriceForHedge ... usePriceMgmtAlgo
    w.put_empty().put_empty();                // duration, postToAts
    w.put_bool(false);                        // autoCancelParent
    w.put_empty().put_empty();                // advancedErrorOverride, manualOrderTime
    return w;
}

FieldWriter encode_cancel_order(int order_id) {
    FieldWriter w;
    w.put_int(msg_out::CancelOrder).put_int(1).put_int(order_id).put_empty();  // manualCancelOrderTime
    return w;
}

FieldWriter encode_req_ids() {
    FieldWriter w;
    w.put_int(msg_out::ReqIds).put_int(1).put_int(1);
    return w;
}

FieldWriter encode_req_all_open_orders() {
    FieldWriter w;
    w.put_int(msg_out::ReqAllOpenOrders).put_int(1);
    return w;
}

FieldWriter encode_req_completed_orders(bool api_only) {
    FieldWriter w;
    w.put_int(msg_out::ReqCompletedOrders).put_bool(api_only);
    return w;
}

FieldWriter encode_req_executions(int req_id, const ExecutionFilter& f) {
    FieldWriter w;
    w.put_int(msg_out::ReqExecutions)
        .put_int(3)
        .put_int(req_id)
        .put_int(f.client_id)
        .put_str(f.account)
        .put_str(f.time)
        .put_str(f.symbol)
        .put_str(f.sec_type)
        .put_str(f.exchange)
        .put_str(f.side);
    return w;
}

// ---- decoders

bool decode_open_order(FieldReader& r, OpenOrder& out) {
    OpenOrder oo;
    OrderInfo& o = oo.order;
    o.order_id = r.i32();
    read_contract_11(r, o.contract);
    o.action = r.text();
    o.quantity = r.f64();
    o.order_type = r.text();
    o.lmt_price = r.f64_opt();
    o.aux_price = r.f64_opt();
    o.tif = r.text();
    o.oca_group = r.text();
    o.account = r.text();
    o.open_close = r.text();
    r.i32();  // origin
    o.order_ref = r.text();
    o.client_id = r.i32();
    o.perm_id = r.i64();
    o.outside_rth = r.boolean();
    o.hidden = r.boolean();
    r.raw();  // discretionaryAmt
    o.good_after_time = r.text();
    r.raw();  // shares allocation (deprecated; carries a description string)
    skip(r, 3);  // faGroup, faMethod, faPercentage
    skip(r, 1);  // modelCode
    o.good_till_date = r.text();
    skip(r, 3);  // rule80A, percentOffset, settlingFirm
    skip(r, 3);  // shortSaleSlot, designatedLocation, exemptCode
    skip(r, 6);  // auctionStrategy, startingPrice, stockRefPrice, delta, stockRangeLower, stockRangeUpper
    r.raw();     // displaySize
    r.raw();     // blockOrder
    r.raw();     // sweepToFill
    o.all_or_none = r.boolean();
    skip(r, 1);  // minQty
    o.oca_type = r.i32();
    skip(r, 2);  // eTradeOnly, firmQuoteOnly
    skip(r, 1);  // nbboPriceCap
    o.parent_id = r.i32();
    o.trigger_method = r.i32();
    skip(r, 2);  // volatility, volatilityType
    const QString dn_type = r.text();
    r.raw();  // deltaNeutralAuxPrice
    // The server sends the literal "None" here for an ordinary order, followed by the eight delta-neutral
    // fields: any non-empty type means they are present.
    if (!dn_type.isEmpty()) skip(r, 8);
    skip(r, 6);  // continuousUpdate, referencePriceType, trailStopPrice, trailingPercent, basisPoints, basisPointsType
    r.raw();     // comboLegsDescrip
    if (!skip_combo_sections(r)) return false;
    skip_scale(r);
    if (!skip_hedge(r)) return false;
    skip(r, 4);  // optOutSmartRouting, clearingAccount, clearingIntent, notHeld
    const bool dnc_present = r.boolean();
    if (dnc_present) skip(r, 3);
    if (r.failed() || !skip_algo(r)) return false;
    r.raw();  // solicited
    o.what_if = r.boolean();
    read_order_state_margins(r, oo.state);
    skip(r, 2);  // randomizeSize, randomizePrice
    if (o.order_type == QStringLiteral("PEG BENCH") || o.order_type == QStringLiteral("PEGBENCH")) skip(r, 5);
    if (!read_conditions(r, o)) return false;
    if (o.conditions_unread) {
        // the rest is skipped: nothing we need follows the conditions
    } else {
        // adjustedOrderType, triggerPrice, trailStopPrice, lmtPriceOffset, adjustedStopPrice,
        // adjustedStopLimitPrice, adjustedTrailingAmount, adjustableTrailingUnit,
        // softDollarTier (name, value, displayName), cashQty, dontUseAutoPriceForHedge, isOmsContainer,
        // discretionaryUpToLimitPrice, usePriceMgmtAlgo, duration, postToAts, autoCancelParent,
        // minTradeQty, minCompeteSize, competeAgainstBestOffset, midOffsetAtWhole, midOffsetAtHalf
        skip(r, 24);
    }
    if (r.failed()) return false;
    out = std::move(oo);
    return true;
}

bool decode_completed_order(FieldReader& r, OpenOrder& out) {
    OpenOrder oo;
    OrderInfo& o = oo.order;
    read_contract_11(r, o.contract);
    o.action = r.text();
    o.quantity = r.f64();
    o.order_type = r.text();
    o.lmt_price = r.f64_opt();
    o.aux_price = r.f64_opt();
    o.tif = r.text();
    o.oca_group = r.text();
    o.account = r.text();
    o.open_close = r.text();
    r.i32();  // origin
    o.order_ref = r.text();
    o.perm_id = r.i64();
    o.outside_rth = r.boolean();
    o.hidden = r.boolean();
    r.raw();  // discretionaryAmt
    o.good_after_time = r.text();
    skip(r, 3);  // faGroup, faMethod, faPercentage
    skip(r, 1);  // modelCode
    o.good_till_date = r.text();
    skip(r, 3);  // rule80A, percentOffset, settlingFirm
    skip(r, 3);  // shortSaleSlot, designatedLocation, exemptCode
    skip(r, 5);  // startingPrice, stockRefPrice, delta, stockRangeLower, stockRangeUpper
    r.raw();     // displaySize
    r.raw();     // sweepToFill
    o.all_or_none = r.boolean();
    skip(r, 1);  // minQty
    o.oca_type = r.i32();
    o.trigger_method = r.i32();
    skip(r, 2);  // volatility, volatilityType
    const QString dn_type = r.text();
    r.raw();  // deltaNeutralAuxPrice
    if (!dn_type.isEmpty()) skip(r, 4);
    skip(r, 4);  // continuousUpdate, referencePriceType, trailStopPrice, trailingPercent
    r.raw();     // comboLegsDescrip
    if (!skip_combo_sections(r)) return false;
    skip_scale(r);
    if (!skip_hedge(r)) return false;
    skip(r, 2);  // clearingAccount, clearingIntent
    r.raw();     // notHeld
    const bool dnc_present = r.boolean();
    if (dnc_present) skip(r, 3);
    if (r.failed() || !skip_algo(r)) return false;
    r.raw();  // solicited
    oo.state.status = r.text();
    skip(r, 2);  // randomizeSize, randomizePrice
    if (o.order_type == QStringLiteral("PEG BENCH") || o.order_type == QStringLiteral("PEGBENCH")) skip(r, 5);
    if (!read_conditions(r, o)) return false;
    if (o.conditions_unread) {
        // the rest is skipped: the fill quantity and completion time are lost with it
    } else {
        skip(r, 2);  // trailStopPrice, lmtPriceOffset
        r.raw();     // cashQty
        skip(r, 2);  // dontUseAutoPriceForHedge, isOmsContainer
        r.raw();     // autoCancelDate
        o.filled_quantity = r.f64();
        skip(r, 1);  // refFuturesConId
        skip(r, 1);  // autoCancelParent
        skip(r, 3);  // shareholder, imbalanceOnly, routeMarketableToBbo
        skip(r, 1);  // parentPermId
        oo.state.completed_time = r.text();
        oo.state.completed_status = r.text();
        skip(r, 5);  // minTradeQty, minCompeteSize, competeAgainstBestOffset, midOffsetAtWhole, midOffsetAtHalf
    }
    if (r.failed()) return false;
    out = std::move(oo);
    return true;
}

bool decode_order_status(FieldReader& r, OrderStatus& out) {
    out.order_id = r.i32();
    out.status = r.text();
    out.filled = r.f64();
    out.remaining = r.f64();
    out.avg_fill_price = r.f64();
    out.perm_id = r.i64();
    out.parent_id = r.i32();
    out.last_fill_price = r.f64();
    out.client_id = r.i32();
    out.why_held = r.text();
    out.mkt_cap_price = r.f64();
    return !r.failed();
}

bool decode_open_order_end(FieldReader& r) {
    r.i32();  // message version (1)
    return !r.failed();
}

bool decode_completed_orders_end(FieldReader&) {
    return true;  // no fields
}

bool decode_exec_details(FieldReader& r, Execution& out) {
    Execution e;
    e.req_id = r.i32();
    e.order_id = r.i32();
    read_contract_11(r, e.contract);
    e.exec_id = r.text();
    e.time = r.text();
    e.account = r.text();
    e.exchange = r.text();
    e.side = r.text();
    e.shares = r.f64();
    e.price = r.f64();
    e.perm_id = r.i64();
    e.client_id = r.i32();
    e.liquidation = r.i32();
    e.cum_qty = r.f64();
    e.avg_price = r.f64();
    e.order_ref = r.text();
    e.ev_rule = r.text();
    e.ev_multiplier = r.f64();
    e.model_code = r.text();
    e.last_liquidity = r.i32();
    e.pending_price_revision = r.text();
    if (r.failed()) return false;
    out = std::move(e);
    return true;
}

bool decode_exec_details_end(FieldReader& r, int& req_id) {
    r.i32();  // message version (1)
    req_id = r.i32();
    return !r.failed();
}

bool decode_commission_report(FieldReader& r, CommissionReport& out) {
    r.i32();  // message version (1)
    out.exec_id = r.text();
    out.commission = r.f64();
    out.currency = r.text();
    out.realized_pnl = r.f64_opt();
    out.yield = r.f64_opt();
    out.yield_redemption_date = r.i32();
    return !r.failed();
}

}  // namespace ibproto
