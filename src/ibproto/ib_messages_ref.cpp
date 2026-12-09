// SPDX-License-Identifier: Apache-2.0
// swa_ibproto: reference-data and history messages (see ib_messages.hpp for provenance).
#include "ibproto/ib_messages.hpp"

namespace ibproto {

namespace {

constexpr int kMaxItems = 1000000;  // a count beyond this is a corrupt frame, not data

bool count_ok(int n) {
    return n >= 0 && n <= kMaxItems;
}

HistoricalBar read_bar_8(FieldReader& r) {
    HistoricalBar b;
    b.time = r.text();
    b.open = r.f64();
    b.high = r.f64();
    b.low = r.f64();
    b.close = r.f64();
    b.volume = r.f64();
    b.wap = r.f64();
    b.count = r.i32();
    return b;
}

}  // namespace

// The 12 fields that identify a contract in a request: conId, symbol, secType, lastTradeDateOrContractMonth,
// strike, right, multiplier, exchange, primaryExchange, currency, localSymbol, tradingClass.
void put_contract_fields(FieldWriter& w, const Contract& c) {
    w.put_i64(c.con_id)
        .put_str(c.symbol)
        .put_str(c.sec_type)
        .put_str(c.last_trade_or_month)
        .put_double(c.strike)
        .put_str(c.right)
        .put_str(c.multiplier)
        .put_str(c.exchange)
        .put_str(c.primary_exchange)
        .put_str(c.currency)
        .put_str(c.local_symbol)
        .put_str(c.trading_class);
}

// ---- requests

FieldWriter encode_req_contract_data(int req_id, const Contract& c, bool include_expired) {
    FieldWriter w;
    w.put_int(msg_out::ReqContractData).put_int(8).put_int(req_id);
    put_contract_fields(w, c);
    w.put_bool(include_expired).put_empty().put_empty().put_empty();  // secIdType, secId, issuerId
    return w;
}

FieldWriter encode_req_current_time() {
    FieldWriter w;
    w.put_int(msg_out::ReqCurrentTime).put_int(1);
    return w;
}

FieldWriter encode_req_historical_data(int req_id, const Contract& c, const QString& end_time,
                                       const QString& duration, const QString& bar_size,
                                       const QString& what_to_show, bool use_rth, int format_date,
                                       bool keep_up_to_date) {
    FieldWriter w;
    w.put_int(msg_out::ReqHistoricalData).put_int(req_id);
    put_contract_fields(w, c);
    w.put_bool(false)  // includeExpired
        .put_str(end_time)
        .put_str(bar_size)
        .put_str(duration)
        .put_bool(use_rth)
        .put_str(what_to_show)
        .put_int(format_date)
        .put_bool(keep_up_to_date)
        .put_empty();  // chart options
    return w;
}

FieldWriter encode_cancel_historical_data(int req_id) {
    FieldWriter w;
    w.put_int(msg_out::CancelHistoricalData).put_int(1).put_int(req_id);
    return w;
}

FieldWriter encode_req_head_timestamp(int req_id, const Contract& c, const QString& what_to_show, bool use_rth,
                                      int format_date) {
    FieldWriter w;
    w.put_int(msg_out::ReqHeadTimestamp).put_int(req_id);
    put_contract_fields(w, c);
    w.put_bool(false).put_bool(use_rth).put_str(what_to_show).put_int(format_date);  // includeExpired first
    return w;
}

FieldWriter encode_cancel_head_timestamp(int req_id) {
    FieldWriter w;
    w.put_int(msg_out::CancelHeadTimestamp).put_int(req_id);
    return w;
}

FieldWriter encode_req_matching_symbols(int req_id, const QString& pattern) {
    FieldWriter w;
    w.put_int(msg_out::ReqMatchingSymbols).put_int(req_id).put_str(pattern);
    return w;
}

FieldWriter encode_req_sec_def_opt_params(int req_id, const QString& underlying_symbol,
                                          const QString& fut_fop_exchange, const QString& underlying_sec_type,
                                          qint64 underlying_con_id) {
    FieldWriter w;
    w.put_int(msg_out::ReqSecDefOptParams)
        .put_int(req_id)
        .put_str(underlying_symbol)
        .put_str(fut_fop_exchange)
        .put_str(underlying_sec_type)
        .put_i64(underlying_con_id);
    return w;
}

FieldWriter encode_req_market_rule(int market_rule_id) {
    FieldWriter w;
    w.put_int(msg_out::ReqMarketRule).put_int(market_rule_id);
    return w;
}

// ---- decoders

bool decode_contract_data(FieldReader& r, ContractDetails& out) {
    ContractDetails d;
    d.req_id = r.i32();
    Contract& c = d.contract;
    c.symbol = r.text();
    c.sec_type = r.text();
    const QString last_times = r.text();
    c.strike = r.f64();
    c.right = r.text();
    c.exchange = r.text();
    c.currency = r.text();
    c.local_symbol = r.text();
    d.market_name = r.text();
    c.trading_class = r.text();
    c.con_id = r.i64();
    d.min_tick = r.f64();
    c.multiplier = r.text();
    d.order_types = r.text();
    d.valid_exchanges = r.text();
    d.price_magnifier = r.i32();
    d.under_con_id = r.i64();
    d.long_name = r.text();
    c.primary_exchange = r.text();
    d.contract_month = r.text();
    d.industry = r.text();
    d.category = r.text();
    d.subcategory = r.text();
    d.time_zone_id = r.text();
    d.trading_hours = r.text();
    d.liquid_hours = r.text();
    d.ev_rule = r.text();
    d.ev_multiplier = r.f64();
    const int n_sec_ids = r.i32();
    if (r.failed() || !count_ok(n_sec_ids)) return false;
    for (int i = 0; i < n_sec_ids; ++i) {
        const QString tag = r.text();
        const QString value = r.text();
        d.sec_ids.push_back({tag, value});
    }
    d.agg_group = r.i32();
    d.under_symbol = r.text();
    d.under_sec_type = r.text();
    d.market_rule_ids = r.text();
    d.real_expiration_date = r.text();
    d.stock_type = r.text();
    d.min_size = r.f64();
    d.size_increment = r.f64();
    d.suggested_size_increment = r.f64();
    if (r.failed()) return false;

    // "20261211 16:15:00 US/Eastern" (or dash-separated): date, time, zone.
    QStringList parts = last_times.contains('-') ? last_times.split('-', Qt::SkipEmptyParts)
                                                 : last_times.split(' ', Qt::SkipEmptyParts);
    if (parts.size() > 0) d.last_trade_date = parts[0];
    if (parts.size() > 1) d.last_trade_time = parts[1];
    if (parts.size() > 2) d.time_zone_id = parts[2];
    c.last_trade_or_month = d.last_trade_date.isEmpty() ? d.contract_month : d.last_trade_date;
    out = std::move(d);
    return true;
}

bool decode_contract_data_end(FieldReader& r, int& req_id) {
    r.i32();  // message version (1)
    req_id = r.i32();
    return !r.failed();
}

bool decode_current_time(FieldReader& r, qint64& epoch_seconds) {
    r.i32();  // message version (1)
    epoch_seconds = r.i64();
    return !r.failed();
}

bool decode_historical_data(FieldReader& r, HistoricalData& out) {
    HistoricalData d;
    d.req_id = r.i32();
    d.start = r.text();
    d.end = r.text();
    const int n = r.i32();
    if (r.failed() || !count_ok(n)) return false;
    d.bars.reserve(n);
    for (int i = 0; i < n; ++i) d.bars.push_back(read_bar_8(r));
    if (r.failed()) return false;
    out = std::move(d);
    return true;
}

bool decode_historical_update(FieldReader& r, HistoricalUpdate& out) {
    HistoricalUpdate u;
    u.req_id = r.i32();
    u.bar.count = r.i32();
    u.bar.time = r.text();
    u.bar.open = r.f64();
    u.bar.close = r.f64();
    u.bar.high = r.f64();
    u.bar.low = r.f64();
    u.bar.wap = r.f64();
    u.bar.volume = r.f64();
    if (r.failed()) return false;
    out = std::move(u);
    return true;
}

bool decode_head_timestamp(FieldReader& r, HeadTimestamp& out) {
    out.req_id = r.i32();
    out.time = r.text();
    return !r.failed();
}

bool decode_symbol_samples(FieldReader& r, SymbolSamples& out) {
    SymbolSamples s;
    s.req_id = r.i32();
    const int n = r.i32();
    if (r.failed() || !count_ok(n)) return false;
    for (int i = 0; i < n; ++i) {
        SymbolMatch m;
        m.contract.con_id = r.i64();
        m.contract.symbol = r.text();
        m.contract.sec_type = r.text();
        m.contract.primary_exchange = r.text();
        m.contract.currency = r.text();
        const int k = r.i32();
        if (r.failed() || !count_ok(k)) return false;
        for (int j = 0; j < k; ++j) m.derivative_sec_types.push_back(r.text());
        m.description = r.text();
        m.issuer_id = r.text();
        if (r.failed()) return false;
        s.matches.push_back(std::move(m));
    }
    out = std::move(s);
    return true;
}

bool decode_sec_def_opt_param(FieldReader& r, OptionParams& out) {
    OptionParams p;
    p.req_id = r.i32();
    p.exchange = r.text();
    p.underlying_con_id = r.i64();
    p.trading_class = r.text();
    p.multiplier = r.text();
    const int n_exp = r.i32();
    if (r.failed() || !count_ok(n_exp)) return false;
    for (int i = 0; i < n_exp; ++i) p.expirations.push_back(r.text());
    const int n_strikes = r.i32();
    if (r.failed() || !count_ok(n_strikes)) return false;
    for (int i = 0; i < n_strikes; ++i) p.strikes.push_back(r.f64());
    if (r.failed()) return false;
    out = std::move(p);
    return true;
}

bool decode_sec_def_opt_param_end(FieldReader& r, int& req_id) {
    req_id = r.i32();
    return !r.failed();
}

bool decode_market_rule(FieldReader& r, MarketRule& out) {
    MarketRule m;
    m.rule_id = r.i32();
    const int n = r.i32();
    if (r.failed() || !count_ok(n)) return false;
    for (int i = 0; i < n; ++i) {
        PriceIncrement p;
        p.low_edge = r.f64();
        p.increment = r.f64();
        m.increments.push_back(p);
    }
    if (r.failed()) return false;
    out = std::move(m);
    return true;
}

}  // namespace ibproto
