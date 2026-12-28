// SPDX-License-Identifier: Apache-2.0
// Built-in indicator fixtures (design §20.4): hand-computed VWAP, volume profile and session-open
// vectors, run in-process and through the plugin ABI.
#include <catch_amalgamated.hpp>

#include <filesystem>
#include <limits>
#include <map>

#include <trading/plugin/host.hpp>

#include "swa_lsf/study.hpp"
#include "swa_macd/study.hpp"
#include "swa_rsi/study.hpp"
#include "swa_session_open/study.hpp"
#include "swa_ma/study.hpp"
#include "swa_volume_profile/study.hpp"
#include "swa_vwap/study.hpp"
#include "test_support.hpp"

using namespace trading;
using Catch::Approx;

namespace {
Timestamp et(int h, int m) {  // 2026-07-01 (EDT, UTC-4)
    return (time::days_from_civil(2026, 7, 1) * 86400 + (h + 4) * 3600 + m * 60) * 1000LL;
}
data::Bar hlc3_bar(Timestamp t, double hlc3, double vol) { return ntf_test::bar(t, hlc3, hlc3, hlc3, hlc3, vol); }
}  // namespace

TEST_CASE("VWAP regular anchor resets at 09:30 ET; extended includes premarket", "[builtin][vwap]") {
    std::vector<data::Bar> bars = {hlc3_bar(et(9, 29), 10, 1), hlc3_bar(et(9, 30), 20, 1), hlc3_bar(et(9, 31), 30, 2)};
    auto si = ntf_test::us_equity();
    auto reg = ntf_test::run_static<VwapStudy>(bars, R"({"anchor":"regular"})", si);
    const auto& r = ntf_test::plot_values(reg, 1);
    REQUIRE(r.size() == 3);
    CHECK(std::isnan(r[0]));
    CHECK(r[1] == Approx(20));
    CHECK(r[2] == Approx(80.0 / 3.0));
    auto ext = ntf_test::run_static<VwapStudy>(bars, R"({"anchor":"extended"})", si);
    const auto& x = ntf_test::plot_values(ext, 1);
    CHECK(x[0] == Approx(10));
    CHECK(x[1] == Approx(15));
    CHECK(x[2] == Approx(22.5));
}

TEST_CASE("VWAP resets on the next trading day", "[builtin][vwap]") {
    const Timestamp day = 86400000LL;
    std::vector<data::Bar> bars = {hlc3_bar(et(9, 30), 10, 1), hlc3_bar(et(9, 31), 20, 1),
                                   hlc3_bar(et(9, 30) + day, 50, 1)};
    auto m = ntf_test::run_static<VwapStudy>(bars, "{}", ntf_test::us_equity());
    const auto& v = ntf_test::plot_values(m, 1);
    CHECK(v[1] == Approx(15));
    CHECK(v[2] == Approx(50));
}

TEST_CASE("VWAP bands use the volume-weighted standard deviation", "[builtin][vwap]") {
    std::vector<data::Bar> bars = {hlc3_bar(et(9, 30), 10, 1), hlc3_bar(et(9, 31), 20, 1)};
    std::string desc;
    auto m = ntf_test::run_static<VwapStudy>(bars, "{}", ntf_test::us_equity(), "1m", &desc);  // band #1 on by default
    // vwap = 15, stdev = 5 -> upper 20, lower 10
    CHECK(ntf_test::plot_values(m, 2)[1] == Approx(20));
    CHECK(ntf_test::plot_values(m, 3)[1] == Approx(10));
    const auto d = Json::parse(desc);
    CHECK(d["fills"].size() == 1);
    CHECK(d["plots"].size() == 7);  // VWAP + three bands, always declared (stable ids)
    // Percentage mode: VWAP +/- multiplier % of VWAP; band #2 switched on with its own multiplier.
    auto p = ntf_test::run_static<VwapStudy>(bars, R"({"bands_mode":"percent","band2":true,"band2_mult":10})", ntf_test::us_equity());
    CHECK(ntf_test::plot_values(p, 2)[1] == Approx(15 * 1.01));
    CHECK(ntf_test::plot_values(p, 4)[1] == Approx(15 * 1.10));
    CHECK(ntf_test::plot_values(p, 5)[1] == Approx(15 * 0.90));
}

