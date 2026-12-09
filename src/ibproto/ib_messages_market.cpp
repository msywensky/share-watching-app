// SPDX-License-Identifier: Apache-2.0
// swa_ibproto: market-data messages (see ib_messages.hpp for provenance and what was seen on the wire).
#include "ibproto/ib_messages.hpp"

namespace ibproto {

namespace {

// A greeks field is missing when it carries the marker the server uses for "not computed".
std::optional<double> unless(double v, double marker) {
    return v == marker ? std::nullopt : std::optional<double>(v);
}

}  // namespace

FieldWriter encode_req_mkt_data(int req_id, const Contract& c, const QString& tick_list, bool snapshot) {
    FieldWriter w;
    w.put_int(msg_out::ReqMktData).put_int(11).put_int(req_id);
    put_contract_fields(w, c);
    w.put_bool(false)  // no delta-neutral contract
        .put_str(tick_list)
        .put_bool(snapshot)
        .put_bool(false)  // regulatory snapshot
        .put_empty();     // market data options
    return w;
}

FieldWriter encode_cancel_mkt_data(int req_id) {
    FieldWriter w;
    w.put_int(msg_out::CancelMktData).put_int(2).put_int(req_id);
    return w;
}

FieldWriter encode_req_market_data_type(int type) {
    FieldWriter w;
    w.put_int(msg_out::ReqMarketDataType).put_int(1).put_int(type);
    return w;
}

FieldWriter encode_req_tick_by_tick(int req_id, const Contract& c, const QString& tick_type, int number_of_ticks,
                                    bool ignore_size) {
    FieldWriter w;
    w.put_int(msg_out::ReqTickByTickData).put_int(req_id);
    put_contract_fields(w, c);
    w.put_str(tick_type).put_int(number_of_ticks).put_bool(ignore_size);
    return w;
}

FieldWriter encode_cancel_tick_by_tick(int req_id) {
    FieldWriter w;
    w.put_int(msg_out::CancelTickByTickData).put_int(req_id);
    return w;
}

bool decode_tick_price(FieldReader& r, TickPrice& out) {
    r.i32();  // message version (6)
    out.req_id = r.i32();
    out.tick_type = r.i32();
    out.price = r.f64();
    out.size = r.f64();
    out.attrib_mask = r.i32();
    return !r.failed();
}

bool decode_tick_size(FieldReader& r, TickSize& out) {
    r.i32();  // message version (6)
    out.req_id = r.i32();
    out.tick_type = r.i32();
    out.size = r.f64();
    return !r.failed();
}

bool decode_tick_generic(FieldReader& r, TickGeneric& out) {
    r.i32();  // message version (6)
    out.req_id = r.i32();
    out.tick_type = r.i32();
    out.value = r.f64();
    return !r.failed();
}

bool decode_tick_string(FieldReader& r, TickString& out) {
    r.i32();  // message version (6)
    out.req_id = r.i32();
    out.tick_type = r.i32();
    out.value = r.text();
    return !r.failed();
}

bool decode_tick_option_computation(FieldReader& r, OptionComputation& out) {
    out.req_id = r.i32();  // no message version in this message
    out.tick_type = r.i32();
    out.attrib = r.i32();
    const double iv = r.f64();
    const double delta = r.f64();
    const double opt_price = r.f64();
    const double pv_dividend = r.f64();
    const double gamma = r.f64();
    const double vega = r.f64();
    const double theta = r.f64();
    const double und_price = r.f64();
    if (r.failed()) return false;
    out.implied_vol = iv < 0 ? std::nullopt : std::optional<double>(iv);
    out.delta = unless(delta, -2);
    out.opt_price = unless(opt_price, -1);
    out.pv_dividend = pv_dividend;
    out.gamma = unless(gamma, -2);
    out.vega = unless(vega, -2);
    out.theta = unless(theta, -2);
    out.und_price = unless(und_price, -1);
    return true;
}

bool decode_tick_snapshot_end(FieldReader& r, int& req_id) {
    r.i32();  // message version (1)
    req_id = r.i32();
    return !r.failed();
}

bool decode_market_data_type(FieldReader& r, MarketDataType& out) {
    r.i32();  // message version (1)
    out.req_id = r.i32();
    out.type = r.i32();
    return !r.failed();
}

bool decode_tick_req_params(FieldReader& r, TickReqParams& out) {
    out.req_id = r.i32();
    out.min_tick = r.f64();
    out.bbo_exchange = r.text();
    out.snapshot_permissions = r.i32();
    return !r.failed();
}

bool decode_tick_by_tick(FieldReader& r, TickByTick& out) {
    TickByTick t;
    t.req_id = r.i32();
    const int type = r.i32();
    t.time = r.i64();
    switch (type) {
    case 1:
    case 2:
        t.kind = type == 1 ? TickByTick::Kind::Last : TickByTick::Kind::AllLast;
        t.price = r.f64();
        t.size = r.f64();
        t.attrib_mask = r.i32();
        t.exchange = r.text();
        t.special_conditions = r.text();
        break;
    case 3:
        t.kind = TickByTick::Kind::BidAsk;
        t.bid = r.f64();
        t.ask = r.f64();
        t.bid_size = r.f64();
        t.ask_size = r.f64();
        t.attrib_mask = r.i32();
        break;
    case 4:
        t.kind = TickByTick::Kind::MidPoint;
        t.mid = r.f64();
        break;
    default:
        return false;  // an unknown kind is an unknown layout
    }
    if (r.failed()) return false;
    out = std::move(t);
    return true;
}

}  // namespace ibproto
