// SPDX-License-Identifier: Apache-2.0
// SWA tests: the IB option chain (docs/ib-alpaca-trading-plan.md, Phase 6): reqSecDefOptParams to a chain spec,
// an expiry's reqContractDetails burst to instruments and cache entries, option quotes streamed with generic ticks
// 100,101,106 and IB's greeks, option snapshots without generic ticks, and the chain service on IB. Synthetic only:
// a scripted FakeIbServer with hand-written frames, made-up symbols, contract ids and prices, no recorded IB traffic.
#include "ib/ib_client.hpp"
#include "ib/ib_contracts.hpp"
#include "ib/ib_live.hpp"
#include "ib/ib_options.hpp"
#include "market/symbology.hpp"
#include "options/options.hpp"
#include "test_ib_support.hpp"
#include "test_support.hpp"

#include <QDateTime>

using namespace swa;

namespace {

ib::Config fast_config(quint16 port) {
    ib::Config c;
    c.port = port;
    c.heartbeat_ms = 100000;
    c.reconnect = {50, 200, 2.0, 0, 400};
    return c;
}

bool wait_for(const std::function<bool()>& cond, int ms = 4000) {
    for (int waited = 0; waited < ms && !cond(); waited += 20) swa_test::spin(20);
    return cond();
}

QByteArray num(qint64 v) { return QByteArray::number(v); }
QByteArray dbl(double v) { return QByteArray::number(v, 'g', 12); }
QByteArray ymd(const QDate& d) { return d.toString("yyyyMMdd").toLatin1(); }

// contractDetails frames (the v178 layout), synthetic values.
QList<QByteArray> stock_frame(int req_id, const QByteArray& symbol, qint64 con_id) {
    return {"10", num(req_id), symbol, "STK", "", "0", "", "SMART", "USD", symbol, "MKT", symbol, num(con_id), "0.01", "", "LMT,MKT",
            "SMART,NYSE", "1", "0", "Synthetic Inc", "NYSE", "", "", "", "", "US/Eastern", "tradinghours", "liquid", "", "", "0", "0",
            symbol, "STK", "4563,4563", "", "COMMON", "0.0001", "0.0001", "1"};
}
QList<QByteArray> option_frame(int req_id, const QByteArray& symbol, const QByteArray& trading_class, const QByteArray& local,
                               const QDate& expiry, double strike, const QByteArray& right, qint64 con_id) {
    return {"10", num(req_id), symbol, "OPT", ymd(expiry), dbl(strike), right, "SMART", "USD", local, symbol, trading_class, num(con_id),
            "0.01", "100", "LMT,MKT", "SMART,CBOE", "1", "1000", "Synthetic Inc", "", expiry.toString("yyyyMM").toLatin1(), "", "", "",
            "US/Eastern", "tradinghours", "liquid", "", "0", "0", "0", symbol, "STK", "32,32", "", "", "1", "1", "1"};
}
QByteArray padded(const QString& root, const QDate& expiry, double strike, QChar right) {
    return market::symbology::occ_padded({root, expiry, right, strike}).toLatin1();
}
QList<QByteArray> error_frame(const QByteArray& req_id, int code, const QByteArray& text) { return {"4", "2", req_id, num(code), text, ""}; }
QList<QByteArray> params_frame(const QByteArray& req_id, const QByteArray& exchange, const QByteArray& trading_class,
                               const QByteArray& multiplier, const QList<QDate>& expiries, const QList<double>& strikes) {
    QList<QByteArray> f{"75", req_id, exchange, "1000", trading_class, multiplier, num(expiries.size())};
    for (const auto& e : expiries) f << ymd(e);
    f << num(strikes.size());
    for (double k : strikes) f << dbl(k);
    return f;
}
// tickOptionComputation: request id, tick type, attributes, IV, delta, option price, PV dividend, gamma, vega, theta,
// underlying price (-1 / -2: not computed).
QList<QByteArray> computation_frame(const QByteArray& req_id, int type, double iv, double delta, double price, double gamma,
                                    double vega, double theta, double und) {
    return {"21", req_id, num(type), "0", dbl(iv), dbl(delta), dbl(price), "0", dbl(gamma), dbl(vega), dbl(theta), dbl(und)};
}

// A connected client with the contract resolver, the live provider and the chain provider, against a fake server
// that answers by itself: the stock TESTA (contract id 1000), its option parameters (SMART for the standard class,
// an adjusted class and another exchange that must be ignored) and each expiry's contracts, one call and one put
// per strike, contract ids from 5000.
struct ChainRig {
    swa_test::FakeIbServer server;
    hub::DataHub hub;
    swa_test::TempStores stores;
    market::MarketCalendar cal{*stores.market, SWA_TEST_TZDATA};
    market::BrokerContractCache cache{*stores.user};
    market::InstrumentMaster master{*stores.market};
    ib::IbClient client;
    std::unique_ptr<ib::IbContracts> contracts;
    std::unique_ptr<ib::IbLiveProvider> live;
    std::unique_ptr<ib::IbOptionChainProvider> chain;
    QList<QList<QByteArray>> log;
    std::function<bool(const QList<QByteArray>&)> script;  // true: handled
    const QDate today = QDate::currentDate();
    const QDate past = today.addDays(-7), e1 = today.addDays(8), e2 = today.addDays(15);
    QList<double> strikes{90, 95, 100, 105, 110};
    bool junk_contract{false};  // one more answer whose local symbol is not OCC