TEST_CASE("VWAP week anchor includes every bar of the week and resets on Monday", "[builtin][vwap]") {
    const Timestamp day = 86400000LL;
    // Wed 1 July 08:00 (pre-market) and 09:30, Thu 2 July, then Mon 6 July.
    std::vector<data::Bar> bars = {hlc3_bar(et(8, 0), 10, 1), hlc3_bar(et(9, 30), 20, 1), hlc3_bar(et(9, 30) + day, 30, 2),
                                   hlc3_bar(et(9, 30) + 5 * day, 50, 1)};
    auto m = ntf_test::run_static<VwapStudy>(bars, R"({"anchor":"week"})", ntf_test::us_equity());
    const auto& v = ntf_test::plot_values(m, 1);
    CHECK(v[0] == Approx(10));
    CHECK(v[1] == Approx(15));
    CHECK(v[2] == Approx(22.5));
    CHECK(v[3] == Approx(50));
    auto mo = ntf_test::run_static<VwapStudy>(bars, R"({"anchor":"month"})", ntf_test::us_equity());
    CHECK(ntf_test::plot_values(mo, 1)[3] == Approx((10 + 20 + 60 + 50) / 5.0));  // July throughout
}

TEST_CASE("VWAP takes a bar's own volume-weighted price, also through the plugin interface", "[builtin][vwap][plugin]") {
    // Hourly bars with pre-market shown: 09:00 to 10:00 is only partly in the regular session.
    auto hour = [](int h, double hlc3, double vol, double vwap, double variance) {
        auto b = ntf_test::bar(et(h, 0), hlc3, hlc3, hlc3, hlc3, vol, 3600000);
        b.vwap = Value<double>::of(vwap);
        b.vwap_variance = Value<double>::of(variance);
        return b;
    };
    std::vector<data::Bar> bars = {hour(8, 50, 10, 51, 1), hour(9, 60, 40, 62, 2), hour(10, 70, 10, 71, 4)};
    bars[1].regular_volume = Value<double>::of(30);
    bars[1].regular_vwap = Value<double>::of(63);
    bars[1].regular_variance = Value<double>::of(3);
    const double vwap = (30 * 63 + 10 * 71) / 40.0;
    const double stdev = std::sqrt((30 * (3 + 63 * 63) + 10 * (4 + 71 * 71)) / 40.0 - vwap * vwap);

    const std::string path = std::string(NTF_TEST_PLUGIN_DIR) + "/test_swa_vwap.ntfplugin" NTF_TEST_MODULE_SUFFIX;
    auto mod = plugin::PluginModule::load(path, plugin::TrustDecision{true, "test"});
    REQUIRE(mod);
    EngineConfig ec;
    ec.tzdata_path = NTF_TEST_TZDATA;
    auto engine = Engine::create(ec).value();
    auto prov = std::make_shared<ntf_test::VectorProvider>();
    prov->bars = bars;
    prov->info = ntf_test::us_equity();
    REQUIRE(engine.add_market_data_provider(prov));
    StudyConfig cfg;
    cfg.data_context.provider_id = "test";
    cfg.data_context.symbol = "TEST";
    cfg.data_context.timeframe = Timeframe::minutes(60);
    auto h = plugin::create_plugin_study(engine, mod.value(), cfg);
    REQUIRE(h);
    auto loaded = engine.run_to_completion(h.value());
    REQUIRE(loaded);
    const auto direct = ntf_test::run_static<VwapStudy>(bars, "{}", ntf_test::us_equity(), "1h");
    for (const chart::OutputModel* m : {static_cast<const chart::OutputModel*>(&direct), static_cast<const chart::OutputModel*>(&loaded.value())}) {
        const auto& v = ntf_test::plot_values(*m, 1);
        REQUIRE(v.size() == 3);
        CHECK(std::isnan(v[0]));
        CHECK(v[1] == Approx(63));
        CHECK(v[2] == Approx(vwap));
        CHECK(ntf_test::plot_values(*m, 2)[2] == Approx(vwap + stdev));
    }
    // From the pre-market open the whole bars count.
    const auto ext = ntf_test::run_static<VwapStudy>(bars, R"({"anchor":"extended"})", ntf_test::us_equity(), "1h");
    CHECK(ntf_test::plot_values(ext, 1)[2] == Approx((10 * 51 + 40 * 62 + 10 * 71) / 60.0));
    REQUIRE(engine.destroy_study(h.value()));
    REQUIRE(engine.shutdown());
}

