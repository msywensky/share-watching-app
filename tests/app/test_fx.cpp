// SPDX-License-Identifier: Apache-2.0
// SWA tests: FX (removed in Phase 1). Synthetic fixtures only (P21).
#include "test_support.hpp"


TEST_CASE("minor units and USD triangulation helpers", "[fx]") {
    CHECK(fx::major_of("GBX") == "GBP");
    CHECK(fx::major_factor("GBX") == Approx(0.01));
    CHECK(fx::major_factor("GBp") == Approx(0.01));
    CHECK(fx::major_of("ZAc") == "ZAR");
    CHECK(fx::major_of("ILA") == "ILS");
    CHECK(fx::major_of("USX") == "USD");
    CHECK(fx::major_factor("EUR") == 1.0);
    CHECK(fx::usd_pair("GBP") == "GBPUSD");
    CHECK(fx::usd_pair("JPY") == "USDJPY");
}


TEST_CASE("FX service triangulates through USD and never assumes 1.0", "[fx]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    fx::FxService fxs(hub, hist, master, *s.market);
    CHECK_FALSE(fxs.live("GBP", "EUR").valid());  // no rates yet: missing, not 1.0
    fxs.need("GBP");
    fxs.need("EUR");
    hub.publish(hub::FxTopic{"GBPUSD"}, hub::FxRate{"GBPUSD", 1.25, 1.25, 1.25, QDateTime::currentMSecsSinceEpoch(), "ws"});
    hub.publish(hub::FxTopic{"EURUSD"}, hub::FxRate{"EURUSD", 1.10, 1.10, 1.10, QDateTime::currentMSecsSinceEpoch(), "ws"});
    spin(400);
    auto r = fxs.live("GBX", "EUR");
    REQUIRE(r.valid());
    CHECK(r.value == Approx(0.01 * 1.25 / 1.10));
    CHECK(fxs.convert_live(100.0, "EUR", "EUR") == Approx(100.0));
}


TEST_CASE("a chart window gives back the FX rate it no longer needs", "[ui][fx]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    fx::FxService fx(hub, hist, master, *s.market);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.fx = &fx;
    ctx.indicators = &host;
    Instrument eur;
    eur.code = "SAP";
    eur.exchange = "XETRA";
    eur.currency = "EUR";
    eur.id = master.ensure(eur);
    Instrument usd;
    usd.code = "SYNTH";
    usd.exchange = "US";
    usd.currency = "USD";
    usd.id = master.ensure(usd);
    {
        ui::ChartWindow w(ctx, "chart-fx");
        w.set_instrument(eur);
        CHECK(hub.demand_priority("fx", "EURUSD") == hub::FxDemand);
        w.set_instrument(usd);  // a USD share needs no EUR rate
        CHECK(hub.demand_priority("fx", "EURUSD") == hub::NoDemand);
        w.set_instrument(eur);
        CHECK(hub.demand_priority("fx", "EURUSD") == hub::FxDemand);
    }
    CHECK(hub.demand_priority("fx", "EURUSD") == hub::NoDemand);  // the window closed
}