    ChainRig() : client(fast_config(listen_port()), hub) {
        server.on_frame = [this](const QList<QByteArray>& f) {
            log.push_back(f);
            if (script && script(f)) return;
            if (f.value(0) == "9") return answer_contracts(f);
            if (f.value(0) == "78") {
                const QByteArray id = f.value(1);
                server.send_frame(params_frame(id, "CBOE", "TESTA", "100", {e1, today.addDays(400)}, {90, 95, 400}));
                server.send_frame(params_frame(id, "SMART", "TESTA", "100", {past, e1, e2}, strikes));
                server.send_frame(params_frame(id, "SMART", "2TESTA", "100", {e1}, {33.5}));
                server.send_frame({"76", id});
            }
        };
        contracts = std::make_unique<ib::IbContracts>(client, cache);
        live = std::make_unique<ib::IbLiveProvider>(client, *contracts, hub, cal, ib::IbLiveProvider::Options{});
        live->set_cancel_gap_ms(0);
        chain = std::make_unique<ib::IbOptionChainProvider>(client, *contracts, cache, cal);
        client.start();
        REQUIRE(wait_for([&] { return client.state() == ib::IbClient::State::Connected; }));
    }
    ~ChainRig() { client.stop(); }
    quint16 listen_port() {
        REQUIRE(server.listen());
        return server.port();
    }
    void answer_contracts(const QList<QByteArray>& f) {
        const int id = f.value(2).toInt();
        const QByteArray sym = f.value(4);
        if (f.value(5) == "STK") {
            if (sym == "TESTA") server.send_frame(stock_frame(id, sym, 1000));
        } else if (f.value(5) == "OPT") {
            const QDate expiry = QDate::fromString(QString::fromLatin1(f.value(6)), "yyyyMMdd");
            const QByteArray cls = f.value(14);
            if (cls != "TESTA") {
                server.send_frame(error_frame(f.value(2), 200, "No security definition has been found for the request"));
                return;
            }
            qint64 con = 5000;
            for (double k : strikes)
                for (const char r : {'C', 'P'})
                    server.send_frame(option_frame(id, sym, cls, padded("TESTA", expiry, k, QChar(r)), expiry, k, QByteArray(1, r), con++));
            if (junk_contract) server.send_frame(option_frame(id, sym, cls, "TESTA WEEKLY X", expiry, 1, "C", 9999));
        }
        server.send_frame({"52", "1", num(id)});
    }
    QList<QList<QByteArray>> sent(const QByteArray& id) const {
        QList<QList<QByteArray>> out;
        for (const auto& f : log)
            if (f.value(0) == id) out.push_back(f);
        return out;
    }
    Instrument stock(const QString& code) {
        Instrument in;
        in.code = code;
        in.name = code + " Synthetic Inc";
        in.id = master.ensure(in);
        return in;
    }
    Instrument option(const QDate& expiry, double strike, QChar right) {
        Instrument in;
        in.code = market::symbology::occ_compact({"TESTA", expiry, right, strike});
        in.kind = InstrumentKind::Option;
        in.exchange = "USOPT";
        in.expiry = expiry;
        in.strike = strike;
        in.right = right;
        in.multiplier = 100;
        in.option_root = "TESTA";
        in.id = stores.market->upsert_instrument(in);
        return in;
    }
    market::ChainContracts load(const Instrument& und, const QDate& expiry, const QString& root, quint64 gen = 9) {
        std::optional<market::ChainContracts> r;
        chain->contracts(und, expiry, root, gen, [&](market::ChainContracts c) { r = c; });
        REQUIRE(wait_for([&] { return r.has_value(); }, 8000));
        return *r;
    }
    void stream(const Instrument& in) {
        market::LiveDemand d;
        d.instrument = in;
        d.priority = hub::ChainDemand;
        d.channels = market::Quotes | market::Trades;
        d.pinned = true;
        market::DemandDiff diff;
        diff.added = {d};
        diff.generation = 1;
        live->apply(diff);
    }
    QByteArray market_data_request_for(qint64 con_id) {
        QByteArray id;
        REQUIRE(wait_for([&] {
            for (const auto& f : sent("1"))
                if (f.value(3) == num(con_id)) id = f.value(2);
            return !id.isEmpty();
        }));
        return id;
    }
};

}  // namespace