TEST_CASE("MA: one line; the type chooses the average; offset", "[builtin][ma]") {
    std::string desc;
    auto plain = ntf_test::run_static<MaStudy>(ntf_test::closes({1, 2, 3, 4, 5}), R"({"length":2})", {}, "1m", &desc);
    CHECK(ntf_test::plot_values(plain, 1)[4] == Approx(4.5));  // SMA by default
    auto ema = ntf_test::run_static<MaStudy>(ntf_test::closes({1, 2, 3, 4, 5}), R"({"ma_type":"ema","length":2})");
    CHECK(ntf_test::plot_values(ema, 1)[2] == Approx(1.5 + (3 - 1.5) * 2.0 / 3.0));  // seeded with sma(1, 2)
    (void)ntf_test::run_static<MaStudy>(ntf_test::closes({1, 2, 3}), R"({"length":2,"offset":3})", {}, "1m", &desc);
    const auto d = Json::parse(desc);
    CHECK(d["plots"].size() == 1);
    CHECK(d["plots"][0]["offset"] == 3);
    CHECK(d["fills"].empty());
    CHECK(d["inputs"].size() == 4);  // Type, Length, Source, Offset: no smoothing
}

TEST_CASE("RSI marks a regular bullish divergence", "[builtin][rsi]") {
    // Warm-up, a steep fall to 85, a rise, then a choppy fall to a lower low (83) with a higher
    // RSI low, and a rise that confirms the pivot.
    std::vector<double> c;
    double x = 100;
    for (int i = 0; i < 20; ++i) c.push_back(x += 0.5);
    for (int i = 0; i < 15; ++i) c.push_back(x -= 2);
    const double first_low = x;
    for (int i = 0; i < 15; ++i) c.push_back(x += 1);
    for (int i = 0; i < 15; ++i) c.push_back(x += i % 2 == 0 ? -3 : 1);
    REQUIRE(x < first_low);
    for (int i = 0; i < 12; ++i) c.push_back(x += 1);
    auto m = ntf_test::run_static<RsiStudy>(ntf_test::closes(c), R"({"divergence":true})");
    int bull = 0, bear = 0;
    for (const auto& [id, o] : m.drawings)
        if (o.type == chart::ObjectType::Label) (o.text == "Bull" ? bull : bear)++;
    CHECK(bull >= 1);
    CHECK(bear == 0);
    auto off = ntf_test::run_static<RsiStudy>(ntf_test::closes(c), "{}");
    CHECK(off.drawings.empty());
    // One line: smoothing replaces the RSI rather than adding a second line.
    std::string desc;
    auto sm = ntf_test::run_static<RsiStudy>(ntf_test::closes(c), R"({"smooth_type":"sma","smooth_length":3})", {}, "1m", &desc);
    int lines = 0;
    const Json parsed = Json::parse(desc);
    for (const auto& p : parsed["plots"])
        if (p["visible"] == true) ++lines;
    CHECK(lines == 1);
    const auto& raw = ntf_test::plot_values(off, 1);
    const auto& smoothed = ntf_test::plot_values(sm, 1);
    const std::size_t i = raw.size() - 1;
    CHECK(smoothed[i] == Approx((raw[i] + raw[i - 1] + raw[i - 2]) / 3));
}

TEST_CASE("Volume profile POC and value area", "[builtin][profile]") {
    std::vector<data::Bar> bars = {ntf_test::bar(et(9, 30), 1, 10, 0, 9, 10), ntf_test::bar(et(9, 31), 6, 6, 4, 4, 10)};
    auto m = ntf_test::run_static<VolumeProfileStudy>(bars, R"({"rows":5,"value_area":70})", ntf_test::us_equity());
    REQUIRE(m.histograms.size() == 1);
    const auto& s = m.histograms.begin()->second.spec;
    REQUIRE(s.rows.size() == 5);
    CHECK(s.rows[0].value_a == Approx(2));
    CHECK(s.rows[2].value_a == Approx(2));
    CHECK(s.rows[2].value_b == Approx(10));
    REQUIRE(s.poc_price.has_value());
    CHECK(s.poc_price.value() == Approx(5));
    CHECK(s.value_area_low.value() == Approx(4));
    CHECK(s.value_area_high.value() == Approx(8));
    CHECK(s.time_start == et(9, 30));
    CHECK(s.time_end == et(16, 0));
    // Delta: up minus down per row; the POC still comes from total volume.
    auto d = ntf_test::run_static<VolumeProfileStudy>(bars, R"({"rows":5,"volume":"delta"})", ntf_test::us_equity());
    const auto& ds = d.histograms.begin()->second.spec;
    CHECK(ds.rows[2].value_a == Approx(0));
    CHECK(ds.rows[2].value_b == Approx(8));
    CHECK(ds.poc_price.value() == Approx(5));
    // Ticks Per Row: 100 ticks of 0.01 = 1.0 per row over the 0-10 range.
    auto t = ntf_test::run_static<VolumeProfileStudy>(bars, R"({"rows_layout":"ticks","rows":100})", ntf_test::us_equity());
    CHECK(t.histograms.begin()->second.spec.rows.size() == 10);
}

