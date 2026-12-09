// SPDX-License-Identifier: Apache-2.0
// swa_ibproto: account, position and P&L messages (see ib_messages.hpp for provenance).
#include "ibproto/ib_messages.hpp"

namespace ibproto {

FieldWriter encode_req_positions() {
    FieldWriter w;
    w.put_int(msg_out::ReqPositions).put_int(1);
    return w;
}

FieldWriter encode_cancel_positions() {
    FieldWriter w;
    w.put_int(msg_out::CancelPositions).put_int(1);
    return w;
}

FieldWriter encode_req_account_updates(bool subscribe, const QString& account) {
    FieldWriter w;
    w.put_int(msg_out::ReqAccountUpdates).put_int(2).put_bool(subscribe).put_str(account);
    return w;
}

FieldWriter encode_req_account_summary(int req_id, const QString& group, const QString& tags) {
    FieldWriter w;
    w.put_int(msg_out::ReqAccountSummary).put_int(1).put_int(req_id).put_str(group).put_str(tags);
    return w;
}

FieldWriter encode_cancel_account_summary(int req_id) {
    FieldWriter w;
    w.put_int(msg_out::CancelAccountSummary).put_int(1).put_int(req_id);
    return w;
}

FieldWriter encode_req_pnl(int req_id, const QString& account, const QString& model_code) {
    FieldWriter w;
    w.put_int(msg_out::ReqPnl).put_int(req_id).put_str(account).put_str(model_code);
    return w;
}

FieldWriter encode_cancel_pnl(int req_id) {
    FieldWriter w;
    w.put_int(msg_out::CancelPnl).put_int(req_id);
    return w;
}

FieldWriter encode_req_pnl_single(int req_id, const QString& account, const QString& model_code, qint64 con_id) {
    FieldWriter w;
    w.put_int(msg_out::ReqPnlSingle).put_int(req_id).put_str(account).put_str(model_code).put_i64(con_id);
    return w;
}

FieldWriter encode_cancel_pnl_single(int req_id) {
    FieldWriter w;
    w.put_int(msg_out::CancelPnlSingle).put_int(req_id);
    return w;
}

bool decode_account_value(FieldReader& r, AccountValue& out) {
    r.i32();  // message version (2)
    out.key = r.text();
    out.value = r.text();
    out.currency = r.text();
    out.account = r.text();
    return !r.failed();
}

bool decode_account_time(FieldReader& r, QString& time) {
    r.i32();  // message version (1)
    time = r.text();
    return !r.failed();
}

bool decode_account_download_end(FieldReader& r, QString& account) {
    r.i32();  // message version (1)
    account = r.text();
    return !r.failed();
}

bool decode_account_summary(FieldReader& r, AccountSummaryRow& out) {
    r.i32();  // message version (1)
    out.req_id = r.i32();
    out.account = r.text();
    out.tag = r.text();
    out.value = r.text();
    out.currency = r.text();
    return !r.failed();
}

bool decode_account_summary_end(FieldReader& r, int& req_id) {
    r.i32();  // message version (1)
    req_id = r.i32();
    return !r.failed();
}

bool decode_position(FieldReader& r, Position& out) {
    r.i32();  // message version
    out.account = r.text();
    Contract& c = out.contract;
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
    out.quantity = r.f64();
    out.avg_cost = r.f64();
    return !r.failed();
}

bool decode_position_end(FieldReader& r) {
    r.i32();  // message version (1)
    return !r.failed();
}

bool decode_portfolio_value(FieldReader& r, PortfolioItem& out) {
    r.i32();  // message version
    Contract& c = out.contract;
    c.con_id = r.i64();
    c.symbol = r.text();
    c.sec_type = r.text();
    c.last_trade_or_month = r.text();
    c.strike = r.f64();
    c.right = r.text();
    c.multiplier = r.text();
    c.primary_exchange = r.text();
    c.currency = r.text();
    c.local_symbol = r.text();
    c.trading_class = r.text();
    out.quantity = r.f64();
    out.market_price = r.f64();
    out.market_value = r.f64();
    out.average_cost = r.f64();
    out.unrealized_pnl = r.f64();
    out.realized_pnl = r.f64();
    out.account = r.text();
    return !r.failed();
}

bool decode_pnl(FieldReader& r, Pnl& out) {
    out.req_id = r.i32();
    out.daily = r.f64_opt();
    out.unrealized = r.f64_opt();
    out.realized = r.f64_opt();
    return !r.failed();
}

bool decode_pnl_single(FieldReader& r, PnlSingle& out) {
    out.req_id = r.i32();
    out.position = r.f64();
    out.daily = r.f64_opt();
    out.unrealized = r.f64_opt();
    out.realized = r.f64_opt();
    out.value = r.f64();
    return !r.failed();
}

}  // namespace ibproto