// ================================================================ parsing
TEST_CASE("IB option parameters become a chain: SMART only, every trading class a root, expiries from today", "[ib][options]") {
    using P = ib::IbOptionChainProvider;
    const ibproto::OptionParams smart{1, "SMART", 1000, "TESTA", "100", {"20261204", "20261218", "20261211"}, {105, 95, 100}};
    const ibproto::OptionParams adjusted{1, "SMART", 1000, "2TESTA", "100", {"20261218"}, {33.5}};
    const ibproto::OptionParams mini{1, "SMART", 1000, "TESTB", "10", {"20261218"}, {100}};
    const ibproto::OptionParams cboe{1, "CBOE", 1000, "TESTA", "100", {"20270115"}, {200}};
    const auto spec = P::spec_from({cboe, smart, adjusted, mini}, QDate(2026, 12, 10));
    CHECK(spec.provider == "ib");
    CHECK(spec.feed == "ib");
    CHECK(spec.expiries == QVector<QDate>{QDate(2026, 12, 11), QDate(2026, 12, 18)});  // the 4th is past; the CBOE one ignored
    CHECK(spec.strikes == QVector<double>{33.5, 95, 100, 105});                          // CBOE's 200 ignored
    REQUIRE(spec.roots.size() == 3);
    CHECK(spec.roots[0].root == "2TESTA");
    CHECK_FALSE(spec.roots[0].standard);  // adjusted
    CHECK(spec.roots[1].root == "TESTA");
    CHECK(spec.roots[1].standard);
    CHECK(spec.roots[1].multiplier == 100);
    CHECK(spec.roots[2].root == "TESTB");
    CHECK(spec.roots[2].multiplier == 10);
    CHECK_FALSE(spec.roots[2].standard);  // not 100 shares
    // The shared default class rule never picks the alphabetically first (adjusted) class.
    CHECK(options::default_root(spec, "TESTA") == "TESTA");
}

TEST_CASE("IB option contracts become OCC instruments; an expiry is asked for with strike and right blank", "[ib][options]") {
    using P = ib::IbOptionChainProvider;
    ibproto::ContractDetails d;
    d.contract.sec_type = "OPT";
    d.contract.con_id = 5001;
    d.contract.symbol = "TESTA";
    d.contract.local_symbol = padded("TESTA", QDate(2026, 12, 18), 102.5, 'C');
    d.contract.strike = 102.5;
    d.contract.right = "C";
    d.contract.multiplier = "100";
    d.contract.trading_class = "TESTA";
    d.contract.currency = "USD";
    const auto in = P::instrument_from(d, 42);
    REQUIRE(in);
    CHECK(in->code == "TESTA261218C00102500");
    CHECK(in->kind == InstrumentKind::Option);
    CHECK(in->exchange == "USOPT");
    CHECK(in->expiry == QDate(2026, 12, 18));
    CHECK(in->strike == 102.5);
    CHECK(in->right == 'C');
    CHECK(in->multiplier == 100);
    CHECK(in->option_root == "TESTA");
    CHECK(in->underlying == 42);
    auto junk = d;
    junk.contract.local_symbol = "TESTA WEEKLY X";
    CHECK_FALSE(P::instrument_from(junk, 42));
    auto stock = d;
    stock.contract.sec_type = "STK";
    CHECK_FALSE(P::instrument_from(stock, 42));

    Instrument und;
    und.code = "TESTA";
    const auto c = P::chain_request(und, QDate(2026, 12, 18), "TESTA");
    CHECK(c.sec_type == "OPT");
    CHECK(c.symbol == "TESTA");
    CHECK(c.last_trade_or_month == "20261218");
    CHECK(c.strike == 0);
    CHECK(c.right.isEmpty());
    CHECK(c.exchange == "SMART");
    CHECK(c.currency == "USD");
    CHECK(c.trading_class == "TESTA");
}