TEST_CASE("Session open levels draw a line and label per session", "[builtin][session_open]") {
    const Timestamp day = 86400000LL;
    std::vector<data::Bar> bars;
    for (int d = 0; d < 6; ++d)
        for (int k = 0; k < 3; ++k) bars.push_back(ntf_test::bar(et(9, 30 + k) + d * day, 100 + d, 101 + d, 99 + d, 100 + d));
    // 2026-07-01 is a Wednesday: days 3 and 4 are the weekend (no session), so 4 sessions exist.
    auto m = ntf_test::run_static<SessionOpenStudy>(bars, R"({"previous":1})", ntf_test::us_equity());
    // previous = 1 keeps the current and one earlier session: 2 lines + 2 labels.
    CHECK(m.drawings.size() == 4);
    bool found = false;
    for (const auto& [id, o] : m.drawings)
        if (o.type == chart::ObjectType::Line && o.points[0].price == 105) found = true;
    CHECK(found);
    // Extend latest: only the newest level reaches to the right edge.
    auto x = ntf_test::run_static<SessionOpenStudy>(bars, R"({"previous":1,"extend_latest":true,"label":false})", ntf_test::us_equity());
    REQUIRE(x.drawings.size() == 2);
    int extended = 0;
    for (const auto& [id, o] : x.drawings)
        if (o.extension == 2) {
            ++extended;
            CHECK(o.points[0].price == 105);
        }
    CHECK(extended == 1);
}

TEST_CASE("plugin ABI round trip matches the in-process study", "[plugin]") {
    const std::string path = std::string(NTF_TEST_PLUGIN_DIR) + "/test_swa_ma.ntfplugin" NTF_TEST_MODULE_SUFFIX;
    REQUIRE(std::filesystem::exists(path));
    auto mod = plugin::PluginModule::load(path, plugin::TrustDecision{true, "test"});
    REQUIRE(mod);
    CHECK(mod.value().name() == "swa.ma");
    auto desc = Json::parse(mod.value().descriptor_json());
    CHECK(desc["profile"] == "indicator");

    auto bars = ntf_test::closes({1, 2, 3, 4, 5, 6, 7, 8, 9, 10});
    auto engine = Engine::create(EngineConfig{}).value();
    auto prov = std::make_shared<ntf_test::VectorProvider>();
    prov->bars = bars;
    REQUIRE(engine.add_market_data_provider(prov));
    StudyConfig cfg;
    cfg.data_context.provider_id = "test";
    cfg.data_context.symbol = "TEST";
    cfg.data_context.timeframe = Timeframe::minutes(1);
    cfg.input_overrides_json = R"({"length": 3})";
    auto h = plugin::create_plugin_study(engine, mod.value(), cfg);
    REQUIRE(h);
    auto model = engine.run_to_completion(h.value());
    REQUIRE(model);
    const auto& v = ntf_test::plot_values(model.value(), 1);
    auto ref = ntf_test::run_static<MaStudy>(bars, R"({"length": 3})");
    const auto& rv = ntf_test::plot_values(ref, 1);
    REQUIRE(v.size() == rv.size());
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (std::isnan(rv[i])) CHECK(std::isnan(v[i]));
        else CHECK(v[i] == Approx(rv[i]));
    }
    CHECK(mod.value().use_count() >= 1);
    REQUIRE(engine.destroy_study(h.value()));
    REQUIRE(engine.shutdown());
}

TEST_CASE("a missing bar crosses the plugin interface and gives the same values in-process", "[plugin][missing]") {
    const std::string path = std::string(NTF_TEST_PLUGIN_DIR) + "/test_swa_ma.ntfplugin" NTF_TEST_MODULE_SUFFIX;
    auto mod = plugin::PluginModule::load(path, plugin::TrustDecision{true, "test"});
    REQUIRE(mod);
    auto bars = ntf_test::closes({1, 2, 3, 4, 5, 6, 7, 8, 9, 10});
    bars[4] = data::Bar::missing_slot(bars[4].time_open, bars[4].time_close);
    auto engine = Engine::create(EngineConfig{}).value();
    auto prov = std::make_shared<ntf_test::VectorProvider>();
    prov->bars = bars;
    REQUIRE(engine.add_market_data_provider(prov));
    StudyConfig cfg;
    cfg.data_context.provider_id = "test";
    cfg.data_context.symbol = "TEST";
    cfg.data_context.timeframe = Timeframe::minutes(1);
    cfg.input_overrides_json = R"({"length": 3})";
    auto h = plugin::create_plugin_study(engine, mod.value(), cfg);
    REQUIRE(h);
    auto model = engine.run_to_completion(h.value());
    REQUIRE(model);
    const auto& v = ntf_test::plot_values(model.value(), 1);
    REQUIRE(v.size() == 10);
    // SMA(3): no value while the window holds the missing slot (indices 4, 5, 6).
    CHECK(v[3] == Approx(3.0));
    CHECK(std::isnan(v[4]));
    CHECK(std::isnan(v[5]));
    CHECK(std::isnan(v[6]));
    CHECK(v[7] == Approx(7.0));
    auto ref = ntf_test::run_static<MaStudy>(bars, R"({"length": 3})");
    const auto& rv = ntf_test::plot_values(ref, 1);
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (std::isnan(rv[i])) CHECK(std::isnan(v[i]));
        else CHECK(v[i] == Approx(rv[i]));
    }
    REQUIRE(engine.destroy_study(h.value()));
    REQUIRE(engine.shutdown());
}

TEST_CASE("plugin realtime updates replace the provisional bar", "[plugin]") {
    const std::string path = std::string(NTF_TEST_PLUGIN_DIR) + "/test_swa_ma.ntfplugin" NTF_TEST_MODULE_SUFFIX;
    auto mod = plugin::PluginModule::load(path, plugin::TrustDecision{true, "test"});
    REQUIRE(mod);
    auto st = plugin::make_plugin_study(mod.value());
    REQUIRE(st);
    auto& s = *st.value();
    Json cfg;
    cfg["inputs"] = {{"length", 2}};
    cfg["context"] = data::DataContext{}.to_json();
    cfg["symbol_info"] = data::SymbolInfo{}.to_json();
    cfg["engine"] = {{"tzdata_path", NTF_TEST_TZDATA}};
    REQUIRE(s.configure(cfg.dump()));
    std::vector<chart::OutputEvent> out;
    runtime::InputEvent ev;
    ev.type = runtime::InputEventType::BarClose;
    ev.flags = runtime::kEventLastHistoryBar;
    ev.bar = ntf_test::bar(0, 1, 1, 1, 1);
    REQUIRE(s.on_event(ev, out));
    ev.type = runtime::InputEventType::BarOpen;
    ev.flags = runtime::kEventRealtime;
    ev.bar = ntf_test::bar(60000, 3, 3, 3, 3);
    REQUIRE(s.on_event(ev, out));
    ev.type = runtime::InputEventType::BarUpdate;
    ev.bar = ntf_test::bar(60000, 3, 5, 3, 5);
    REQUIRE(s.on_event(ev, out));
    ev.type = runtime::InputEventType::BarClose;
    REQUIRE(s.on_event(ev, out));
    chart::OutputModel m;
    for (const auto& e : out) m.apply(e);
    const auto& v = ntf_test::plot_values(m, 1);
    REQUIRE(v.size() == 2);
    CHECK(v[1] == Approx(3));  // sma(2) of 1 and 5
    CHECK_FALSE(m.provisional);
}