// ================================================================ the provider against the fake server
TEST_CASE("the chain's expiries come from reqSecDefOptParams on the underlying's contract id; failures are typed", "[ib][options]") {
    ChainRig rig;
    SECTION("answered") {
        std::optional<market::ChainSpec> spec;
        rig.chain->expiries(rig.stock("TESTA"), 7, [&](market::ChainSpec s) { spec = s; });
        REQUIRE(wait_for([&] { return spec.has_value(); }));
        REQUIRE(rig.sent("78").size() == 1);
        const auto f = rig.sent("78")[0];
        CHECK(f.value(2) == "TESTA");
        CHECK(f.value(3).isEmpty());  // no futures exchange
        CHECK(f.value(4) == "STK");
        CHECK(f.value(5) == "1000");  // the underlying's contract id, resolved first
        CHECK(spec->error == market::FetchError::None);
        CHECK(spec->generation == 7);
        CHECK(spec->provider == "ib");
        CHECK(spec->expiries == QVector<QDate>{rig.e1, rig.e2});
        CHECK(spec->strikes == QVector<double>{33.5, 90, 95, 100, 105, 110});
        REQUIRE(spec->roots.size() == 2);
        CHECK(options::default_root(*spec, "TESTA") == "TESTA");
    }
    SECTION("an underlying IB does not know: no parameters request") {
        std::optional<market::ChainSpec> spec;
        rig.chain->expiries(rig.stock("NOPE"), 7, [&](market::ChainSpec s) { spec = s; });
        REQUIRE(wait_for([&] { return spec.has_value(); }));
        CHECK(spec->error == market::FetchError::UnknownSymbol);
        CHECK(spec->expiries.isEmpty());
        CHECK(rig.sent("78").isEmpty());
    }
    SECTION("an error answering the request") {
        rig.script = [&rig](const QList<QByteArray>& f) {
            if (f.value(0) != "78") return false;
            rig.server.send_frame(error_frame(f.value(1), 321, "Error validating request"));
            return true;
        };
        std::optional<market::ChainSpec> spec;
        rig.chain->expiries(rig.stock("TESTA"), 7, [&](market::ChainSpec s) { spec = s; });
        REQUIRE(wait_for([&] { return spec.has_value(); }));
        CHECK(spec->error == market::FetchError::Other);
        CHECK(spec->message.contains("321"));
        CHECK(spec->generation == 7);
    }
    SECTION("no answer at all") {
        rig.chain->set_timeout_ms(300);
        rig.script = [](const QList<QByteArray>& f) { return f.value(0) == "78"; };
        std::optional<market::ChainSpec> spec;
        rig.chain->expiries(rig.stock("TESTA"), 7, [&](market::ChainSpec s) { spec = s; });
        REQUIRE(wait_for([&] { return spec.has_value(); }));
        CHECK(spec->error == market::FetchError::Other);
        CHECK(spec->message.contains("in time"));
    }
}

TEST_CASE("an expiry's contracts: one request, a large burst mapped to instruments and cached, so streaming asks for no contract",
          "[ib][options]") {
    ChainRig rig;
    rig.strikes.clear();
    for (int k = 50; k < 350; ++k) rig.strikes << k;  // 300 strikes: 600 contracts
    rig.junk_contract = true;
    const Instrument und = rig.stock("TESTA");
    const auto r = rig.load(und, rig.e1, "TESTA");
    CHECK(r.error == market::FetchError::None);
    CHECK(r.generation == 9);
    REQUIRE(r.contracts.size() == 600);  // the non-OCC answer is skipped
    const auto opt_requests = [&] {
        int n = 0;
        for (const auto& f : rig.sent("9")) n += f.value(5) == "OPT";
        return n;
    };
    CHECK(opt_requests() == 1);
    for (const auto& f : rig.sent("9"))
        if (f.value(5) == "OPT") {
            CHECK(f.value(4) == "TESTA");
            CHECK(f.value(6) == ymd(rig.e1));
            CHECK(f.value(7) == "0.0");    // strike unset (0)
            CHECK(f.value(8).isEmpty());   // right blank
            CHECK(f.value(10) == "SMART");
            CHECK(f.value(14) == "TESTA");  // the trading class
        }
    const auto& first = r.contracts.front();
    CHECK(first.instrument.code == market::symbology::occ_compact({"TESTA", rig.e1, 'C', 50}));
    CHECK(first.instrument.underlying == und.id);
    CHECK(first.instrument.option_root == "TESTA");
    CHECK(first.instrument.multiplier == 100);
    CHECK(std::isnan(first.open_interest));  // IB lists no open interest: it streams with the row
    for (const auto& c : r.contracts) REQUIRE(rig.cache.get("ib", c.instrument.code));
    const auto row = rig.cache.get("ib", first.instrument.code);
    CHECK(row->detail.value("conId").toDouble() == 5000);
    CHECK(row->detail.value("secType").toString() == "OPT");
    CHECK(row->detail.value("exchange").toString() == "SMART");

    // Streaming a row resolves from the cache: one reqMktData with the option generic ticks, no contract request.
    const int contract_requests = rig.sent("9").size();
    rig.stream(rig.option(rig.e1, 50, 'C'));
    rig.market_data_request_for(5000);
    CHECK(rig.sent("9").size() == contract_requests);
    for (const auto& f : rig.sent("1")) {
        CHECK(f.value(16) == "100,101,106");
        CHECK(f.value(17) == "0");  // streaming
        CHECK(f.value(18) == "0");  // never a regulatory snapshot
    }

    SECTION("a class IB does not list for that expiry") {
        const auto none = rig.load(und, rig.e1, "TESTX", 10);
        CHECK(none.error == market::FetchError::UnknownSymbol);
        CHECK(none.contracts.isEmpty());
        CHECK(none.generation == 10);
    }
}