TEST_CASE("LSF fits a straight line over the last N bars of its source", "[builtin][lsf]") {
    // A straight series: the fit is the series itself over the window.
    std::vector<double> cs;
    for (int i = 0; i < 50; ++i) cs.push_back(100 + 2.0 * i);
    auto bars = ntf_test::closes(cs);
    auto m = ntf_test::run_static<LsfStudy>(bars, R"({"length":20})");
    REQUIRE(m.drawings.size() == 1);
    const auto& line = m.drawings.begin()->second;
    CHECK(line.type == chart::ObjectType::Line);
    REQUIRE(line.points.size() == 2);
    CHECK(line.points[0].time == bars[30].time_open);  // the window's first bar
    CHECK(line.points[1].time == bars[49].time_open);  // the newest bar
    CHECK(line.points[0].price == Approx(160.0));
    CHECK(line.points[1].price == Approx(198.0));
    CHECK(line.extension == 0);

    // Scattered points: the ordinary least-squares answer.
    // x = 0..4, y = 1, 3, 2, 5, 4: slope 0.8, intercept 1.4 -> 1.4 at the first bar, 4.6 at the last.
    auto s = ntf_test::run_static<LsfStudy>(ntf_test::closes({9, 9, 1, 3, 2, 5, 4}), R"({"length":5})");
    REQUIRE(s.drawings.size() == 1);
    const auto& sl = s.drawings.begin()->second;
    CHECK(sl.points[0].price == Approx(1.4));
    CHECK(sl.points[1].price == Approx(4.6));

    // The source input chooses the series: highs 1 above the closes move the line up by 1.
    std::vector<data::Bar> hi;
    for (int i = 0; i < 10; ++i) hi.push_back(ntf_test::bar(1700000000000LL + i * 60000LL, 10 + i, 11 + i, 9 + i, 10 + i, 100, 60000));
    auto h = ntf_test::run_static<LsfStudy>(hi, R"({"length":10,"source":"high"})");
    REQUIRE(h.drawings.size() == 1);
    CHECK(h.drawings.begin()->second.points[1].price == Approx(20.0));

    // A gap is left out of the fit but keeps its place: the line still runs through the other points.
    auto g = bars;
    g[45] = data::Bar::missing_slot(g[45].time_open, g[45].time_close);
    auto gm = ntf_test::run_static<LsfStudy>(g, R"({"length":20})");
    REQUIRE(gm.drawings.size() == 1);
    CHECK(gm.drawings.begin()->second.points[0].price == Approx(160.0));
    CHECK(gm.drawings.begin()->second.points[1].price == Approx(198.0));

    // Style: colour, width, line style and extending to the right.
    auto st = ntf_test::run_static<LsfStudy>(bars, R"({"length":20,"line_style":"dashed","width":3,"extend":true,"color":"#ff0000"})");
    REQUIRE(st.drawings.size() == 1);
    const auto& sd = st.drawings.begin()->second;
    CHECK(sd.style == 2);      // NTF_LINE_DASHED (1-based)
    CHECK(sd.extension == 2);  // right
    CHECK(sd.line_width == Approx(3.0));

    // Fewer bars than the window: the fit uses what there is.
    auto few = ntf_test::run_static<LsfStudy>(ntf_test::closes({1, 2, 3}), R"({"length":100})");
    REQUIRE(few.drawings.size() == 1);
    CHECK(few.drawings.begin()->second.points[0].price == Approx(1.0));
    CHECK(few.drawings.begin()->second.points[1].price == Approx(3.0));
    // One bar: nothing to fit.
    CHECK(ntf_test::run_static<LsfStudy>(ntf_test::closes({1}), R"({"length":10})").drawings.empty());
}

TEST_CASE("LSF through the plugin interface draws the same line", "[plugin][lsf]") {
    const std::string path = std::string(NTF_TEST_PLUGIN_DIR) + "/test_swa_lsf.ntfplugin" NTF_TEST_MODULE_SUFFIX;
    REQUIRE(std::filesystem::exists(path));
    auto mod = plugin::PluginModule::load(path, plugin::TrustDecision{true, "test"});
    REQUIRE(mod);
    CHECK(mod.value().name() == "swa.lsf");
    std::vector<double> cs;
    for (int i = 0; i < 30; ++i) cs.push_back(50 - 0.5 * i);
    auto engine = Engine::create(EngineConfig{}).value();
    auto prov = std::make_shared<ntf_test::VectorProvider>();
    prov->bars = ntf_test::closes(cs);
    REQUIRE(engine.add_market_data_provider(prov));
    StudyConfig cfg;
    cfg.data_context.provider_id = "test";
    cfg.data_context.symbol = "TEST";
    cfg.data_context.timeframe = Timeframe::minutes(1);
    cfg.input_overrides_json = R"({"length": 10})";
    auto h = plugin::create_plugin_study(engine, mod.value(), cfg);
    REQUIRE(h);
    auto model = engine.run_to_completion(h.value());
    REQUIRE(model);
    REQUIRE(model.value().drawings.size() == 1);
    const auto& l = model.value().drawings.begin()->second;
    REQUIRE(l.points.size() == 2);
    CHECK(l.points[0].price == Approx(50 - 0.5 * 20));
    CHECK(l.points[1].price == Approx(50 - 0.5 * 29));
}

namespace {
// Plot ids by title, from the study's descriptor.
std::map<std::string, std::uint64_t> plot_ids(const std::string& descriptor) {
    std::map<std::string, std::uint64_t> ids;
    auto d = chart::StudyDescriptor::from_json(Json::parse(descriptor));
    REQUIRE(d);
    for (const auto& p : d.value().plots) ids[p.title] = p.id.value();
    return ids;
}
// Reference MACD: SMA-seeded EMAs, SMA signal.
struct RefMacd {
    std::vector<double> macd, signal, hist;
};
RefMacd ref_macd(const std::vector<double>& x, int fast, int slow, int sig) {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    auto ema = [&](int n) {
        std::vector<double> out(x.size(), nan);
        double sum = 0;
        for (std::size_t i = 0; i < x.size(); ++i) {
            if (int(i) < n) {
                sum += x[i];
                if (int(i) == n - 1) out[i] = sum / n;
            } else {
                const double a = 2.0 / (n + 1);
                out[i] = a * x[i] + (1 - a) * out[i - 1];
            }
        }
        return out;
    };
    const auto f = ema(fast), s = ema(slow);
    RefMacd r;
    r.macd.assign(x.size(), nan);
    r.signal.assign(x.size(), nan);
    r.hist.assign(x.size(), nan);
    for (std::size_t i = 0; i < x.size(); ++i) r.macd[i] = f[i] - s[i];
    for (std::size_t i = 0; i < x.size(); ++i) {
        if (i + 1 < std::size_t(sig) || std::isnan(r.macd[i + 1 - std::size_t(sig)])) continue;
        double sum = 0;
        for (int k = 0; k < sig; ++k) sum += r.macd[i - std::size_t(k)];
        r.signal[i] = sum / sig;
        r.hist[i] = r.macd[i] - r.signal[i];
    }
    return r;
}
std::vector<double> wave(int n) {
    std::vector<double> cs;
    for (int i = 0; i < n; ++i) cs.push_back(100 + 10 * std::sin(i / 6.0) + 0.05 * i);
    return cs;
}
}  // namespace

TEST_CASE("MACD: lines, signal and histogram match a reference; four colours; cross dots", "[builtin][macd]") {
    const auto cs = wave(160);
    std::string desc;
    auto m = ntf_test::run_static<MacdStudy>(ntf_test::closes(cs), R"({"fast":12,"slow":26,"signal":9})", {}, "1m", &desc);
    const auto ids = plot_ids(desc);
    REQUIRE(ids.count("MACD"));
    REQUIRE(ids.count("Signal Line"));
    REQUIRE(ids.count("Histogram"));
    REQUIRE(ids.count("Cross"));
    REQUIRE(ids.count("0 Line"));
    const auto ref = ref_macd(cs, 12, 26, 9);
    const auto& mv = ntf_test::plot_values(m, ids.at("MACD"));
    const auto& sv = ntf_test::plot_values(m, ids.at("Signal Line"));
    const auto& hv = ntf_test::plot_values(m, ids.at("Histogram"));
    REQUIRE(mv.size() == cs.size());
    CHECK(std::isnan(mv[24]));  // the slow EMA needs 26 bars
    CHECK(mv[25] == Approx(ref.macd[25]));
    CHECK(std::isnan(sv[32]));
    for (std::size_t i = 33; i < cs.size(); ++i) {
        CHECK(mv[i] == Approx(ref.macd[i]).margin(1e-9));
        CHECK(sv[i] == Approx(ref.signal[i]).margin(1e-9));
        CHECK(hv[i] == Approx(ref.hist[i]).margin(1e-9));
    }
    // Histogram colours: rising/falling above/below zero.
    const auto& hp = m.plots.at(ids.at("Histogram"));
    REQUIRE(hp.colors.size() == cs.size());
    int seen[4] = {0, 0, 0, 0};
    for (std::size_t i = 34; i < cs.size(); ++i) {
        const double h = hv[i], p = hv[i - 1];
        std::uint32_t want = 0;
        int which = 0;
        if (h > 0 && h > p) want = Color::rgb(0, 255, 255).packed(), which = 0;
        else if (h > 0 && h < p) want = Color::rgb(0, 0, 255).packed(), which = 1;
        else if (h <= 0 && h < p) want = Color::rgb(255, 0, 0).packed(), which = 2;
        else if (h <= 0 && h > p) want = Color::rgb(128, 0, 0).packed(), which = 3;
        else continue;
        CHECK(hp.colors[i] == want);
        ++seen[which];
    }
    for (int c : seen) CHECK(c > 0);  // the wave goes through all four states
    // MACD colour: lime at or above the signal, red below. Cross dots sit on the signal line.
    const auto& mp = m.plots.at(ids.at("MACD"));
    const auto& xv = ntf_test::plot_values(m, ids.at("Cross"));
    int crosses = 0;
    for (std::size_t i = 34; i < cs.size(); ++i) {
        CHECK(mp.colors[i] == (mv[i] >= sv[i] ? Color::rgb(0, 255, 0) : Color::rgb(255, 0, 0)).packed());
        const bool cross = (mv[i] - sv[i] > 0) != (mv[i - 1] - sv[i - 1] > 0);
        if (cross) {
            ++crosses;
            CHECK(xv[i] == Approx(sv[i]));
        } else {
            CHECK(std::isnan(xv[i]));
        }
    }
    CHECK(crosses >= 4);

    // Display switches: no lines, no dots, one-colour histogram.
    std::string d2;
    auto off = ntf_test::run_static<MacdStudy>(ntf_test::closes(cs),
                                               R"({"show_lines":false,"show_dots":false,"histogram_4_colors":false})", {}, "1m", &d2);
    const auto ids2 = plot_ids(d2);
    for (double v : ntf_test::plot_values(off, ids2.at("MACD"))) CHECK(std::isnan(v));
    for (double v : ntf_test::plot_values(off, ids2.at("Cross"))) CHECK(std::isnan(v));
    const auto& hp2 = off.plots.at(ids2.at("Histogram"));
    CHECK(hp2.colors[100] == Color::rgb(128, 128, 128).packed());
    CHECK(ntf_test::plot_values(off, ids2.at("Histogram"))[100] == Approx(ref.hist[100]).margin(1e-9));
}

TEST_CASE("MACD on a higher timeframe develops with the chart bars and ends each hour on the hourly values", "[builtin][macd]") {
    // 15-minute bars, aligned to the hour (no session hours: clock-aligned buckets).
    const std::int64_t t0 = 1700000000000LL / 3600000 * 3600000;
    const auto hourly = wave(60);
    std::vector<data::Bar> bars;
    for (std::size_t hr = 0; hr < hourly.size(); ++hr)
        for (int q = 0; q < 4; ++q) {
            // Each hour's last quarter closes at the hourly close; the others nearby.
            const double c = q == 3 ? hourly[hr] : hourly[hr] + (q - 1.5);
            bars.push_back(ntf_test::bar(t0 + std::int64_t(hr) * 3600000 + q * 900000LL, c, c + 1, c - 1, c, 100, 900000));
        }
    std::string desc;
    auto m = ntf_test::run_static<MacdStudy>(bars, R"({"timeframe":"60"})", {}, "15m", &desc);
    const auto ids = plot_ids(desc);
    const auto ref = ref_macd(hourly, 12, 26, 9);
    const auto& mv = ntf_test::plot_values(m, ids.at("MACD"));
    const auto& sv = ntf_test::plot_values(m, ids.at("Signal Line"));
    REQUIRE(mv.size() == bars.size());
    for (std::size_t hr = 34; hr < hourly.size(); ++hr) {
        const std::size_t last = hr * 4 + 3;  // the hour's last quarter: the hour is complete
        CHECK(mv[last] == Approx(ref.macd[hr]).margin(1e-9));
        CHECK(sv[last] == Approx(ref.signal[hr]).margin(1e-9));
        // Earlier quarters use only what had happened by then (the hour's close so far).
        std::vector<double> sofar(hourly.begin(), hourly.begin() + std::ptrdiff_t(hr) + 1);
        sofar.back() = hourly[hr] + (1 - 1.5);
        CHECK(mv[hr * 4 + 1] == Approx(ref_macd(sofar, 12, 26, 9).macd[hr]).margin(1e-9));
    }
}

TEST_CASE("MACD through the plugin interface matches the in-process study", "[plugin][macd]") {
    const std::string path = std::string(NTF_TEST_PLUGIN_DIR) + "/test_swa_macd.ntfplugin" NTF_TEST_MODULE_SUFFIX;
    REQUIRE(std::filesystem::exists(path));
    auto mod = plugin::PluginModule::load(path, plugin::TrustDecision{true, "test"});
    REQUIRE(mod);
    CHECK(mod.value().name() == "swa.macd");
    const auto cs = wave(120);
    auto engine = Engine::create(EngineConfig{}).value();
    auto prov = std::make_shared<ntf_test::VectorProvider>();
    prov->bars = ntf_test::closes(cs);
    REQUIRE(engine.add_market_data_provider(prov));
    StudyConfig cfg;
    cfg.data_context.provider_id = "test";
    cfg.data_context.symbol = "TEST";
    cfg.data_context.timeframe = Timeframe::minutes(1);
    auto h = plugin::create_plugin_study(engine, mod.value(), cfg);
    REQUIRE(h);
    auto model = engine.run_to_completion(h.value());
    REQUIRE(model);
    std::string desc;
    auto local = ntf_test::run_static<MacdStudy>(ntf_test::closes(cs), "{}", {}, "1m", &desc);
    const auto ids = plot_ids(desc);
    for (const char* t : {"MACD", "Signal Line", "Histogram"}) {
        const auto& a = ntf_test::plot_values(model.value(), ids.at(t));
        const auto& b = ntf_test::plot_values(local, ids.at(t));
        REQUIRE(a.size() == b.size());
        for (std::size_t i = 0; i < a.size(); ++i) {
            if (std::isnan(b[i])) CHECK(std::isnan(a[i]));
            else CHECK(a[i] == Approx(b[i]));
        }
    }
    CHECK(model.value().plots.at(ids.at("Histogram")).colors == local.plots.at(ids.at("Histogram")).colors);
}