TEST_CASE("a streaming IB option publishes all its fields on every update; IV and greeks come from IB's model", "[ib][options][live]") {
    ChainRig rig;
    rig.load(rig.stock("TESTA"), rig.e1, "TESTA");  // fills the contract cache: put 100 is contract 5005
    const Instrument put = rig.option(rig.e1, 100, 'P');
    QVector<hub::OptionTick> ticks;
    int quotes = 0, sessions = 0;
    auto s1 = rig.hub.subscribe(hub::OptionTickTopic{put.id}, &rig.server, [&](const hub::OptionTick& t) { ticks << t; }, hub::Throttle::ordered());
    auto s2 = rig.hub.subscribe(hub::QuoteTopic{put.id}, &rig.server, [&](const hub::QuoteEvent&) { ++quotes; });
    auto s3 = rig.hub.subscribe(hub::SessionTopic{put.id}, &rig.server, [&](const hub::SessionStats&) { ++sessions; });
    rig.stream(put);
    const QByteArray id = rig.market_data_request_for(5005);

    rig.server.send_frame({"81", id, "0.01", "9c0001", "3"});
    rig.server.send_frame({"1", "6", id, "1", "0", "10", "0"});      // bid 0: nobody bids, a real value
    rig.server.send_frame({"1", "6", id, "2", "-1", "0", "0"});      // ask -1: none
    rig.server.send_frame({"1", "6", id, "2", "1.25", "12", "0"});
    rig.server.send_frame({"1", "6", id, "4", "1.1", "1", "0"});
    rig.server.send_frame({"1", "6", id, "9", "1.0", "0", "0"});     // the previous close
    rig.server.send_frame({"2", "6", id, "8", "321"});               // volume
    rig.server.send_frame({"2", "6", id, "27", "999"});              // call open interest: not this put's
    rig.server.send_frame({"2", "6", id, "28", "4321"});             // put open interest
    rig.server.send_frame(computation_frame(id, 10, 0.5, -0.5, 1, 0.1, 0.1, -0.1, 100));  // bid computation: not used
    rig.server.send_frame(computation_frame(id, 13, 0.31, -0.42, 1.12, 0.05, 0.11, -0.02, 101.5));
    REQUIRE(wait_for([&] { return !ticks.isEmpty() && ticks.back().delta.valid(); }));

    const auto& t = ticks.back();
    CHECK(t.provider == "ib");
    CHECK_FALSE(t.snapshot);
    CHECK(t.bid.value == 0);
    CHECK(t.bid.origin == hub::FieldOrigin::Stream);
    CHECK(t.ask.value == 1.25);
    CHECK(t.last.value == Catch::Approx(1.1));
    CHECK(t.previous_close.value == 1.0);
    CHECK(t.volume.value == 321);
    CHECK(t.open_interest.value == 4321);
    CHECK(t.open_interest.origin == hub::FieldOrigin::Stream);
    CHECK(t.iv.value == Catch::Approx(0.31));
    CHECK(t.iv.origin == hub::FieldOrigin::BrokerModel);
    CHECK(t.delta.value == Catch::Approx(-0.42));
    CHECK(t.gamma.value == Catch::Approx(0.05));
    CHECK(t.vega.value == Catch::Approx(0.11));
    CHECK(t.theta.value == Catch::Approx(-0.02));
    CHECK(t.model_price.value == Catch::Approx(1.12));
    CHECK(t.und_price.value == Catch::Approx(101.5));
    // Each update carries what came before: a subscriber that keeps only the newest payload loses nothing.
    for (int i = 1; i < ticks.size(); ++i) CHECK(ticks[i].bid.valid());
    // Option rows publish OptionTickTopic only.
    CHECK(quotes == 0);
    CHECK(sessions == 0);

    // A later computation with delta not computed (-2) keeps the delta it had.
    ticks.clear();
    rig.server.send_frame(computation_frame(id, 13, 0.33, -2, 1.13, -2, -2, -2, 101.6));
    REQUIRE(wait_for([&] { return !ticks.isEmpty(); }));
    CHECK(ticks.back().iv.value == Catch::Approx(0.33));
    CHECK(ticks.back().delta.value == Catch::Approx(-0.42));
}

TEST_CASE("an IB option on delayed data is flagged delayed on its tick, and real-time data clears it", "[ib][options][live]") {
    ChainRig rig;
    rig.load(rig.stock("TESTA"), rig.e1, "TESTA");
    const Instrument put = rig.option(rig.e1, 100, 'P');  // contract 5005
    QVector<hub::OptionTick> ticks;
    auto sub = rig.hub.subscribe(hub::OptionTickTopic{put.id}, &rig.server, [&](const hub::OptionTick& t) { ticks << t; }, hub::Throttle::ordered());
    rig.stream(put);
    const QByteArray id = rig.market_data_request_for(5005);
    rig.server.send_frame({"58", "1", id, "3"});
    rig.server.send_frame({"1", "6", id, "66", "1.20", "0", "0"});  // delayed bid
    rig.server.send_frame({"1", "6", id, "67", "1.30", "0", "0"});  // delayed ask
    REQUIRE(wait_for([&] { return !ticks.isEmpty() && ticks.back().ask.valid(); }));
    CHECK(ticks.back().delayed);
    rig.server.send_frame({"58", "1", id, "1"});
    rig.server.send_frame({"1", "6", id, "1", "1.21", "10", "0"});
    REQUIRE(wait_for([&] { return ticks.back().bid.value == Catch::Approx(1.21); }));
    CHECK_FALSE(ticks.back().delayed);
}

TEST_CASE("an IB option snapshot sends no generic ticks and publishes one tick, without open interest", "[ib][options][live]") {
    ChainRig rig;
    rig.load(rig.stock("TESTA"), rig.e1, "TESTA");
    const Instrument call = rig.option(rig.e1, 95, 'C');  // contract 5002
    QVector<hub::OptionTick> ticks;
    auto sub = rig.hub.subscribe(hub::OptionTickTopic{call.id}, &rig.server, [&](const hub::OptionTick& t) { ticks << t; }, hub::Throttle::ordered());
    rig.script = [&rig](const QList<QByteArray>& f) {
        if (f.value(0) != "1") return false;
        const QByteArray id = f.value(2);
        rig.server.send_frame({"1", "6", id, "1", "2.4", "5", "0"});
        rig.server.send_frame({"1", "6", id, "2", "2.6", "5", "0"});
        rig.server.send_frame({"2", "6", id, "8", "77"});
        rig.server.send_frame(computation_frame(id, 13, 0.28, 0.55, 2.5, 0.04, 0.12, -0.03, 101));
        rig.server.send_frame({"57", "1", id});
        return true;
    };
    std::optional<QVector<market::SnapshotResult>> done;
    rig.live->snapshot({call}, market::Quotes | market::Trades, QDateTime::currentMSecsSinceEpoch() + 3000,
                       [&](QVector<market::SnapshotResult> r) { done = r; });
    REQUIRE(wait_for([&] { return done.has_value(); }));
    REQUIRE(done->size() == 1);
    CHECK(done->front().ok);
    REQUIRE(rig.sent("1").size() == 1);
    const auto f = rig.sent("1")[0];
    CHECK(f.value(3) == "5002");
    CHECK(f.value(16).isEmpty());  // IB refuses generic ticks in a snapshot (error 321)
    CHECK(f.value(17) == "1");
    CHECK(f.value(18) == "0");
    REQUIRE(wait_for([&] { return !ticks.isEmpty(); }));
    REQUIRE(ticks.size() == 1);
    const auto& t = ticks.front();
    CHECK(t.snapshot);
    CHECK(t.bid.value == Catch::Approx(2.4));
    CHECK(t.bid.origin == hub::FieldOrigin::Snapshot);
    CHECK(t.ask.value == Catch::Approx(2.6));
    CHECK(t.volume.value == 77);
    CHECK(t.delta.value == Catch::Approx(0.55));
    CHECK(t.delta.origin == hub::FieldOrigin::BrokerModel);
    CHECK_FALSE(t.open_interest.valid());  // shown as "—"
}

TEST_CASE("the chain service runs on IB: expiries, the default class, rows that stream with IB's greeks", "[ib][options][service]") {
    ChainRig rig;
    const Instrument und = rig.stock("TESTA");
    options::OptionChainService svc(rig.hub, rig.master, rig.cal);
    svc.set_strike_count(4);
    svc.set_active(true);
    svc.set_provider(rig.chain.get());
    svc.set_underlying(und);
    REQUIRE(wait_for([&] { return svc.rows().size() == 4; }));
    CHECK(svc.expiry() == rig.e1);
    CHECK(svc.root() == "TESTA");  // not the adjusted 2TESTA
    const Instrument call = svc.rows().front().call;
    REQUIRE(call.valid());
    CHECK(call.option_root == "TESTA");
    CHECK(call.code == market::symbology::occ_compact({"TESTA", rig.e1, 'C', call.strike}));
    CHECK(svc.greeks_source().isEmpty());

    rig.stream(call);
    REQUIRE(rig.cache.get("ib", call.code));
    const qint64 con = qint64(rig.cache.get("ib", call.code)->detail.value("conId").toDouble());
    const QByteArray id = rig.market_data_request_for(con);
    rig.server.send_frame({"1", "6", id, "1", "3.1", "5", "0"});
    rig.server.send_frame({"2", "6", id, "27", "1500"});
    rig.server.send_frame(computation_frame(id, 13, 0.3, 0.6, 3.2, 0.04, 0.1, -0.02, 101));
    REQUIRE(wait_for([&] { return svc.rows().front().call_tick.delta.valid(); }));
    const auto& t = svc.rows().front().call_tick;
    CHECK(t.bid.value == Catch::Approx(3.1));  // not lost behind the later updates
    CHECK(t.open_interest.value == 1500);
    CHECK(t.iv.value == Catch::Approx(0.3));
    CHECK(svc.greeks_source() == "broker");
}
