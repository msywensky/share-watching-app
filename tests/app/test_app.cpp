// SPDX-License-Identifier: Apache-2.0
// SWA unit and integration tests (design §20). Synthetic fixtures only (P21).
#include <catch_amalgamated.hpp>

#include <QApplication>
#include <QDir>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QHostAddress>
#include <QStandardItemModel>
#include <QWebSocket>
#include <QWebSocketServer>
#include <QEventLoop>
#include <QFileInfo>
#include <QPushButton>
#include <QLineEdit>
#include <QTimeZone>
#include <QSpinBox>
#include <QCheckBox>
#include <QColorDialog>
#include <QDateTimeEdit>
#include <QDoubleSpinBox>
#include <QTabWidget>
#include <QToolButton>
#include <QTemporaryDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMouseEvent>
#include <QTimer>
#include <QHeaderView>
#include <QTableWidget>
#include <QTreeWidget>
#include <QUrlQuery>

#include "app/live.hpp"
#include "base/base.hpp"
#include "chart/chart_types.hpp"
#include "chart/chart_view.hpp"
#include "demo/demo.hpp"
#include "eodhd/eodhd.hpp"
#include "fx/fx.hpp"
#include "history/history.hpp"
#include "history/transforms.hpp"
#include "hub/hub.hpp"
#include "market/market.hpp"
#include "portfolio/portfolio.hpp"
#include "scripting/scripting.hpp"
#include "sources/sources.hpp"
#include "store/stores.hpp"
#include "indicators/indicators.hpp"
#include "ui/chart_window.hpp"
#include "ui/dialogs.hpp"

using namespace swa;
using Catch::Approx;

namespace {
Millis utc(int y, int m, int d, int h = 0, int mi = 0) {
    return QDateTime(QDate(y, m, d), QTime(h, mi), QTimeZone::UTC).toMSecsSinceEpoch();
}
BarRec bar(Millis t, double o, double h, double l, double c, double v = 100, qint64 len = 60000) {
    BarRec b;
    b.t = t;
    b.t_end = t + len;
    b.o = o;
    b.h = h;
    b.l = l;
    b.c = c;
    b.v = v;
    return b;
}
struct TempStores {
    QTemporaryDir dir;
    std::unique_ptr<store::MarketStore> market = store::MarketStore::open(dir.path() + "/market.db");
    std::unique_ptr<store::UserStore> user = store::UserStore::open(dir.path() + "/user.db");
};
void spin(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}
}  // namespace

TEST_CASE("coverage subtraction and range splitting", "[history]") {
    using history::Range;
    auto m = history::subtract({0, 100}, {{10, 20}, {15, 40}, {60, 70}});
    REQUIRE(m.size() == 3);
    CHECK(m[0] == Range{0, 10});
    CHECK(m[1] == Range{40, 60});
    CHECK(m[2] == Range{70, 100});
    CHECK(history::subtract({0, 100}, {{0, 100}}).isEmpty());
    auto s = history::split_range({0, 250}, 100);
    REQUIRE(s.size() == 3);
    CHECK(s[2] == Range{200, 250});
}

TEST_CASE("source selection follows design 6.4", "[history]") {
    bool clock = false;
    QString notice;
    CHECK(history::choose_source(Interval::M2, 30, true, clock, notice) == SourceInterval::M1);
    CHECK(history::choose_source(Interval::M15, 60, true, clock, notice) == SourceInterval::M1);
    CHECK(history::choose_source(Interval::M15, 300, true, clock, notice) == SourceInterval::M5);
    CHECK(history::choose_source(Interval::H4, 365, true, clock, notice) == SourceInterval::M5);
    CHECK_FALSE(clock);
    CHECK(history::choose_source(Interval::H4, 2000, true, clock, notice) == SourceInterval::H1);
    CHECK(clock);
    CHECK(history::choose_source(Interval::W1, 9000, true, clock, notice) == SourceInterval::D1);
}

TEST_CASE("session-anchored aggregation splits at segment boundaries", "[history]") {
    trading::time::TzDatabase db(SWA_TEST_TZDATA);
    auto si = market::builtin_sessions("US");
    trading::time::SessionCalendar cal(db.get("America/New_York").value(), si.regular);
    // 2026-07-01 09:30..10:14 EDT = 13:30..14:14 UTC, 45 one-minute bars.
    QVector<BarRec> src;
    for (int k = 0; k < 45; ++k) src.push_back(bar(utc(2026, 7, 1, 13, 30) + k * 60000LL, 10 + k, 11 + k, 9 + k, 10.5 + k, 1));
    auto out = history::aggregate_intraday(src, 45, cal, false, nullptr);
    REQUIRE(out.size() == 1);
    CHECK(out[0].t == utc(2026, 7, 1, 13, 30));
    CHECK(out[0].o == 10);
    CHECK(out[0].c == Approx(54.5));
    CHECK(out[0].h == 55);
    CHECK(out[0].v == 45);
    // Premarket bars are dropped by the regular-session filter.
    QVector<BarRec> pre = {bar(utc(2026, 7, 1, 12, 0), 1, 1, 1, 1)};
    CHECK(history::filter_session(pre, cal).isEmpty());
}

TEST_CASE("weekly and monthly aggregation", "[history]") {
    QVector<BarRec> d;
    for (int k = 0; k < 10; ++k) d.push_back(bar(utc(2026, 6, 29) + k * 86400000LL, 100 + k, 101 + k, 99 + k, 100.5 + k, 10, 86400000));
    auto w = history::aggregate_calendar(d, true, nullptr);  // 2026-06-29 is a Monday
    REQUIRE(w.size() == 2);
    CHECK(w[0].o == 100);
    CHECK(w[0].c == Approx(106.5));
    auto m = history::aggregate_calendar(d, false, nullptr);
    REQUIRE(m.size() == 2);  // June and July
}

TEST_CASE("split adjustment divides prices and multiplies volume", "[history]") {
    QVector<BarRec> b = {bar(0, 100, 100, 100, 100, 10), bar(10, 50, 50, 50, 50, 20)};
    history::apply_splits(b, {{5, 2.0}});
    CHECK(b[0].c == 50);
    CHECK(b[0].v == 20);
    CHECK(b[1].c == 50);
}

TEST_CASE("Heikin Ashi, Renko and Kagi transforms", "[chart]") {
    QVector<BarRec> b = {bar(0, 10, 12, 9, 11), bar(60000, 11, 13, 10, 12)};
    auto ha = history::heikin_ashi(b);
    CHECK(ha[0].c == Approx((10 + 12 + 9 + 11) / 4.0));
    CHECK(ha[0].o == Approx((10 + 11) / 2.0));
    CHECK(ha[1].o == Approx((ha[0].o + ha[0].c) / 2.0));
    QVector<BarRec> rise;
    for (int k = 0; k < 10; ++k) rise.push_back(bar(k * 60000LL, 10 + k, 10 + k, 10 + k, 10 + k));
    history::RenkoOptions ro;
    ro.box = 2;
    auto bricks = history::renko(rise, ro);
    REQUIRE(bricks.size() == 4);
    CHECK(bricks[0].c - bricks[0].o == 2);
    history::KagiOptions ko;
    ko.reversal = 2;
    QVector<BarRec> zig = {bar(0, 10, 10, 10, 10), bar(1, 14, 14, 14, 14), bar(2, 11, 11, 11, 11), bar(3, 16, 16, 16, 16)};
    auto k = history::kagi(zig, ko);
    REQUIRE(k.size() >= 2);
    CHECK(k[0].c == 14);
}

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

TEST_CASE("portfolio FIFO and average cost", "[portfolio]") {
    auto txn = [](QString type, double units, double price, double fee, int day) {
        store::TxnRow t;
        t.type = type;
        t.symbol = "DEMO1.US";
        t.currency = "USD";
        t.units = units;
        t.price = price;
        t.fee = fee;
        t.fx_rate = 1.0;
        t.date = utc(2026, 1, day);
        return t;
    };
    QVector<store::TxnRow> tx = {txn("buy", 10, 100, 0, 2), txn("buy", 10, 200, 0, 3), txn("sell", 10, 300, 0, 4)};
    auto price = [](const portfolio::Position&, QString*) { return std::pair<double, double>{250.0, 240.0}; };
    auto fx_now = [](const QString&, const QString&) { return 1.0; };
    auto fx_at = [](const QString&, const QString&, Millis) { return 1.0; };
    portfolio::EngineOptions fifo{"USD", true, true, false};
    auto v = portfolio::compute(tx, fifo, price, fx_now, fx_at);
    REQUIRE(v.positions.size() == 1);
    CHECK(v.summary.realised == Approx(2000));  // sold the 100-cost lot at 300
    CHECK(v.positions[0].units == 10);
    CHECK(v.positions[0].cost_base == Approx(2000));
    CHECK(v.summary.unrealised == Approx(500));
    CHECK(v.summary.day_change == Approx(100));
    portfolio::EngineOptions avg{"USD", false, true, false};
    auto a = portfolio::compute(tx, avg, price, fx_now, fx_at);
    CHECK(a.summary.realised == Approx(1500));  // average cost 150
    CHECK(a.positions[0].cost_base == Approx(1500));
    // Cash ledger: -1000 -2000 +3000.
    CHECK(v.summary.cash_by_currency["USD"] == Approx(0));
    // Validation rejects selling more than held.
    CHECK_FALSE(portfolio::validate(tx, txn("sell", 50, 1, 0, 5), fifo).isEmpty());
    CHECK(portfolio::validate(tx, txn("sell", 5, 1, 0, 5), fifo).isEmpty());
}

TEST_CASE("portfolio converts GBX prices and splits lots", "[portfolio]") {
    store::TxnRow b;
    b.type = "buy";
    b.symbol = "DEMOUK.LSE";
    b.currency = "GBX";
    b.units = 100;
    b.price = 2000;  // pence
    b.fx_rate = 1.0;  // GBP -> GBP
    b.date = utc(2026, 1, 2);
    store::TxnRow sp = b;
    sp.type = "split";
    sp.split_ratio = 2;
    sp.date = utc(2026, 2, 1);
    auto price = [](const portfolio::Position&, QString*) { return std::pair<double, double>{1100.0, kNaN}; };
    auto fx_now = [](const QString& from, const QString&) { return fx::major_factor(from); };
    auto fx_at = [](const QString& from, const QString&, Millis) { return fx::major_factor(from); };
    auto v = portfolio::compute({b, sp}, portfolio::EngineOptions{"GBP", true, true, false}, price, fx_now, fx_at);
    REQUIRE(v.positions.size() == 1);
    CHECK(v.positions[0].units == 200);
    CHECK(v.positions[0].cost_base == Approx(2000));             // GBP
    CHECK(v.positions[0].market_value_base == Approx(2200));     // 200 x 11.00 GBP
    CHECK(v.summary.cash_by_currency["GBP"] == Approx(-2000));
}

TEST_CASE("ISIN, SEDOL and CUSIP check digits", "[market]") {
    CHECK(market::valid_isin("US0378331005"));
    CHECK(market::valid_isin("IE00B3RBWM25"));
    CHECK_FALSE(market::valid_isin("US0378331006"));
    CHECK(market::valid_sedol("0263494"));
    CHECK(market::valid_cusip("037833100"));
}

TEST_CASE("suffix aliases and wildcard search", "[market]") {
    TempStores s;
    QTemporaryDir d;
    QFile f(d.path() + "/aliases.json");
    REQUIRE(f.open(QIODevice::WriteOnly));
    f.write(R"({"aliases":{".L":"LSE",".DE":"XETRA"}})");
    f.close();
    market::InstrumentMaster master(*s.market, d.path() + "/aliases.json");
    Instrument a;
    a.code = "VWRL";
    a.exchange = "LSE";
    a.name = "Vanguard FTSE All-World UCITS ETF Distributing (synthetic test)";
    a.currency = "GBX";
    master.ensure(a);
    Instrument b;
    b.code = "VWRP";
    b.exchange = "LSE";
    b.name = "Vanguard FTSE All-World UCITS ETF Accumulating (synthetic test)";
    master.ensure(b);
    CHECK(master.normalise("vwrl.l") == "VWRL.LSE");
    auto r = master.resolve("VWRL.L");
    REQUIRE(r);
    CHECK(r->exchange == "LSE");
    CHECK(s.market->search("VWR?", 10).size() == 2);
    CHECK(s.market->search("Vanguard FTSE All-World*", 10).size() == 2);
    CHECK(s.market->search("*Distributing*", 10).size() == 1);
    CHECK(s.market->search("vanguard accum", 10).size() == 1);  // FTS5 prefix words
}

TEST_CASE("store replaces provisional bars with final ones and never the reverse", "[store]") {
    TempStores s;
    Instrument in;
    in.code = "T";
    in.exchange = "US";
    const auto id = s.market->upsert_instrument(in);
    BarRec p = bar(1000, 1, 2, 0.5, 1.5);
    p.status = 1;
    s.market->write_bars(id, SourceInterval::M1, {p});
    BarRec f = bar(1000, 1, 3, 0.5, 2.5);
    f.status = 0;
    s.market->write_bars(id, SourceInterval::M1, {f});
    BarRec p2 = bar(1000, 9, 9, 9, 9);
    p2.status = 1;
    s.market->write_bars(id, SourceInterval::M1, {p2});
    auto bars = s.market->read_bars(id, SourceInterval::M1, 0, 10000);
    REQUIRE(bars.size() == 1);
    CHECK(bars[0].c == 2.5);
    CHECK(bars[0].status == 0);
    s.market->add_coverage(id, SourceInterval::M1, 0, 100, 0);
    s.market->add_coverage(id, SourceInterval::M1, 100, 200, 0);
    auto cov = s.market->coverage(id, SourceInterval::M1);
    REQUIRE(cov.size() == 1);
    CHECK(cov[0].to == 200);
}

TEST_CASE("trigger rules use NTF cross semantics", "[chart]") {
    chart::TriggerRule r;
    r.op = chart::TriggerOp::CrossesAbove;
    auto m = chart::evaluate_rule(r, {1, 3, 4, 2, 5}, {2.5, 2.5, 2.5, 2.5, 2.5}, {});
    CHECK(m == QVector<char>({0, 1, 0, 0, 1}));
    r.op = chart::TriggerOp::InsideRange;
    auto in = chart::evaluate_rule(r, {1, 3, 5}, {2, 2, 2}, {4, 4, 4});
    CHECK(in == QVector<char>({0, 1, 0}));
    CHECK(chart::edges({0, 1, 1, 0, 1}) == QVector<char>({0, 1, 0, 0, 1}));
}

TEST_CASE("compiler output parsers (GCC/Clang and MSVC)", "[scripting]") {
    auto p = scripting::parse_compiler_output(
        "C:/x/study.hpp:12:5: error: 'foo' was not declared in this scope\n"
        "study.hpp(7,3): error C2065: 'bar': undeclared identifier\n"
        "/home/u/s/study.hpp:3:1: warning: unused variable 'x'\n");
    REQUIRE(p.size() == 3);
    CHECK(p[0].line == 12);
    CHECK(p[0].column == 5);
    CHECK(p[0].severity == "error");
    CHECK(p[1].line == 7);
    CHECK(p[1].message.contains("undeclared"));
    CHECK(p[2].severity == "warning");
}

TEST_CASE("without a toolchain, built-in indicators use the modules shipped with the app", "[scripting]") {
    QTemporaryDir tmp;
    REQUIRE(tmp.isValid());
    const QString shipped = tmp.path() + "/plugins";
    QDir().mkpath(shipped);
    QDir().mkpath(tmp.path() + "/src/swa_sma");
    QFile f(shipped + "/swa_sma.ntfplugin" SWA_TEST_MODULE_SUFFIX);
    REQUIRE(f.open(QIODevice::WriteOnly));
    f.write("stand-in");
    f.close();
    scripting::BuildService builds(tmp.path() + "/sdk", tmp.path() + "/builds");
    builds.set_toolchain({});  // no compiler on this PC
    builds.set_prebuilt_dir(shipped);
    QVector<scripting::BuildResult> results;
    QObject::connect(&builds, &scripting::BuildService::finished, [&](const scripting::BuildResult& r) { results.push_back(r); });
    scripting::ScriptInfo builtin{"swa.sma", "SMA", 1, tmp.path() + "/src/swa_sma", "swa_sma", true};
    scripting::ScriptInfo user_script{"user.mine", "Mine", 1, tmp.path() + "/src/mine", "user_mine", false};
    builds.build(builtin);
    builds.build(user_script);
    REQUIRE(results.size() == 2);
    CHECK(results[0].ok);
    CHECK(results[0].module_path == shipped + "/swa_sma.ntfplugin" SWA_TEST_MODULE_SUFFIX);
    CHECK(!results[1].ok);  // user scripts still need a compiler
    CHECK(results[1].log.contains("No C++ toolchain"));
}

TEST_CASE("demo generator is deterministic and session-aware", "[demo]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    demo::DemoMarket dm(hub, cal);
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    auto a = dm.daily_bars("DEMO1.US", now - 40LL * 86400000, now, now);
    auto b = dm.daily_bars("DEMO1.US", now - 40LL * 86400000, now, now);
    REQUIRE(a.size() > 20);
    REQUIRE(a.size() == b.size());
    CHECK(a[5].c == b[5].c);
    for (const auto& x : a) {
        CHECK(x.l <= x.o);
        CHECK(x.h >= x.c);
    }
    auto mins = dm.minute_bars("DEMO1.US", now - 5LL * 86400000, now, now);
    REQUIRE(!mins.isEmpty());
    auto ext = market::builtin_sessions("US").extended;
    trading::time::SessionCalendar ecal(cal.zone("America/New_York"), ext);
    for (const auto& m : mins) REQUIRE(ecal.instance_at(m.t));  // never outside 04:00-20:00 ET
}

TEST_CASE("request planner counts calls and refuses background work below the reserve", "[eodhd]") {
    TempStores s;
    hub::DataHub hub;
    struct FakeTransport final : eodhd::HttpTransport {
        int calls = 0;
        void get(const QUrl& url, const QByteArray& bearer, std::function<void(eodhd::HttpResponse)> done) override {
            ++calls;
            CHECK_FALSE(url.toString().contains("api_token"));  // key travels in the Authorization header
            CHECK(bearer == "TESTKEY");
            eodhd::HttpResponse r;
            r.status = 200;
            r.body = R"([{"date":"2026-01-02","open":1,"high":2,"low":0.5,"close":1.5,"adjusted_close":1.5,"volume":10}])";
            QTimer::singleShot(1, [done, r] { done(r); });
        }
    };
    auto t = std::make_unique<FakeTransport>();
    auto* tp = t.get();
    eodhd::RequestPlanner planner(hub, *s.market, std::move(t), "https://fake.invalid/api/");
    planner.set_api_key("TESTKEY");
    eodhd::EodhdClient client(planner);
    int done = 0;
    for (int k = 0; k < 3; ++k)  // identical requests are de-duplicated
        client.eod("DEMO1.US", QDate(2026, 1, 1), QDate(2026, 1, 5), eodhd::Interactive, [](const QDate&) { return Millis(0); },
                   [&done](QVector<BarRec> b, QString, int st) {
                       CHECK(st == 200);
                       CHECK(b.size() == 1);
                       ++done;
                   });
    for (int i = 0; i < 100 && done < 3; ++i) spin(20);
    CHECK(done == 3);
    CHECK(tp->calls == 1);
    CHECK(s.market->counted_calls(QDateTime::currentDateTimeUtc().date().toString(Qt::ISODate)) == 1);
}

TEST_CASE("chart view renders chart, volume and drawings layers (render-command log)", "[ui]") {
    chart::ChartView v;
    v.resize(900, 500);
    v.set_render_log(true);
    auto s = std::make_shared<BarSeries>();
    for (int k = 0; k < 120; ++k) {
        BarRec b = bar(utc(2026, 7, 1, 13, 30) + k * 60000LL, 100 + k * 0.1, 101 + k * 0.1, 99 + k * 0.1, 100.5 + k * 0.1, 1000 + k);
        if (k == 119) b.status = 1;
        s->bars.push_back(b);
    }
    s->interval = Interval::M1;
    chart::LayerState c;
    c.id = "chart";
    c.kind = chart::LayerKind::Chart;
    chart::LayerState vol;
    vol.id = "volume";
    vol.kind = chart::LayerKind::Volume;
    vol.z = -10;
    chart::LayerState dr;
    dr.id = "drawings";
    dr.kind = chart::LayerKind::Drawings;
    chart::LayerState dr2;
    dr2.id = "support";
    dr2.kind = chart::LayerKind::Drawings;
    dr2.visible = false;
    v.layers() = {c, vol, dr, dr2};
    v.layers_changed();
    chart::Drawing d;
    d.uid = "d1";
    d.tool = chart::DrawTool::HorizontalLine;
    d.anchors = {chart::Anchor{utc(2026, 7, 1, 14, 0), 105.0}};
    d.layer = "drawings";
    chart::Drawing d2 = d;
    d2.uid = "d2";
    d2.layer = "support";
    v.drawings() = {d, d2};
    v.set_series(s, false);
    (void)v.grab();
    const QString log = v.render_log().join(QChar('\n'));
    CHECK(log.contains("chart candles"));
    CHECK(log.contains("volume"));
    CHECK(log.contains("drawings drawings count 1"));    // each drawing is drawn by its own layer only
    CHECK(!log.contains("drawings support"));            // a hidden layer hides its drawings
    // Y-axis zoom turns auto-scale off; the scale stays shared by the main pane's layers.
    CHECK(v.y_auto(0));
    // Renko replaces the time axis with bricks.
    auto cfg = v.config();
    cfg.type = chart::ChartType::Renko;
    cfg.renko_box = 1.0;
    v.set_config(cfg);
    (void)v.grab();
    CHECK(v.display_bars().size() > 5);
    CHECK(v.display_bars().size() < 120);
    // Drawings use the shared axes, so the time-anchored drawing is also shown on the bricks.
    CHECK(v.render_log().join(QChar(0x0A)).contains("drawings drawings count 1"));
}

TEST_CASE("hiding layers keeps the axes; the magnet snaps only to visible items", "[ui]") {
    chart::ChartView v;
    v.resize(600, 400);
    auto s = std::make_shared<BarSeries>();
    for (int k = 0; k < 40; ++k) s->bars.push_back(bar(utc(2026, 7, 1, 13, 30) + k * 60000LL, 100, 105, 95, 100));
    s->interval = Interval::M1;
    // An indicator line at 103 in the main pane.
    trading::chart::StudyDescriptor desc;
    trading::chart::PlotDecl pd;
    pd.id = trading::PlotId(1);
    pd.title = "line";
    desc.plots.push_back(pd);
    trading::chart::OutputModel model;
    model.plots[1].values.assign(40, 103.0);
    v.set_study_lookup([&](const QString& id) {
        chart::StudyView sv;
        if (id == "ind") {
            sv.desc = &desc;
            sv.model = &model;
        }
        return sv;
    });
    chart::LayerState c;
    c.id = "chart";
    c.kind = chart::LayerKind::Chart;
    chart::LayerState ind;
    ind.id = "ind";
    ind.kind = chart::LayerKind::Indicator;
    chart::LayerState dl;
    dl.id = "drawings";
    dl.kind = chart::LayerKind::Drawings;
    v.layers() = {c, ind, dl};
    v.layers_changed();
    v.set_series(s, false);
    (void)v.grab();
    auto range = [&] {
        const auto p = v.view_state()["panes"].toArray()[0].toObject();
        return std::pair{p["min"].toDouble(), p["max"].toDouble()};
    };
    const auto shown = range();
    // Hide the chart and the indicator: the price axis stays the chart's.
    v.layers()[0].visible = false;
    v.layers()[1].visible = false;
    v.layers_changed();
    (void)v.grab();
    CHECK(range().first == Approx(shown.first));
    CHECK(range().second == Approx(shown.second));

    // Magnet: click a horizontal line 6 px below the bar high (105) and see where it lands.
    QVector<chart::Drawing> made;
    QObject::connect(&v, &chart::ChartView::drawing_created, [&](const chart::Drawing& d) { made.push_back(d); });
    const auto [lo, hi] = shown;
    const int bottom = 400 - 24 - 1, height = 400 - 24;
    auto y_of = [&](double price) { return int(std::lround(bottom - (price - lo) / (hi - lo) * height)); };
    const int x = 600 - 72 - (5 + 10) * 8 - 4;  // bar 29
    auto click = [&](int y) {
        v.set_magnet(true);
        v.set_tool(chart::DrawTool::HorizontalLine);
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(x, y), QPointF(v.mapToGlobal(QPoint(x, y))), Qt::LeftButton,
                          Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&v, &press);
        REQUIRE(!made.isEmpty());
        return made.back().anchors[0].price;
    };
    // Chart hidden: the hidden high is not a target.
    CHECK(click(y_of(105) + 6) != Approx(105));
    // Chart shown: it snaps to the high.
    v.layers()[0].visible = true;
    v.layers_changed();
    (void)v.grab();
    CHECK(click(y_of(105) + 6) == Approx(105));
    // A visible indicator line is a target; hidden, it is not.
    v.layers()[0].visible = false;
    v.layers()[1].visible = true;
    v.layers_changed();
    (void)v.grab();
    CHECK(click(y_of(103) + 6) == Approx(103));
    v.layers()[1].visible = false;
    v.layers_changed();
    (void)v.grab();
    CHECK(click(y_of(103) + 6) != Approx(103));
}

TEST_CASE("Fibonacci levels have their own colours and fill the bands between them", "[ui]") {
    chart::ChartView v;
    v.resize(600, 400);
    v.set_render_log(true);
    auto s = std::make_shared<BarSeries>();
    for (int k = 0; k < 40; ++k) s->bars.push_back(bar(utc(2026, 7, 1, 13, 30) + k * 60000LL, 100, 105, 95, 100));
    s->interval = Interval::M1;
    chart::LayerState c;
    c.id = "chart";
    c.kind = chart::LayerKind::Chart;
    chart::LayerState dl;
    dl.id = "drawings";
    dl.kind = chart::LayerKind::Drawings;
    v.layers() = {c, dl};
    v.layers_changed();
    chart::Drawing d;
    d.uid = "fib";
    d.layer = "drawings";
    d.tool = chart::DrawTool::Fibonacci;
    // Level 0 = the second point (96), 0.5 = 100, 1 = the first point (104).
    d.anchors = {chart::Anchor{utc(2026, 7, 1, 13, 35), 104}, chart::Anchor{utc(2026, 7, 1, 13, 40), 96}};
    d.fib_levels = {{0, QColor(255, 0, 0), true}, {0.5, QColor(0, 255, 0), true}, {1.0, QColor(0, 0, 255), true}};
    v.layers()[0].visible = false;  // the chart is hidden: the drawing still uses its axis
    d.fib_fill = true;
    d.fib_fill_opacity = 100;
    v.drawings() = {d};
    v.set_series(s, false);
    const QImage img = v.grab().toImage();
    if (qEnvironmentVariableIsSet("SWA_SHOT_DIR")) img.save(qEnvironmentVariable("SWA_SHOT_DIR") + "/fib_fill.png");
    CHECK(v.render_log().join(QChar(0x0A)).contains("fib levels 3 fill on"));
    // A column near the right edge: green band (100..104) above the red band (96..100).
    const int x = 600 - 72 - 20;
    int red_top = -1, green_bottom = -1, reds = 0, greens = 0;
    for (int y = 0; y < img.height(); ++y) {
        const QColor px = img.pixelColor(x, y);
        if (px.red() > 200 && px.green() < 60 && px.blue() < 60) {
            ++reds;
            if (red_top < 0) red_top = y;
        }
        if (px.green() > 200 && px.red() < 60 && px.blue() < 60) {
            ++greens;
            green_bottom = y;
        }
    }
    CHECK(reds > 10);
    CHECK(greens > 10);
    CHECK(green_bottom < red_top + 3);  // green sits above red
    // With fill off, only the level lines are drawn.
    v.drawings()[0].fib_fill = false;
    v.drawings_changed();
    const QImage plain = v.grab().toImage();
    int fill_px = 0;
    for (int y = 0; y < plain.height(); ++y)
        if (plain.pixelColor(x, y).red() > 200 && plain.pixelColor(x, y).green() < 60) ++fill_px;
    CHECK(fill_px < 5);  // at most the red level line itself
}

TEST_CASE("screenshot of the drawing settings dialog", "[.shot]") {
    // Hidden (run with "[.shot]"): saves the dialog to $SWA_SHOT_DIR for a visual check.
    chart::Drawing d;
    d.tool = chart::DrawTool::Fibonacci;
    d.anchors = {chart::Anchor{utc(2026, 7, 1, 14, 0), 101.25}, chart::Anchor{utc(2026, 7, 2, 15, 30), 98.5}};
    d.interval = "5m";
    ui::DrawingStyleDialog dlg(d);
    dlg.show();
    spin(100);
    const QString dir = qEnvironmentVariable("SWA_SHOT_DIR", QDir::tempPath());
    int k = 0;
    for (auto* tabs : dlg.findChildren<QTabWidget*>()) {
        for (int i = 0; i < tabs->count(); ++i) {
            tabs->setCurrentIndex(i);
            spin(50);
            dlg.grab().save(dir + QString("/drawing_dialog_%1.png").arg(k++));
        }
    }
    if (k == 0) dlg.grab().save(dir + "/drawing_dialog_0.png");
}

TEST_CASE("the colour picker takes the application's style, not the swatch colour", "[ui]") {
    chart::Drawing d;
    d.tool = chart::DrawTool::TrendLine;
    d.color = QColor(255, 0, 0);
    d.anchors = {chart::Anchor{utc(2026, 7, 1, 14, 0), 100}, chart::Anchor{utc(2026, 7, 1, 15, 0), 101}};
    ui::DrawingStyleDialog dlg(d);
    dlg.show();
    QPushButton* swatch = nullptr;
    for (auto* b : dlg.findChildren<QPushButton*>())
        if (b->objectName() == "colourSwatch") swatch = b;
    REQUIRE(swatch);
    bool seen = false;
    QColor background;
    QTimer::singleShot(200, [&] {
        auto* picker = qobject_cast<QColorDialog*>(QApplication::activeModalWidget());
        CHECK(picker);
        if (!picker) return;
        seen = true;
        CHECK(!swatch->isAncestorOf(picker));  // not inside the swatch, so its style cannot cascade
        const QImage img = picker->grab().toImage();
        background = img.pixelColor(2, img.height() - 2);
        picker->reject();
    });
    swatch->click();
    CHECK(seen);
    const QColor app = QApplication::palette().color(QPalette::Window);
    CHECK(std::abs(background.red() - app.red()) < 12);
    CHECK(std::abs(background.green() - app.green()) < 12);
    CHECK(std::abs(background.blue() - app.blue()) < 12);
    CHECK(background != QColor(255, 0, 0));
}

TEST_CASE("drawing settings: tabs with fields for style, levels and coordinates", "[ui]") {
    chart::Drawing d;
    d.tool = chart::DrawTool::Fibonacci;
    d.anchors = {chart::Anchor{utc(2026, 7, 1, 14, 0) + 1234, 101.25}, chart::Anchor{utc(2026, 7, 2, 15, 30), 98.123456}};
    ui::DrawingStyleDialog dlg(d);
    auto* tabs = dlg.findChild<QTabWidget*>();
    REQUIRE(tabs);
    QStringList titles;
    for (int i = 0; i < tabs->count(); ++i) titles << tabs->tabText(i);
    CHECK(titles == QStringList{"Style", "Levels", "Coordinates", "Visibility"});
    // Every visible field sits inside a tab or the button row: nothing floats over the tabs.
    dlg.show();
    for (auto* w : dlg.findChildren<QWidget*>(Qt::FindDirectChildrenOnly))
        if (w->isVisible()) CHECK((qobject_cast<QTabWidget*>(w) || qobject_cast<QDialogButtonBox*>(w)));
    // Levels: one spin box per level (7 by default); change one, remove one, add one.
    auto* levels_page = tabs->widget(1);
    auto spins = levels_page->findChildren<QDoubleSpinBox*>();
    REQUIRE(spins.size() == 7);
    spins[1]->setValue(0.25);
    levels_page->findChildren<QToolButton*>().last()->click();  // remove level 7 (1.0)
    spin(10);
    QPushButton* add = nullptr;
    for (auto* b : levels_page->findChildren<QPushButton*>())
        if (b->text() == "+ Add level") add = b;
    REQUIRE(add);
    add->click();
    // Each level has its own colour button and Fill switch; filling is off until switched on.
    QCheckBox* fill_all = nullptr;
    QVector<QCheckBox*> level_fills;
    for (auto* c : levels_page->findChildren<QCheckBox*>()) {
        if (c->text() == "Fill between levels") fill_all = c;
        else level_fills << c;
    }
    REQUIRE(fill_all);
    REQUIRE(level_fills.size() == 7);
    CHECK(!level_fills[0]->isEnabled());
    fill_all->setChecked(true);
    CHECK(level_fills[0]->isEnabled());
    level_fills[2]->setChecked(false);  // no band above 0.382
    QVector<QPushButton*> colours;
    for (auto* b : levels_page->findChildren<QPushButton*>())
        if (b != add) colours << b;
    REQUIRE(colours.size() == 7);
    colours[3]->setProperty("colour", QColor(1, 2, 3));  // as the colour picker does
    Q_EMIT colours[3]->toggled(true);
    // Coordinates: two points, each with a time and a price; move the second point's price.
    auto* coords = tabs->widget(2);
    REQUIRE(coords->findChildren<QDateTimeEdit*>().size() == 2);
    auto prices = coords->findChildren<QDoubleSpinBox*>();
    REQUIRE(prices.size() == 2);
    prices[1]->setValue(97.5);
    const auto out = dlg.drawing();
    QVector<double> values;
    for (const auto& lv : out.fib_levels) values << lv.value;
    CHECK(values.size() == 7);
    CHECK(values.contains(0.25));
    CHECK(!values.contains(0.236));
    CHECK(std::is_sorted(values.begin(), values.end()));
    CHECK(out.fib_fill);
    for (const auto& lv : out.fib_levels) {
        if (lv.value == 0.382) CHECK(!lv.fill);
        if (lv.value == 0.5) CHECK(lv.color == QColor(1, 2, 3));  // level 4 of the dialog
    }
    // Colours and fills survive saving; drawings saved before (values only) keep their one colour.
    const auto back = chart::Drawing::from_json(out.to_json());
    CHECK(back.fib_levels == out.fib_levels);
    CHECK(back.fib_fill);
    QJsonObject legacy = out.to_json();
    legacy["fib"] = QJsonArray{0.0, 0.5, 1.0};
    legacy.remove("fib_fill");
    const auto old = chart::Drawing::from_json(legacy);
    REQUIRE(old.fib_levels.size() == 3);
    CHECK(old.fib_levels[1].color == out.color);
    CHECK(!old.fib_fill);
    CHECK(out.anchors[1].price == Approx(97.5));
    CHECK(out.anchors[0].t == d.anchors[0].t);          // untouched: full precision kept
    CHECK(out.anchors[0].price == d.anchors[0].price);
    // Text tool: a Text tab and no line or levels fields.
    chart::Drawing t;
    t.tool = chart::DrawTool::Text;
    t.anchors = {chart::Anchor{utc(2026, 7, 1, 14, 0), 100}};
    ui::DrawingStyleDialog tdlg(t);
    auto* tt = tdlg.findChild<QTabWidget*>();
    QStringList ttitles;
    for (int i = 0; i < tt->count(); ++i) ttitles << tt->tabText(i);
    CHECK(ttitles == QStringList{"Style", "Text", "Coordinates", "Visibility"});
}

TEST_CASE("a fill item shades between a centre and an outlier line, under the lines", "[ui]") {
    chart::ChartView v;
    v.resize(600, 400);
    v.set_render_log(true);
    auto s = std::make_shared<BarSeries>();
    for (int k = 0; k < 40; ++k) s->bars.push_back(bar(utc(2026, 7, 1, 13, 30) + k * 60000LL, 100, 101, 99, 100));
    s->interval = Interval::M1;
    // One indicator with two lines: "centre" flat at 100, "outlier" above it, then below it.
    trading::chart::StudyDescriptor desc;
    for (int id : {1, 2}) {
        trading::chart::PlotDecl pd;
        pd.id = trading::PlotId(id);
        pd.title = id == 1 ? "centre" : "outlier";
        pd.color = trading::Color::rgb(255, 255, 255);
        desc.plots.push_back(pd);
    }
    trading::chart::OutputModel model;
    model.plots[1].values.assign(40, 100.0);
    for (int k = 0; k < 40; ++k) model.plots[2].values.push_back(k < 20 ? 100.5 : 99.5);
    v.set_study_lookup([&](const QString& id) {
        chart::StudyView sv;
        if (id == "ind") {
            sv.desc = &desc;
            sv.model = &model;
        }
        return sv;
    });
    chart::LayerState c;
    c.id = "chart";
    c.kind = chart::LayerKind::Chart;
    chart::LayerState ind;
    ind.id = "ind";
    ind.kind = chart::LayerKind::Indicator;
    ind.z = 10;
    chart::LayerState f;
    f.id = "fill-1";
    f.kind = chart::LayerKind::Indicator;
    f.z = 20;  // above the indicator in the layer order, still drawn under its lines
    f.config = QJsonObject{{"fill", QJsonObject{{"centre", QJsonObject{{"item", "ind"}, {"plot", 1}}},
                                                {"outlier", QJsonObject{{"item", "ind"}, {"plot", 2}}},
                                                {"above", "#ff00ff00"},
                                                {"below", "#ffff0000"}}}};
    v.layers() = {c, ind, f};
    v.layers_changed();
    v.set_series(s, false);
    const QImage img = v.grab().toImage();
    const QString log = v.render_log().join(QChar(0x0A));
    const int fill_at = log.indexOf("fill fill-1"), line_at = log.indexOf("layer ind plot 1");
    REQUIRE(fill_at >= 0);
    REQUIRE(line_at >= 0);
    CHECK(fill_at < line_at);  // drawn before (under) the source lines
    // Green between the lines where the outlier is above the centre, red where it is below.
    // Bar i is centred at x = plot right - (5 + 39 - i) * 8 - 4 (8 px spacing, 5 bars of margin);
    // the columns are half a bar off-centre, clear of the candle wicks.
    const int right = 600 - 72;
    auto column = [&](int bar_index) {
        const int x = right - (5 + 39 - bar_index) * 8 - 4 + 3;
        int green = 0, red = 0;
        for (int y = 0; y < img.height(); ++y) {
            const QColor px = img.pixelColor(x, y);
            if (px.green() > 200 && px.red() < 60 && px.blue() < 60) ++green;
            if (px.red() > 200 && px.green() < 60 && px.blue() < 60) ++red;
        }
        return std::pair{green, red};
    };
    const auto [g1, r1] = column(10);
    const auto [g2, r2] = column(30);
    CHECK(g1 > 5);
    CHECK(r1 == 0);
    CHECK(r2 > 5);
    CHECK(g2 == 0);
}

TEST_CASE("an empty chart says why it is empty", "[ui]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    fx::FxService fx(hub, hist, master, *s.market);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    struct NoRest final : eodhd::HttpTransport {
        void get(const QUrl&, const QByteArray&, std::function<void(eodhd::HttpResponse)>) override {}
    };
    eodhd::RequestPlanner planner(hub, *s.market, std::make_unique<NoRest>(), "https://fake.invalid/api/");  // no key set
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.fx = &fx;
    ctx.indicators = &host;
    Instrument real;
    real.code = "ORY";
    real.exchange = "MC";
    real.currency = "EUR";
    real.id = master.ensure(real);
    // Demo mode with a real symbol: only the demo symbols have data.
    ctx.demo = true;
    {
        ui::ChartWindow w(ctx, "chart-demo");
        w.set_instrument(real);
        auto* v = w.findChild<chart::ChartView*>();
        REQUIRE(v);
        CHECK(v->empty_hint().startsWith("Demo mode"));
    }
    // Live mode on a PC without the key.
    ctx.demo = false;
    ctx.planner = &planner;
    ui::ChartWindow w(ctx, "chart-nokey");
    w.set_instrument(real);
    auto* v = w.findChild<chart::ChartView*>();
    CHECK(v->empty_hint().contains("No EODHD API key on this PC"));
    // A refused request says what the refusal means.
    planner.set_api_key("TESTKEY");
    hub.publish(hub::BudgetTopic{}, hub::ApiBudget{});
    Q_EMIT hist.fetch_failed(SeriesKey{real.id, Interval::D1, SessionMode::Regular, AdjustMode::Raw, {}}, "EODHD rejected the API key (HTTP 401)");
    spin(20);
    CHECK(v->empty_hint().contains("HTTP 401"));
}

TEST_CASE("Reset Axis: latest bar, zoom 1, visible bars in the centre 75%", "[ui]") {
    chart::ChartView v;
    v.resize(900, 500);
    auto s = std::make_shared<BarSeries>();
    for (int k = 0; k < 300; ++k)
        s->bars.push_back(bar(utc(2026, 7, 1, 13, 30) + k * 60000LL, 100 + k * 0.1, 101 + k * 0.1, 99 + k * 0.1, 100.5 + k * 0.1));
    s->interval = Interval::M1;
    chart::LayerState c;
    c.id = "chart";
    c.kind = chart::LayerKind::Chart;
    v.layers() = {c};
    v.layers_changed();
    v.set_series(s, false);
    (void)v.grab();
    // Move away from the defaults: zoom in, scroll back, and take the price axis off auto-scale.
    v.zoom(2.5);
    QKeyEvent left(QEvent::KeyPress, Qt::Key_Left, Qt::NoModifier);
    for (int i = 0; i < 10; ++i) QApplication::sendEvent(&v, &left);
    auto drag = [&](QPoint from, QPoint to) {
        for (auto [type, at] : {std::pair{QEvent::MouseButtonPress, from}, std::pair{QEvent::MouseMove, to}, std::pair{QEvent::MouseButtonRelease, to}}) {
            QMouseEvent e(type, QPointF(at), QPointF(v.mapToGlobal(at)), Qt::LeftButton,
                          type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(&v, &e);
        }
    };
    drag({400, 150}, {400, 260});
    (void)v.grab();
    REQUIRE(!v.y_auto(0));
    REQUIRE(v.bar_spacing() != Approx(chart::ChartView::kDefaultSpacing));
    REQUIRE(v.visible_range().second < 299);

    v.reset_axes();
    (void)v.grab();
    CHECK(v.bar_spacing() == Approx(chart::ChartView::kDefaultSpacing));  // zoom 1
    CHECK(v.visible_range().second == 299);                              // the latest bar is in view
    CHECK(v.y_auto(0));
    // The visible bars' range fills exactly the centre 75% of the price axis.
    const auto [a, b] = v.visible_range();
    double lo = 1e9, hi = -1e9;
    for (int i = a; i <= b; ++i) {
        lo = std::min(lo, v.display_bars()[i].l);
        hi = std::max(hi, v.display_bars()[i].h);
    }
    const auto p = v.view_state()["panes"].toArray()[0].toObject();
    const double vmin = p["min"].toDouble(), vmax = p["max"].toDouble();
    CHECK((hi - lo) / (vmax - vmin) == Approx(0.75));
    CHECK(lo - vmin == Approx(vmax - hi));  // centred
    // End does the same.
    v.zoom(2.0);
    QKeyEvent end(QEvent::KeyPress, Qt::Key_End, Qt::NoModifier);
    QApplication::sendEvent(&v, &end);
    CHECK(v.bar_spacing() == Approx(chart::ChartView::kDefaultSpacing));
}

TEST_CASE("dragging the chart moves the bars with the pointer", "[ui]") {
    chart::ChartView v;
    v.resize(900, 500);
    auto s = std::make_shared<BarSeries>();
    for (int k = 0; k < 300; ++k)
        s->bars.push_back(bar(utc(2026, 7, 1, 13, 30) + k * 60000LL, 100 + k * 0.1, 101 + k * 0.1, 99 + k * 0.1, 100.5 + k * 0.1, 1000));
    s->interval = Interval::M1;
    chart::LayerState c;
    c.id = "chart";
    c.kind = chart::LayerKind::Chart;
    v.layers() = {c};
    v.layers_changed();
    v.set_series(s, false);
    (void)v.grab();
    auto send = [&](QEvent::Type type, QPoint at, Qt::MouseButtons held) {
        QMouseEvent e(type, QPointF(at), QPointF(v.mapToGlobal(at)), type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, held, Qt::NoModifier);
        QApplication::sendEvent(&v, &e);
    };
    auto drag = [&](QPoint from, QPoint to) {
        send(QEvent::MouseButtonPress, from, Qt::LeftButton);
        send(QEvent::MouseMove, (from + to) / 2, Qt::LeftButton);
        send(QEvent::MouseMove, to, Qt::LeftButton);
        send(QEvent::MouseButtonRelease, to, Qt::NoButton);
        (void)v.grab();
    };
    auto price_range = [&] {
        const auto p = v.view_state()["panes"].toArray()[0].toObject();
        return std::pair{p["min"].toDouble(), p["max"].toDouble()};
    };

    // Right: the bars move right, so earlier bars come into view; nearly level drags keep auto-scale.
    const auto before = v.visible_range();
    drag({400, 200}, {560, 203});
    CHECK(v.visible_range().first < before.first);
    CHECK(v.visible_range().second < before.second);
    CHECK(v.y_auto(0));
    drag({560, 200}, {400, 200});
    CHECK(v.visible_range() == before);

    // Down: the bars move down, so the pane shows higher prices; it leaves auto-scale.
    const auto [lo, hi] = price_range();
    drag({400, 150}, {400, 250});
    CHECK(!v.y_auto(0));
    const auto [lo2, hi2] = price_range();
    CHECK(lo2 > lo);
    CHECK(hi2 > hi);
    CHECK(hi2 - lo2 == Catch::Approx(hi - lo));
    // Up again by the same distance returns to (about) the same prices.
    drag({400, 250}, {400, 150});
    CHECK(price_range().first == Catch::Approx(lo).epsilon(0.02));
}

TEST_CASE("layers hold items and round-trip through JSON", "[ui]") {
    chart::LayerState l;
    l.id = "lyr-1";
    l.kind = chart::LayerKind::Indicator;
    l.name = "Trend";
    chart::LayerItem a;
    a.id = "ind-a";
    a.script = "swa.ma";
    a.inputs = QJsonObject{{"length", 50}};
    chart::LayerItem b = a;
    b.id = "ind-b";
    b.script = "swa.rsi";
    b.pane = 1;
    l.items = {a, b};
    const auto back = chart::LayerState::from_json(l.to_json());
    REQUIRE(back.items.size() == 2);
    CHECK(back.items[0].inputs["length"].toInt() == 50);
    CHECK(back.items[1].pane == 1);
    CHECK(back.kind == chart::LayerKind::Indicator);
}

TEST_CASE("chart window: drawings belong to layers; setups are saved per symbol", "[ui][integration]") {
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
    auto make = [&](const QString& code) {
        Instrument in;
        in.code = code;
        in.exchange = "US";
        in.currency = "USD";
        in.synthetic = true;
        in.id = master.ensure(in);
        return in;
    };
    const Instrument aaa = make("AAA"), bbb = make("BBB");
    ui::ChartWindow w(ctx, "chart-test");
    w.set_instrument(aaa);
    REQUIRE(w.layers().size() == 3);  // chart, volume, drawings
    CHECK(w.active_layer(chart::LayerKind::Drawings) == "drawings");

    // A new drawings layer becomes the target for new drawings.
    QString support;
    w.change([&] { support = w.add_layer(chart::LayerKind::Drawings, "Support"); });
    CHECK(w.active_layer(chart::LayerKind::Drawings) == support);
    chart::Drawing d;
    d.uid = "d1";
    d.tool = chart::DrawTool::HorizontalLine;
    d.anchors = {chart::Anchor{utc(2026, 7, 1), 100.0}};
    d.layer = support;  // what the view sets from its drawing target
    Q_EMIT w.view()->drawing_created(d);
    REQUIRE(w.drawings().size() == 1);
    CHECK(w.drawings()[0].layer == support);
    CHECK(w.dirty());

    // Moving it between layers is undoable.
    w.move_drawing_to_layer("d1", "drawings");
    CHECK(w.drawings()[0].layer == "drawings");
    w.undo();
    CHECK(w.drawings()[0].layer == support);

    // Save: the setup for AAA, drawings included.
    w.save_symbol_setup();
    CHECK(!w.dirty());
    REQUIRE(s.user->layout_template("AAA.US"));

    // BBB has no setup and there is no default: the layers stay, the drawings (AAA's) do not.
    w.set_instrument(bbb);
    CHECK(w.drawings().isEmpty());
    CHECK(w.layer(support));
    // Back on AAA, its saved setup returns with its drawing on its layer.
    w.set_instrument(aaa);
    REQUIRE(w.drawings().size() == 1);
    CHECK(w.drawings()[0].layer == support);

    // The default setup carries the layers but never drawings.
    w.save_default_setup();
    const auto def = s.user->layout_template(QString());
    REQUIRE(def);
    for (const auto& v : (*def)["layers"].toArray()) CHECK(v.toObject()["drawings"].toArray().isEmpty());
    w.set_instrument(bbb);
    CHECK(w.drawings().isEmpty());
    CHECK(w.layer(support));

    // Deleting an empty layer; the drawing target moves to a remaining drawings layer.
    w.remove_layer(support);
    CHECK(!w.layer(support));
    CHECK(w.active_layer(chart::LayerKind::Drawings) == "drawings");

    // Workspaces from before layers held items: each indicator layer becomes a layer holding it.
    QJsonObject legacy{{"symbol", "AAA.US"},
                       {"interval", "1D"},
                       {"layers", QJsonArray{QJsonObject{{"id", "chart"}, {"kind", "chart"}, {"name", "Chart"}},
                                             QJsonObject{{"id", "ind-old"}, {"kind", "indicator"}, {"name", "SMA"}, {"script", "swa.sma"},
                                                         {"pane", 0}, {"z", 10}}}}};
    ui::ChartWindow w2(ctx, "chart-test-2");
    w2.restore(legacy);
    const chart::LayerState* ind = nullptr;
    for (const auto& l : w2.layers())
        if (l.kind == chart::LayerKind::Indicator) ind = &l;
    REQUIRE(ind);
    REQUIRE(ind->items.size() == 1);
    CHECK(ind->items[0].id == "ind-old");
    // The former SMA script is the MA script with its type set.
    CHECK(ind->items[0].script == "swa.ma");
    CHECK(ind->items[0].inputs["ma_type"] == "sma");
    CHECK(ind->items[0].name == "MA");
}

TEST_CASE("reopening a chart is served from the store with zero requests", "[integration]") {
    TempStores s;
    hub::DataHub hub;
    struct FakeEod final : eodhd::HttpTransport {
        int calls = 0;
        void get(const QUrl& url, const QByteArray&, std::function<void(eodhd::HttpResponse)> done) override {
            ++calls;
            QUrlQuery q(url);
            const QDate from = QDate::fromString(q.queryItemValue("from"), Qt::ISODate);
            const QDate to = QDate::fromString(q.queryItemValue("to"), Qt::ISODate);
            QJsonArray arr;
            for (QDate d = from; d <= to; d = d.addDays(1)) {
                if (d.dayOfWeek() > 5) continue;
                arr.append(QJsonObject{{"date", d.toString(Qt::ISODate)}, {"open", 10}, {"high", 11}, {"low", 9}, {"close", 10.5},
                                       {"adjusted_close", 10.5}, {"volume", 1000}});
            }
            eodhd::HttpResponse r;
            r.status = 200;
            r.body = QJsonDocument(arr).toJson();
            QTimer::singleShot(1, [done, r] { done(r); });
        }
    };
    auto t = std::make_unique<FakeEod>();
    auto* tp = t.get();
    eodhd::RequestPlanner planner(hub, *s.market, std::move(t), "https://fake.invalid/api/");
    planner.set_api_key("TESTKEY");
    eodhd::EodhdClient client(planner);
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    app::EodhdHistoryProvider provider(client, cal);
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    const SeriesKey key{in.id, Interval::D1, SessionMode::Regular, AdjustMode::Raw, {}};
    {
        history::HistoryService hist(*s.market, cal, master, hub);
        hist.set_provider(&provider);
        hist.open(key);
        for (int i = 0; i < 200 && tp->calls == 0; ++i) spin(20);
        spin(500);
        auto snap = hist.snapshot(key);
        REQUIRE(snap);
        CHECK(snap->bars.size() > 2000);  // ten years of weekdays
        CHECK(tp->calls == 1);            // one /eod request (1 call) covers the whole range
    }
    const int before = tp->calls;
    {
        history::HistoryService hist(*s.market, cal, master, hub);
        hist.set_provider(&provider);
        hist.open(key);
        spin(800);
        auto snap = hist.snapshot(key);
        REQUIRE(snap);
        CHECK(snap->bars.size() > 2000);
    }
    CHECK(tp->calls == before);  // served from the store: zero requests
}

TEST_CASE("API answers are logged as a clipped sample, never in full", "[eodhd][log]") {
    // 1,000 bars: the log shows two and says how much was left out.
    QByteArray big = "[";
    for (int i = 0; i < 1000; ++i)
        big += (i ? "," : "") + QByteArray(R"({"date":"2026-11-)") + QByteArray::number(10 + i % 20) +
               R"(","open":1.5,"note":"a } and a \" in a string","close":2.5})";
    big += "]";
    const QString c = eodhd::RequestPlanner::clip_body(big);
    CHECK(c.contains("[clipped: 1000 records,"));
    CHECK(c.count("\"date\"") == 2);  // the first two records only
    CHECK(c.size() < 500);
    CHECK(c.contains("a } and a"));     // braces and quotes inside strings do not end a record
    // A short answer is shown whole and not marked.
    const QString small = eodhd::RequestPlanner::clip_body(R"([{"date":"2026-11-27","close":1}])");
    CHECK(small == R"([{"date":"2026-11-27","close":1}])");
    // Not a list: the first 200 characters.
    const QString obj = eodhd::RequestPlanner::clip_body(QByteArray(R"({"code":"X","data":")") + QByteArray(5000, 'x') + "\"}");
    CHECK(obj.contains("[clipped: 5022 bytes]"));
    CHECK(obj.size() < 260);
}

TEST_CASE("the log never shows a registered API key", "[base]") {
    base::add_secret("SyntheticKey123.abc");
    CHECK(base::redact("GET https://eodhd.com/api/eod/X?api_token=SyntheticKey123.abc&fmt=json") ==
          "GET https://eodhd.com/api/eod/X?api_token=<redacted>&fmt=json");
    CHECK(base::redact("wss://ws/us?x=1 key SyntheticKey123.abc in text") == "wss://ws/us?x=1 key <redacted> in text");
    CHECK(base::redact("Authorization: Bearer abc.def") == "Authorization: Bearer <redacted>");
    base::add_secret("ab");  // too short to mask safely: ignored
    CHECK(base::redact("tab") == "tab");
}

namespace {
// A history source whose answers the test chooses: status 0 is "no connection".
struct ScriptedHistory final : market::IHistoryProvider {
    int status = 0;
    int calls = 0;
    QString id() const override { return "eodhd"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    void fetch(const Instrument&, SourceInterval, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        ++calls;
        market::FetchResult r;
        r.status = status;
        if (status == 0) r.error = "Host eodhd.com not found";
        if (status == 200)
            for (Millis t = std::max(from, to - 10 * 86400000LL); t < to; t += 86400000LL) r.bars.push_back(bar(t, 1, 2, 0.5, 1.5));
        done(std::move(r));
    }
    void fetch_splits(const Instrument&, std::function<void(QVector<QPair<QString, double>>)> done) override { done({}); }
};
}  // namespace

TEST_CASE("a failed request leaves the range unfetched, so it is asked for again", "[history]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    const SeriesKey key{in.id, Interval::D1, SessionMode::Regular, AdjustMode::Raw, {}};
    ScriptedHistory src;
    QStringList failures;
    {
        history::HistoryService hist(*s.market, cal, master, hub);
        hist.set_provider(&src);
        QObject::connect(&hist, &history::HistoryService::fetch_failed, [&](SeriesKey, QString m) { failures << m; });
        hist.open(key);
        for (int i = 0; i < 100 && failures.isEmpty(); ++i) spin(20);
        CHECK(src.calls == 1);
        REQUIRE(failures.size() == 1);
        CHECK(failures[0].contains("no connection to EODHD"));
        CHECK(s.market->coverage(in.id, SourceInterval::D1).isEmpty());  // nothing recorded as fetched
    }
    src.status = 200;  // the connection works again
    {
        history::HistoryService hist(*s.market, cal, master, hub);
        hist.set_provider(&src);
        hist.open(key);
        for (int i = 0; i < 100 && (!hist.snapshot(key) || hist.snapshot(key)->bars.isEmpty()); ++i) spin(20);
        CHECK(src.calls == 2);
        REQUIRE(hist.snapshot(key));
        CHECK_FALSE(hist.snapshot(key)->bars.isEmpty());
    }
}

namespace {
// Like EODHD for a Euronext Brussels share: 5-minute and hourly bars, but no 1-minute bars at all.
// `none` lists further resolutions it has nothing for.
struct NoMinuteHistory final : market::IHistoryProvider {
    QStringList asked;  // source interval of each request
    QStringList none{"1m"};
    QString id() const override { return "eodhd"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    void fetch(const Instrument&, SourceInterval iv, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        asked << source_name(iv);
        market::FetchResult r;  // 200, and an empty list for the resolutions in `none`
        if (!none.contains(source_name(iv))) {
            const Millis step = Millis(source_minutes(iv)) * 60000;
            for (Millis t = std::max(from, to - 20 * 86400000LL) / step * step; t + step <= to; t += step)
                r.bars.push_back(bar(t, 10, 11, 9, 10.5, 100, step));
        }
        done(std::move(r));
    }
    void fetch_splits(const Instrument&, std::function<void(QVector<QPair<QString, double>>)> done) override { done({}); }
};
}  // namespace

TEST_CASE("a symbol without 1-minute data is charted from 5-minute data", "[history]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    NoMinuteHistory src;
    history::HistoryService hist(*s.market, cal, master, hub);
    hist.set_provider(&src);
    const SeriesKey m5{in.id, Interval::M5, SessionMode::Regular, AdjustMode::Raw, {}};
    hist.open(m5);
    for (int i = 0; i < 200 && (!hist.snapshot(m5) || hist.snapshot(m5)->bars.isEmpty()); ++i) spin(20);
    REQUIRE(src.asked.size() >= 2);
    CHECK(src.asked.front() == "1m");  // first try: 1-minute data, which comes back empty
    CHECK(src.asked.contains("5m"));    // then the 5-minute data
    REQUIRE(hist.snapshot(m5));
    CHECK_FALSE(hist.snapshot(m5)->bars.isEmpty());
    CHECK(hist.snapshot(m5)->source == "5m");
    CHECK(s.market->negative_has("no1m:" + in.symbol()));
    // 5-minute bars are what a 5-minute chart shows. (This fake source also sends bars at night and at
    // weekends, which are hidden as outside trading hours and counted in the notice.)
    CHECK_FALSE(hist.snapshot(m5)->notice.contains("showing"));
    CHECK(hist.snapshot(m5)->outside_hours > 0);
    // Remembered: a 15-minute chart goes straight to 5-minute data, and a 1-minute chart shows
    // the 5-minute bars as they are and says so.
    src.asked.clear();
    const SeriesKey m15{in.id, Interval::M15, SessionMode::Regular, AdjustMode::Raw, {}};
    hist.open(m15);
    for (int i = 0; i < 200 && (!hist.snapshot(m15) || hist.snapshot(m15)->bars.isEmpty()); ++i) spin(20);
    CHECK_FALSE(src.asked.contains("1m"));
    CHECK_FALSE(hist.snapshot(m15)->bars.isEmpty());
    const SeriesKey m1{in.id, Interval::M1, SessionMode::Regular, AdjustMode::Raw, {}};
    hist.open(m1);
    for (int i = 0; i < 200 && (!hist.snapshot(m1) || hist.snapshot(m1)->bars.isEmpty()); ++i) spin(20);
    CHECK_FALSE(src.asked.contains("1m"));
    REQUIRE(hist.snapshot(m1));
    CHECK(hist.snapshot(m1)->source == "5m");
    REQUIRE_FALSE(hist.snapshot(m1)->bars.isEmpty());
    const auto& b = hist.snapshot(m1)->bars.front();
    CHECK(b.t_end - b.t == 5 * 60000);  // whole 5-minute bars, never split into 1-minute ones
    CHECK(hist.snapshot(m1)->notice.contains("showing 5-minute bars"));
}

TEST_CASE("missing resolutions fall back along 1m, 5m, 1h and daily", "[history]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    // The source selection itself.
    bool clock = false;
    QString notice;
    using SI = SourceInterval;
    CHECK(history::choose_source(Interval::M5, 60, true, clock, notice) == SI::M1);
    CHECK(history::choose_source(Interval::M5, 60, true, clock, notice, history::source_bit(SI::M1)) == SI::M5);
    CHECK(history::choose_source(Interval::M5, 60, true, clock, notice, history::source_bit(SI::M1) | history::source_bit(SI::M5)) == SI::H1);
    CHECK(notice.contains("showing hourly bars"));
    notice.clear();
    CHECK(history::choose_source(Interval::H4, 365, true, clock, notice, history::source_bit(SI::M5)) == SI::H1);
    CHECK(notice.isEmpty());  // a 4-hour chart is still built from hourly bars
    CHECK(history::choose_source(Interval::H1, 365, true, clock, notice,
                                 history::source_bit(SI::M1) | history::source_bit(SI::M5) | history::source_bit(SI::H1)) == SI::D1);
    CHECK(notice.contains("showing daily bars"));
    // End to end: only hourly data, then only daily data.
    for (const bool hourly : {true, false}) {
        TempStores s2;
        market::MarketCalendar cal2(*s2.market, SWA_TEST_TZDATA);
        market::InstrumentMaster master2(*s2.market, "");
        Instrument in2 = in;
        in2.id = master2.ensure(in2);
        NoMinuteHistory src;
        src.none = hourly ? QStringList{"1m", "5m"} : QStringList{"1m", "5m", "1h"};
        history::HistoryService hist(*s2.market, cal2, master2, hub);
        hist.set_provider(&src);
        const SeriesKey m5{in2.id, Interval::M5, SessionMode::Regular, AdjustMode::Raw, {}};
        hist.open(m5);
        for (int i = 0; i < 300 && (!hist.snapshot(m5) || hist.snapshot(m5)->bars.isEmpty()); ++i) spin(20);
        REQUIRE(hist.snapshot(m5));
        CHECK(hist.snapshot(m5)->source == (hourly ? "1h" : "1d"));
        CHECK_FALSE(hist.snapshot(m5)->bars.isEmpty());
        CHECK(hist.snapshot(m5)->notice.contains(hourly ? "showing hourly bars" : "showing daily bars"));
        CHECK(src.asked.mid(0, hourly ? 3 : 4) == (hourly ? QStringList{"1m", "5m", "1h"} : QStringList{"1m", "5m", "1h", "1d"}));
    }
}

TEST_CASE("coverage with no bars at all (left by a failed request) is fetched again", "[history]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    s.market->add_coverage(in.id, SourceInterval::D1, now - 4000LL * 86400000LL, now - 2 * 86400000LL, 0);
    ScriptedHistory src;
    src.status = 200;
    history::HistoryService hist(*s.market, cal, master, hub);
    hist.set_provider(&src);
    const SeriesKey key{in.id, Interval::D1, SessionMode::Regular, AdjustMode::Raw, {}};
    hist.open(key);
    for (int i = 0; i < 100 && (!hist.snapshot(key) || hist.snapshot(key)->bars.isEmpty()); ++i) spin(20);
    CHECK(src.calls >= 1);
    REQUIRE(hist.snapshot(key));
    CHECK_FALSE(hist.snapshot(key)->bars.isEmpty());
}

TEST_CASE("one built indicator module serves instances with different inputs, without rebuilding", "[ui][integration][indicators]") {
    // The MA module the build put in bin (built once through the indicator pipeline).
    const QString path = QCoreApplication::applicationDirPath() + "/share/swa/plugins/swa_ma.ntfplugin" SWA_TEST_MODULE_SUFFIX;
    if (!QFileInfo::exists(path)) SKIP("the bundled EMA module is built with the app (target swa_bundle)");
    auto mod = trading::plugin::PluginModule::load(path.toStdString(), trading::plugin::TrustDecision{true, "test"});
    REQUIRE(mod);
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    fx::FxService fx(hub, hist, master, *s.market);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    int lookups = 0;
    host.set_module_lookup([&](const QString& id) -> std::optional<trading::plugin::PluginModule> {
        ++lookups;
        if (id == "swa.ma") return mod.value();
        return std::nullopt;
    });
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.fx = &fx;
    ctx.indicators = &host;
    Instrument in;
    in.code = "EMAT";
    in.exchange = "US";
    in.currency = "USD";
    in.synthetic = true;
    in.id = master.ensure(in);
    QVector<BarRec> bars;
    std::vector<double> closes;
    QDate d(2026, 3, 2);
    while (bars.size() < 60) {
        if (d.dayOfWeek() <= 5) {
            const double c = 100 + bars.size() * 0.5 + (bars.size() % 3);
            closes.push_back(c);
            bars.push_back(bar(utc(d.year(), d.month(), d.day()), c, c + 1, c - 1, c, 1000, 86400000LL));
        }
        d = d.addDays(1);
    }
    s.market->write_bars(in.id, SourceInterval::D1, bars);
    ui::ChartWindow w(ctx, "chart-ema");
    w.set_instrument(in);
    // Three EMAs of one script: lengths 7, 14 and 20, plus a saved value the script never declared.
    w.add_indicator("swa.ma", QJsonObject{{"ma_type", "ema"}, {"length", 7}});
    w.add_indicator("swa.ema", QJsonObject{{"length", 14}});  // the former EMA id still works
    w.add_indicator("swa.ma", QJsonObject{{"ma_type", "ema"}, {"length", 20}, {"color", "#FF0000FF"}});
    QVector<chart::LayerItem> items;
    for (const auto& l : w.layers())
        for (const auto& it : l.items) items.push_back(it);
    REQUIRE(items.size() == 3);
    auto last_value = [&](const chart::LayerItem& it) {
        const auto* st = host.study(w.study_uid(it.id));
        if (!st) return std::nan("");
        auto p = st->model.plots.find(1);
        return p == st->model.plots.end() || p->second.values.empty() ? std::nan("") : p->second.values.back();
    };
    for (int i = 0; i < 100; ++i) {
        spin(30);
        if (std::isfinite(last_value(items[0])) && std::isfinite(last_value(items[1])) && std::isfinite(last_value(items[2]))) break;
    }
    auto ema = [&](int n) {
        double e = 0;
        for (int i = 0; i < n; ++i) e += closes[i] / n;
        for (std::size_t i = n; i < closes.size(); ++i) e += (closes[i] - e) * 2.0 / (n + 1);
        return e;
    };
    CHECK(last_value(items[0]) == Approx(ema(7)));
    CHECK(last_value(items[1]) == Approx(ema(14)));
    CHECK(last_value(items[2]) == Approx(ema(20)));
    // The legend and layer manager show each instance's inputs.
    CHECK(w.input_summary(items[0]).startsWith("EMA 7 close"));
    CHECK(w.input_summary(items[2]).startsWith("EMA 20 close"));
    // The undeclared saved value was dropped from the item, not reported on every reload.
    spin(50);
    for (const auto& l : w.layers())
        for (const auto& it : l.items)
            if (it.id == items[2].id) CHECK(it.inputs == QJsonObject{{"ma_type", "ema"}, {"length", 20}});
    CHECK(host.study(w.study_uid(items[2].id))->notices.isEmpty());
    // The Settings dialog: OK keeps a new length as one undo step; Cancel restores the previous one.
    auto length_of = [&](const QString& id) {
        for (const auto& l : w.layers())
            for (const auto& it : l.items)
                if (it.id == id) return it.inputs.value("length").toInt();
        return -1;
    };
    auto edit_length = [&](int value, bool ok) {
        QTimer::singleShot(150, [value, ok] {
            auto* dlg = qobject_cast<ui::LayerSettingsDialog*>(QApplication::activeModalWidget());
            CHECK(dlg);
            if (!dlg) return;
            dlg->findChildren<QSpinBox*>().front()->setValue(value);  // the first input is Length
            auto* bb = dlg->findChild<QDialogButtonBox*>();
            bb->button(ok ? QDialogButtonBox::Ok : QDialogButtonBox::Cancel)->click();
        });
        w.edit_item_settings(items[0].id);
    };
    edit_length(9, true);
    CHECK(length_of(items[0].id) == 9);
    edit_length(30, false);
    CHECK(length_of(items[0].id) == 9);
    w.undo();
    CHECK(length_of(items[0].id) == 7);
    // A saved default applies to new instances.
    s.user->set_setting("indicator_defaults/swa.ma", QJsonObject{{"inputs", QJsonObject{{"length", 9}}}}.toVariantMap());
    w.add_indicator("swa.ma");
    bool found = false;
    for (const auto& l : w.layers())
        for (const auto& it : l.items)
            if (it.inputs == QJsonObject{{"length", 9}}) found = true;
    CHECK(found);
}

namespace {
// A local stand-in for EODHD's WebSocket endpoint: answers each connection with `answer`
// (or closes it when empty) and counts connections.
struct FakeWsServer {
    QWebSocketServer server{"fake", QWebSocketServer::NonSecureMode};
    QString answer;
    int connections{0};
    QList<QWebSocket*> clients;
    explicit FakeWsServer(QString a) : answer(std::move(a)) {
        REQUIRE(server.listen(QHostAddress::LocalHost, 0));
        QObject::connect(&server, &QWebSocketServer::newConnection, [this] {
            auto* c = server.nextPendingConnection();
            ++connections;
            clients << c;
            if (answer.isEmpty()) c->close();
            else c->sendTextMessage(answer);
        });
    }
    QString base() const { return QString("ws://127.0.0.1:%1/").arg(server.serverPort()); }
};
std::pair<eodhd::WsProbeResult, QString> probe(const QString& base) {
    std::optional<std::pair<eodhd::WsProbeResult, QString>> out;
    QObject ctx;
    eodhd::probe_websocket(base, "TESTKEY", &ctx, 3000, [&](eodhd::WsProbeResult r, QString why) { out = std::pair{r, why}; });
    for (int i = 0; i < 200 && !out; ++i) spin(20);
    REQUIRE(out);
    return *out;
}
}  // namespace

TEST_CASE("the WebSocket test tells an allowed key from a refused one", "[eodhd][plan]") {
    // EODHD's answers, as observed: an accepted key, and a refused one (note the field name).
    FakeWsServer ok(R"({"status_code":200,"message":"Authorized"})");
    CHECK(probe(ok.base()).first == eodhd::WsProbeResult::Available);
    FakeWsServer refused(R"({"status":403,"message":"Server error"})");
    const auto r = probe(refused.base());
    CHECK(r.first == eodhd::WsProbeResult::Refused);
    CHECK(r.second.contains("403"));
    FakeWsServer closes("");  // closes without answering
    CHECK(probe(closes.base()).first == eodhd::WsProbeResult::Refused);
    QString dead;
    {
        FakeWsServer gone("x");
        dead = gone.base();
    }  // nothing listens there any more
    CHECK(probe(dead).first == eodhd::WsProbeResult::Unknown);
}

TEST_CASE("a refused stream stops reconnecting and reports it", "[eodhd][plan]") {
    FakeWsServer refused(R"({"status":403,"message":"Server error"})");
    hub::DataHub hub;
    eodhd::WsManager ws(hub, refused.base());
    ws.set_api_key("TESTKEY");
    QString why;
    QObject::connect(&ws, &eodhd::WsManager::refused, [&](const QString&, const QString& m) { why = m; });
    eodhd::WsSymbol s;
    s.stream = eodhd::Stream::US;
    s.ws_symbol = "AAPL";
    s.instrument = 1;
    ws.set_subscriptions({s});
    for (int i = 0; i < 100 && why.isEmpty(); ++i) spin(20);
    CHECK(why.contains("403"));
    spin(2500);  // the reconnect back-off starts at about 1 s
    CHECK(refused.connections == 1);
    ws.shutdown();
}

TEST_CASE("the plan monitor learns what the key allows and locks out the rest", "[eodhd][plan]") {
    TempStores s;
    hub::DataHub hub;
    struct FakeEod final : eodhd::HttpTransport {
        void get(const QUrl& url, const QByteArray&, std::function<void(eodhd::HttpResponse)> done) override {
            eodhd::HttpResponse r;
            const QString p = url.path();
            if (p.endsWith("/user")) {
                r.status = 200;
                r.body = R"({"dailyRateLimit":20,"apiRequests":0,"subscriptionType":"free"})";
            } else if (p.contains("/intraday/")) {
                r.status = 403;
            } else if (p.contains("/real-time/")) {
                r.status = 200;
                r.body = R"({"code":"AAPL.US","timestamp":1700000000,"open":1,"high":1,"low":1,"close":1,"volume":1,"previousClose":1})";
            } else {
                r.status = 404;
            }
            QTimer::singleShot(1, [done, r] { done(r); });
        }
    };
    eodhd::RequestPlanner planner(hub, *s.market, std::make_unique<FakeEod>(), "https://fake.invalid/api/");
    planner.set_api_key("TESTKEY");
    eodhd::EodhdClient client(planner);
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    history::QuoteService quotes(hub, hist, cal);
    app::EodhdLiveProvider live(hub, client, quotes);
    app::PlanMonitor plan(hub, *s.user, planner, live, hist);
    plan.set_probe([](const QString&, app::PlanMonitor::ProbeDone done) {
        QTimer::singleShot(1, [done] { done(eodhd::WsProbeResult::Refused, "the real-time stream refused the key (403 Server error)"); });
    });
    plan.start("TESTKEY");
    planner.sync_user();
    // One intraday refusal for a US symbol settles intraday; a delayed quote confirms delayed quotes.
    client.intraday("AAPL.US", SourceInterval::M5, 1700000000, 1700086400, eodhd::Interactive, [](auto, auto, auto) {});
    client.real_time({"AAPL.US"}, eodhd::PanelRefresh, [](auto, auto) {});
    for (int i = 0; i < 100 && !(plan.settled() && plan.features().intraday == hub::Availability::No &&
                                  plan.features().delayed_quotes == hub::Availability::Yes);
         ++i)
        spin(20);
    const auto f = hub.last(hub::PlanTopic{});
    REQUIRE(f);
    CHECK(f->realtime == hub::Availability::No);
    CHECK(f->realtime_note.contains("403"));
    CHECK(f->intraday == hub::Availability::No);
    CHECK(f->delayed_quotes == hub::Availability::Yes);
    CHECK(f->plan == "free");
    CHECK(!hist.intraday_available());  // no more intraday requests
    // Without a stream every demand is polled.
    Instrument in;
    in.code = "AAPL";
    in.exchange = "US";
    in.id = master.ensure(in);
    live.set_demands({{in, 1}}, {});
    const auto st = hub.last(hub::FeedStatusTopic{in.id});
    REQUIRE(st);
    CHECK(st->state == "delayed");
    // Saved per key: the same key starts from what was learnt, another key from unknown.
    app::PlanMonitor again(hub, *s.user, planner, live, hist);
    again.set_probe([](const QString&, app::PlanMonitor::ProbeDone) {});  // never answers
    again.start("TESTKEY");
    CHECK(again.features().intraday == hub::Availability::No);
    CHECK(again.features().realtime == hub::Availability::No);
    again.start("ANOTHERKEY");
    CHECK(again.features().intraday == hub::Availability::Unknown);
    CHECK(hist.intraday_available());
    live.shutdown();
}

TEST_CASE("streamed symbols that never deliver while their market is open fall back to polling", "[eodhd][plan]") {
    // A stream that accepts the key but only carries ETH-USD (as test keys carry only some symbols).
    QWebSocketServer server("fake", QWebSocketServer::NonSecureMode);
    REQUIRE(server.listen(QHostAddress::LocalHost, 0));
    QObject::connect(&server, &QWebSocketServer::newConnection, [&] {
        auto* c = server.nextPendingConnection();
        c->sendTextMessage(R"({"status_code":200,"message":"Authorized"})");
        QObject::connect(c, &QWebSocket::textMessageReceived, c, [c](const QString& msg) {
            if (msg.contains("subscribe")) c->sendTextMessage(R"({"s":"ETH-USD","p":2000.5,"q":0.1,"t":1700000000000})");
        });
    });
    TempStores s;
    hub::DataHub hub;
    struct NoRest final : eodhd::HttpTransport {
        void get(const QUrl&, const QByteArray&, std::function<void(eodhd::HttpResponse)> done) override {
            eodhd::HttpResponse r;
            r.status = 404;
            QTimer::singleShot(1, [done, r] { done(r); });
        }
    };
    eodhd::RequestPlanner planner(hub, *s.market, std::make_unique<NoRest>(), "https://fake.invalid/api/");
    planner.set_api_key("TESTKEY");
    eodhd::EodhdClient client(planner);
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    history::QuoteService quotes(hub, hist, cal);
    app::EodhdLiveProvider live(hub, client, quotes, &cal, QString("ws://127.0.0.1:%1/").arg(server.serverPort()));
    live.set_api_key("TESTKEY");
    live.set_silence_check(600, 100);
    live.set_websockets_available(true);
    auto make = [&](const QString& code) {
        Instrument in;
        in.code = code;
        in.exchange = "CC";  // crypto: always open
        in.id = master.ensure(in);
        return in;
    };
    const Instrument btc = make("BTC-USD"), eth = make("ETH-USD");
    live.set_demands({{btc, 1}, {eth, 1}}, {});
    CHECK(hub.last(hub::FeedStatusTopic{btc.id})->state == "live");
    for (int i = 0; i < 100 && live.silent_symbols().isEmpty(); ++i) spin(30);
    CHECK(live.silent_symbols() == QSet<QString>{"crypto:BTC-USD"});
    const auto b = hub.last(hub::FeedStatusTopic{btc.id});
    CHECK(b->state == "delayed");
    CHECK(b->message.contains("delivers nothing"));
    CHECK(hub.last(hub::FeedStatusTopic{eth.id})->state == "live");  // it delivered: stays streamed
    live.shutdown();
}

TEST_CASE("a chart window locks out intraday when the plan lacks it", "[ui][plan]") {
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
    ui::ChartWindow w(ctx, "chart-plan");
    w.set_interval(Interval::M5);
    CHECK(w.interval() == Interval::M5);
    hub::PlanFeatures f;
    f.intraday = hub::Availability::No;
    hub.publish(hub::PlanTopic{}, f);
    spin(50);
    CHECK(w.interval() == Interval::D1);  // switched to daily
    w.set_interval(Interval::H1);         // e.g. from a linked window
    CHECK(w.interval() == Interval::D1);
    auto* combo = w.findChild<QComboBox*>();
    REQUIRE(combo);
    auto* model = qobject_cast<QStandardItemModel*>(combo->model());
    REQUIRE(model);
    CHECK(!model->item(combo->findData(int(Interval::M5)))->isEnabled());
    CHECK(model->item(combo->findData(int(Interval::D1)))->isEnabled());
    f.intraday = hub::Availability::Yes;  // e.g. after an upgrade
    hub.publish(hub::PlanTopic{}, f);
    spin(50);
    CHECK(model->item(combo->findData(int(Interval::M5)))->isEnabled());
}

TEST_CASE("switching a symbol to Delayed in Live symbols gives it no stream slot, only the delayed feed", "[live]") {
    TempStores s;
    hub::DataHub hub;
    market::InstrumentMaster master(*s.market, "");
    history::LiveBarBuilder builder(hub, *s.market);
    struct FakeLive final : market::ILiveProvider {
        QVector<QPair<Instrument, int>> last;
        void set_demands(const QVector<QPair<Instrument, int>>& i, const QVector<QPair<QString, int>>&) override { last = i; }
    } provider;
    app::LiveCoordinator coordinator(hub, master, builder, &provider);
    Instrument btc;
    btc.code = "BTC-USD";
    btc.exchange = "CC";
    btc.currency = "USD";
    btc.id = master.ensure(btc);
    QObject chart, watchlist;
    chart.setProperty("swaLiveUser", "Chart: BTC-USD.CC - 5m");
    watchlist.setProperty("swaLiveUser", "Watchlist");
    auto d1 = hub.subscribe(hub::TradeTopic{btc.id}, &chart, [](const hub::TradeEvent&) {}, hub::Throttle::none(), hub::ChartDemand);
    auto d2 = hub.subscribe(hub::TradeTopic{btc.id}, &watchlist, [](const hub::TradeEvent&) {}, hub::Throttle::none(), hub::WatchlistDemand);
    QVector<hub::LiveSymbol> rows;
    auto rows_sub = hub.subscribe(hub::LiveSymbolsTopic{}, &chart, [&](const QVector<hub::LiveSymbol>& r) { rows = r; });
    hub::FeedStatus feed;
    auto feed_sub = hub.subscribe(hub::FeedStatusTopic{btc.id}, &chart, [&](const hub::FeedStatus& f) { feed = f; });
    spin(400);
    REQUIRE(provider.last.size() == 1);
    CHECK(provider.last[0].first.id == btc.id);
    CHECK(provider.last[0].second == hub::ChartDemand);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].name == "BTC-USD.CC");
    CHECK(rows[0].users == QStringList{"Chart: BTC-USD.CC - 5m", "Watchlist"});
    CHECK_FALSE(rows[0].muted);
    // Switched to Delayed: still fed, but only as a delayed (polled) symbol, never a stream slot.
    hub.publish(hub::LiveMutedTopic{}, QStringList{"BTC-USD.CC"});
    spin(400);
    REQUIRE(provider.last.size() == 1);
    CHECK(provider.last[0].second == hub::DelayedDemand);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].muted);
    CHECK(rows[0].users.size() == 2);
    // Nothing wants it any more: still listed, so it can be switched back on.
    d1.reset();
    d2.reset();
    spin(400);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].muted);
    CHECK(rows[0].users.isEmpty());
    CHECK(rows[0].instrument == btc.id);
    hub.publish(hub::LiveMutedTopic{}, QStringList{});
    spin(400);
    CHECK(rows.isEmpty());
}

TEST_CASE("a chart window's Live toggle switches it to the delayed feed and is saved", "[ui][live]") {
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
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    const QString key = QString::number(in.id);
    ui::ChartWindow w(ctx, "chart-live");
    w.set_instrument(in);
    w.set_interval(Interval::M5);
    CHECK(hub.demand_priority("trade", key) == hub::ChartDemand);
    CHECK(hub.demand_users("trade", key) == QStringList{"Chart: SYNTH.US - 5m"});
    w.set_live(false);
    CHECK(hub.demand_priority("trade", key) == hub::DelayedDemand);  // delayed quotes, the stream slot is free
    CHECK(w.state()["live"].toBool() == false);
    {
        ui::ChartWindow w2(ctx, "chart-live-2");
        w2.restore(w.state());
        CHECK_FALSE(w2.live());
        CHECK(hub.demand_priority("trade", key) == hub::DelayedDemand);
    }
    w.set_live(true);
    CHECK(hub.demand_priority("trade", key) == hub::ChartDemand);
    // Switched to Delayed in the Live symbols panel: the window keeps its own toggle on but asks for delayed quotes.
    hub.publish(hub::LiveMutedTopic{}, QStringList{"SYNTH.US"});
    spin(50);
    CHECK(w.live());
    CHECK_FALSE(w.live_effective());
    CHECK(hub.demand_priority("trade", key) == hub::DelayedDemand);
    hub.publish(hub::LiveMutedTopic{}, QStringList{});
    spin(50);
    CHECK(w.live_effective());
    CHECK(hub.demand_priority("trade", key) == hub::ChartDemand);
}

namespace {
Millis utc_ms(int y, int mo, int d, int h, int mi = 0) {
    return QDateTime(QDate(y, mo, d), QTime(h, mi), QTimeZone::UTC).toMSecsSinceEpoch();
}
const BarRec* bar_at(const BarSeriesPtr& s, Millis t) {
    for (const auto& b : s->bars)
        if (b.t == t) return &b;
    return nullptr;
}
}  // namespace

TEST_CASE("exchange calendars from EODHD: lunch breaks, extended hours, holidays and early closes", "[market][calendar]") {
    // v2 (this year's holidays and early closes, extended hours) merged with v1 (holiday history).
    const QJsonObject v2 = QJsonDocument::fromJson(R"({"Name":"Synthetic","Code":"US","Timezone":"America/New_York",
        "TradingHours":{"Open":"09:30:00","Close":"16:00:00","WorkingDays":"Mon, Tue, Wed, Thu, Fri",
                        "PreMarketOpen":"04:00:00","PreMarketClose":"09:30:00","AfterHoursOpen":"16:00:00","AfterHoursClose":"20:00:00"},
        "ExchangeHolidays":{"2026-11-26":{"Holiday":"Thanksgiving","Type":"Official"},
                            "2026-11-27":{"Holiday":"Day after Thanksgiving","Type":"EarlyClose","EarlyClose":"13:00:00"}}})")
                               .object();
    const QJsonObject v1 = QJsonDocument::fromJson(R"({"Timezone":"America/New_York",
        "TradingHours":{"Open":"09:30:00","Close":"16:00:00","WorkingDays":"Mon,Tue,Wed,Thu,Fri"},
        "ExchangeHolidays":{"0":{"Holiday":"Old holiday","Date":"2016-01-01","Type":"official"},
                            "1":{"Holiday":"Thanksgiving","Date":"2026-11-26","Type":"official"}},
        "ExchangeEarlyCloseDays":{"0":{"Holiday":"Christmas Eve","Date":"2026-12-24","Type":"official","EarlyClose":"13:00"}}})")
                               .object();
    const QJsonObject merged = eodhd::EodhdClient::merge_exchange_calendar(v2, v1);
    CHECK(merged["source"].toString() == "v2");
    CHECK(merged["PreMarketOpen"].toString() == "04:00:00");
    CHECK(merged["Holidays"].toArray().size() == 2);  // 2016-01-01 and 2026-11-26, once each
    CHECK(merged["EarlyCloses"].toObject().size() == 2);
    TempStores s;
    store::ExchangeRow row;
    row.code = "US";
    row.details = merged;
    row.details_fetched_at = QDateTime::currentMSecsSinceEpoch();
    s.market->upsert_exchange(row);
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    QStringList asked;
    cal.set_details_wanted([&](const QString& e) { asked << e; });
    CHECK(cal.is_open("US", utc_ms(2026, 11, 26, 15)) == false);  // Thanksgiving, 10:00 New York
    CHECK(cal.is_open("US", utc_ms(2026, 11, 27, 17, 30)) == true);  // 12:30, before the early close
    CHECK(cal.is_open("US", utc_ms(2026, 11, 27, 18, 30)) == false);  // 13:30, after it
    CHECK(cal.is_open("US", utc_ms(2026, 11, 27, 21, 30), SessionMode::Extended) == true);   // after-hours runs to 17:00
    CHECK(cal.is_open("US", utc_ms(2026, 11, 27, 22, 30), SessionMode::Extended) == false);
    CHECK(cal.is_open("US", utc_ms(2026, 11, 30, 10), SessionMode::Extended) == true);  // 05:00 pre-market
    CHECK(cal.is_open("US", utc_ms(2026, 11, 30, 10)) == false);
    CHECK(cal.is_open("US", utc_ms(2026, 12, 24, 19)) == false);  // v1's early close: 14:00 on Christmas Eve
    CHECK(asked.isEmpty());  // fresh details: nothing to fetch
    // A lunch break splits the regular session.
    QJsonObject hk;
    hk["Timezone"] = "Asia/Hong_Kong";
    hk["Open"] = "09:30:00";
    hk["Close"] = "16:00:00";
    hk["WorkingDays"] = "Mon, Tue, Wed, Thu, Fri";
    hk["LunchBreakStart"] = "12:00:00";
    hk["LunchBreakEnd"] = "13:00:00";
    const auto sessions = market::MarketCalendar::from_details("HK", hk);
    REQUIRE(sessions.regular.segments.size() == 2);
    CHECK(sessions.regular.segments[0].end_minute == 12 * 60);
    CHECK(sessions.regular.segments[1].start_minute == 13 * 60);
    // An exchange with no details is asked for, once.
    cal.sessions("LSE");
    cal.sessions("LSE");
    CHECK(asked == QStringList{"LSE"});
}

TEST_CASE("a series keeps a slot for every period of trading time: missing, not yet published, or quiet", "[history][gaps]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    s.market->negative_put("no1m:SYNTH.US", QDateTime::currentMSecsSinceEpoch() + 86400000LL);  // a 5-minute source
    // Monday 16 Nov 2026, regular hours 09:30-16:00 New York = 14:30-21:00 UTC.
    QVector<BarRec> bars;
    QVector<Millis> quiet;
    for (Millis t = utc_ms(2026, 11, 16, 14, 30); t < utc_ms(2026, 11, 16, 21); t += 300000) {
        if (t >= utc_ms(2026, 11, 16, 16) && t < utc_ms(2026, 11, 16, 16, 30)) continue;  // 11:00-11:30: no data
        if (t == utc_ms(2026, 11, 16, 17)) {
            quiet << t;  // 12:00: EODHD's empty row, nothing traded
            continue;
        }
        bars << bar(t, 10, 11, 9, 10.5, 100, 300000);
    }
    bars << bar(utc_ms(2026, 11, 16, 21), 10.5, 10.6, 10.4, 10.55, 5000, 300000);  // 16:00 closing auction
    bars << bar(utc_ms(2026, 11, 16, 11), 10, 10, 10, 10, 10, 300000);             // 06:00 pre-market
    bars << bar(utc_ms(2026, 11, 21, 15), 10, 10, 10, 10, 10, 300000);             // a Saturday: outside hours
    for (Millis t = utc_ms(2026, 11, 17, 14, 30); t < utc_ms(2026, 11, 17, 15); t += 300000) bars << bar(t, 11, 12, 10, 11.5, 100, 300000);
    std::sort(bars.begin(), bars.end(), [](const BarRec& a, const BarRec& b) { return a.t < b.t; });
    s.market->write_bars(in.id, SourceInterval::M5, bars);
    s.market->write_no_trade(in.id, SourceInterval::M5, quiet);
    // EODHD's data is final up to Tuesday 00:00; after that it may still arrive.
    s.market->add_coverage(in.id, SourceInterval::M5, utc_ms(2026, 11, 16, 0), utc_ms(2026, 11, 17, 0), 0);
    s.market->add_coverage(in.id, SourceInterval::M5, utc_ms(2026, 11, 17, 0), QDateTime::currentMSecsSinceEpoch(), 1);
    history::HistoryService hist(*s.market, cal, master, hub);
    const SeriesKey key{in.id, Interval::M5, SessionMode::Regular, AdjustMode::Raw, {}};
    const auto series = hist.build_now(key, utc_ms(2026, 11, 16, 0));
    REQUIRE(series);
    CHECK(series->source == "5m");
    // 11:00-11:30 keeps its six slots, marked missing.
    for (Millis t = utc_ms(2026, 11, 16, 16); t < utc_ms(2026, 11, 16, 16, 30); t += 300000) {
        const BarRec* h = bar_at(series, t);
        REQUIRE(h);
        CHECK(is_placeholder(*h));
        CHECK((h->status & kBarMissing));
        CHECK(std::isnan(h->c));
    }
    CHECK(series->missing_slots == 6);
    // The quiet slot is compressed like a closure: no bar and no placeholder.
    CHECK(bar_at(series, utc_ms(2026, 11, 16, 17)) == nullptr);
    // The closing auction is kept and labelled; pre-market is left out of a regular-hours chart; the
    // Saturday bar is outside trading hours and counted.
    REQUIRE(bar_at(series, utc_ms(2026, 11, 16, 21)));
    CHECK((bar_at(series, utc_ms(2026, 11, 16, 21))->status & kBarAuction));
    CHECK(bar_at(series, utc_ms(2026, 11, 16, 11)) == nullptr);
    CHECK(series->outside_hours == 1);
    CHECK(series->notice.contains("outside trading hours"));
    // Tuesday after 10:00: not yet published (EODHD's data there is not final).
    const BarRec* p = bar_at(series, utc_ms(2026, 11, 17, 15));
    REQUIRE(p);
    CHECK((p->status & kBarPending));
    CHECK(series->pending_slots > 0);
    // Placeholders go to indicators as missing bars.
    CHECK(history::HistoryService::to_ntf(*p, true).missing);
    CHECK_FALSE(history::HistoryService::to_ntf(*bar_at(series, utc_ms(2026, 11, 16, 14, 30)), true).missing);
}

TEST_CASE("1-minute data: a short quiet spell is compressed, a long hole is marked; partial bars are incomplete", "[history][gaps]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument coin;
    coin.code = "QUIET-USD";
    coin.exchange = "CC";
    coin.currency = "USD";
    coin.id = master.ensure(coin);
    QVector<BarRec> bars;
    for (Millis t = utc_ms(2026, 11, 16, 0); t < utc_ms(2026, 11, 16, 2); t += 60000) {
        if (t >= utc_ms(2026, 11, 16, 0, 30) && t < utc_ms(2026, 11, 16, 0, 40)) continue;  // 10 minutes: quiet
        if (t >= utc_ms(2026, 11, 16, 1, 0) && t < utc_ms(2026, 11, 16, 1, 20)) continue;   // 20 minutes: missing
        bars << bar(t, 100, 101, 99, 100.5);
    }
    s.market->write_bars(coin.id, SourceInterval::M1, bars);
    s.market->add_coverage(coin.id, SourceInterval::M1, utc_ms(2026, 11, 16, 0), utc_ms(2026, 11, 16, 2), 0);
    history::HistoryService hist(*s.market, cal, master, hub);
    const auto m1 = hist.build_now(SeriesKey{coin.id, Interval::M1, SessionMode::Regular, AdjustMode::Raw, {}}, utc_ms(2026, 11, 16, 0));
    REQUIRE(m1);
    CHECK(bar_at(m1, utc_ms(2026, 11, 16, 0, 35)) == nullptr);  // compressed
    for (Millis t = utc_ms(2026, 11, 16, 1, 0); t < utc_ms(2026, 11, 16, 1, 20); t += 60000) {
        const BarRec* h = bar_at(m1, t);
        REQUIRE(h);
        CHECK((h->status & kBarMissing));
    }
    // 15-minute bars from 5-minute data: a missing 5-minute slot makes its bar incomplete; a slot
    // in which nothing traded does not.
    Instrument st;
    st.code = "PART";
    st.exchange = "US";
    st.currency = "USD";
    st.id = master.ensure(st);
    s.market->negative_put("no1m:PART.US", QDateTime::currentMSecsSinceEpoch() + 86400000LL);
    QVector<BarRec> b5;
    for (Millis t = utc_ms(2026, 11, 16, 14, 30); t < utc_ms(2026, 11, 16, 21); t += 300000) {
        if (t == utc_ms(2026, 11, 16, 15, 5) || t == utc_ms(2026, 11, 16, 15, 20)) continue;
        b5 << bar(t, 10, 11, 9, 10.5, 100, 300000);
    }
    s.market->write_bars(st.id, SourceInterval::M5, b5);
    s.market->write_no_trade(st.id, SourceInterval::M5, {utc_ms(2026, 11, 16, 15, 20)});
    s.market->add_coverage(st.id, SourceInterval::M5, utc_ms(2026, 11, 16, 0), utc_ms(2026, 11, 17, 0), 0);
    const auto m15 = hist.build_now(SeriesKey{st.id, Interval::M15, SessionMode::Regular, AdjustMode::Raw, {}}, utc_ms(2026, 11, 16, 0));
    REQUIRE(m15);
    REQUIRE(bar_at(m15, utc_ms(2026, 11, 16, 15, 0)));
    CHECK((bar_at(m15, utc_ms(2026, 11, 16, 15, 0))->status & kBarIncomplete));        // 10:05 New York missing
    REQUIRE(bar_at(m15, utc_ms(2026, 11, 16, 15, 15)));
    CHECK_FALSE((bar_at(m15, utc_ms(2026, 11, 16, 15, 15))->status & kBarIncomplete));  // 10:20 had no trades
    CHECK_FALSE((bar_at(m15, utc_ms(2026, 11, 16, 14, 30))->status & kBarIncomplete));
}

TEST_CASE("the chart draws a slot run without data as a band that keeps its width", "[chart][gaps]") {
    auto series = std::make_shared<BarSeries>();
    series->interval = Interval::M1;
    const Millis t0 = utc_ms(2026, 11, 27, 22);
    for (int i = 0; i < 200; ++i) {
        BarRec b = bar(t0 + i * 60000LL, 100, 101, 99, 100.5);
        if (i >= 120 && i < 150) {
            b.o = b.h = b.l = b.c = kNaN;
            b.v = kNaN;
            b.status = i < 140 ? kBarMissing : kBarPending;
        }
        series->bars << b;
    }
    chart::ChartView v;
    v.resize(800, 500);
    v.set_header("BTC-USD.CC", "USD", Interval::M1, 2);
    v.set_series(series, false);
    CHECK(v.display_bars().size() == 200);  // the slots keep their places on the axis
    const auto gaps = v.data_gaps();
    REQUIRE(gaps.size() == 2);
    CHECK(gaps[0].first == 120);
    CHECK(gaps[0].last == 139);
    CHECK_FALSE(gaps[0].pending);
    CHECK(gaps[0].trading == 20 * 60000LL);
    CHECK(gaps[1].pending);
    v.set_render_log(true);
    v.grab();
    CHECK(v.render_log().filter("gap 120..139 missing minutes=20").size() == 1);
    CHECK(v.render_log().filter("gap 140..149 pending minutes=10").size() == 1);
}

TEST_CASE("the transaction dialog shows only what applies, marks what is required and completes the price", "[ui][portfolio]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    fx::FxService fx(hub, hist, master, *s.market);
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.fx = &fx;
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.name = "Synthetic Corp";
    in.id = master.ensure(in);
    store::TxnRow initial;
    initial.symbol = "SYNTH.US";
    ui::TransactionDialog d(ctx, initial);
    auto field = [&](const char* n) { return d.findChild<QWidget*>(n); };
    auto* type = d.findChild<QComboBox*>("type");
    auto* units = d.findChild<QDoubleSpinBox*>("units");
    auto* price = d.findChild<QDoubleSpinBox*>("price");
    auto* total = d.findChild<QDoubleSpinBox*>("total");
    REQUIRE((type && units && price && total));
    // Buy: symbol, units, price and total required (red, " *"); the amount does not apply.
    CHECK(d.row_label(field("symbol")) == "Symbol *");
    CHECK(d.row_label(field("units")) == "Units *");
    CHECK(d.row_label(field("price")) == "Price per unit *");
    CHECK(d.row_label(field("transaction_currency")) == "Transaction currency *");
    CHECK(d.row_label(field("date")) == "Transaction date");  // optional
    CHECK(d.row_label(field("fee")) == "Trading fee");
    CHECK_FALSE(d.row_visible(field("amount")));
    // Name, ticker and instrument currency come from the symbol as text, not input boxes.
    CHECK(qobject_cast<QLabel*>(field("name")));
    CHECK(qobject_cast<QLabel*>(field("instrument_currency")));
    CHECK(qobject_cast<QLabel*>(field("name"))->text() == "Synthetic Corp");
    CHECK(qobject_cast<QLabel*>(field("instrument_currency"))->text() == "USD");
    // Units x price = total, whichever price was typed: price then units...
    price->setValue(10);
    units->setValue(5);
    CHECK(total->value() == Catch::Approx(50));
    // ...and total then units gives the price.
    total->setValue(300);
    units->setValue(6);
    CHECK(price->value() == Catch::Approx(50));
    CHECK(total->value() == Catch::Approx(300));
    const QString shots = qEnvironmentVariable("SWA_TEST_SHOTS");  // optional screenshots for review
    if (!shots.isEmpty()) {
        d.show();
        spin(50);
        d.grab().save(shots + "/txn_buy.png");
    }
    // Deposit: no symbol, units or price at all; the amount is required.
    type->setCurrentIndex(type->findData("deposit"));
    CHECK_FALSE(d.row_visible(field("symbol")));
    CHECK_FALSE(d.row_visible(field("units")));
    CHECK_FALSE(d.row_visible(field("price")));
    CHECK_FALSE(d.row_visible(field("name")));
    CHECK(d.row_label(field("amount")) == "Amount deposited *");
    if (!shots.isEmpty()) {
        d.adjustSize();
        spin(50);
        d.grab().save(shots + "/txn_deposit.png");
    }
    // Income: the symbol is optional.
    type->setCurrentIndex(type->findData("income"));
    CHECK(d.row_label(field("symbol")) == "Symbol (optional)");
    CHECK(d.row_label(field("amount")) == "Amount received *");
}

TEST_CASE("a trade's price and fee are in its transaction currency", "[portfolio]") {
    // 10 USD shares bought for 800 GBP plus a 5 GBP fee; on that day 1 GBP = 1.25 USD.
    store::TxnRow buy;
    buy.type = "buy";
    buy.symbol = "SYNTH.US";
    buy.currency = "USD";
    buy.txn_currency = "GBP";
    buy.units = 10;
    buy.price = 80;
    buy.total = 800;
    buy.fee = 5;
    buy.date = utc_ms(2026, 11, 16, 15);
    portfolio::EngineOptions opt;
    opt.base = "GBP";
    opt.include_fees = true;
    auto price = [](const portfolio::Position&, QString*) { return std::make_pair(100.0, 100.0); };  // USD
    auto fx_now = [](const QString& from, const QString& to) { return from == to ? 1.0 : from == "USD" && to == "GBP" ? 0.8 : kNaN; };
    auto fx_at = [](const QString& from, const QString& to, Millis) {
        if (from == to) return 1.0;
        if (from == "GBP" && to == "USD") return 1.25;
        if (from == "USD" && to == "GBP") return 0.8;
        return kNaN;
    };
    const auto v = portfolio::compute({buy}, opt, price, fx_now, fx_at);
    REQUIRE(v.positions.size() == 1);
    const auto& p = v.positions.front();
    CHECK(p.cost_base == Catch::Approx(805));        // paid 805 GBP
    CHECK(p.cost_major == Catch::Approx(1006.25));   // 805 GBP in USD at 1.25
    CHECK(p.avg_cost == Catch::Approx(100.625));     // USD per share
    CHECK(v.summary.cash_by_currency.value("GBP") == Catch::Approx(-805));  // the cash left in GBP
    CHECK(v.summary.fees == Catch::Approx(5));
    CHECK_FALSE(v.summary.fx_missing);
    // A row saved before transaction currencies existed keeps its meaning: price in the instrument currency.
    store::TxnRow old = buy;
    old.txn_currency.clear();
    old.price = 100;
    old.fee = 0;
    const auto v2 = portfolio::compute({old}, opt, price, fx_now, fx_at);
    CHECK(v2.positions.front().cost_major == Catch::Approx(1000));
    CHECK(v2.positions.front().cost_base == Catch::Approx(800));
}

TEST_CASE("delayed snapshots become 1-minute bars", "[live][delayed]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    history::DelayedBarBuilder builder(hub, *s.market, cal);
    QVector<hub::LiveBar> published;
    auto sub = hub.subscribe_direct(hub::LiveBarTopic{7}, [&](const hub::LiveBar& lb) { published << lb; });
    using S = history::DelayedBarBuilder::Snapshot;
    // Monday 16 Nov 2026: New York opens 14:30 UTC. A first snapshot a minute after the open is
    // the whole session so far.
    auto b1 = builder.add(7, "US", S{utc_ms(2026, 11, 16, 14, 31), 100, 100.5, 99.5, 100.2, 5000});
    REQUIRE(b1);
    CHECK(b1->t == utc_ms(2026, 11, 16, 14, 30));
    CHECK(b1->o == 100);
    CHECK(b1->h == 100.5);
    CHECK(b1->l == 99.5);
    CHECK(b1->v == 5000);
    CHECK((b1->status & kBarDelayed));
    CHECK((b1->status & kBarProvisional));
    // The next snapshot: the price moved from 100.2 to 101 and a new session high of 101.4 was made.
    auto b2 = builder.add(7, "US", S{utc_ms(2026, 11, 16, 14, 32), 100, 101.4, 99.5, 101, 7500});
    REQUIRE(b2);
    CHECK(b2->t == utc_ms(2026, 11, 16, 14, 31));  // covers 14:31-14:32
    CHECK(b2->o == 100.2);
    CHECK(b2->c == 101);
    CHECK(b2->h == 101.4);
    CHECK(b2->l == 100.2);
    CHECK(b2->v == 2500);  // the change in session volume
    // An unchanged quote makes nothing.
    CHECK_FALSE(builder.add(7, "US", S{utc_ms(2026, 11, 16, 14, 32), 100, 101.4, 99.5, 101, 7500}));
    // Each snapshot is also published as the session so far, and the bars are stored.
    REQUIRE(published.size() >= 4);
    CHECK(published[0].session);
    CHECK(published[0].bar.o == 100);
    CHECK_FALSE(published[1].session);
    const auto stored = s.market->read_bars(7, SourceInterval::M1, 0, std::numeric_limits<Millis>::max());
    REQUIRE(stored.size() == 2);
    CHECK((stored[1].status & kBarDelayed));
    // Crypto: a first snapshot mid-session is one price; its volume (a rolling 24 hours) is never used.
    auto c1 = builder.add(8, "CC", S{utc_ms(2026, 11, 16, 12, 0), 59000, 60000, 58000, 59500, 1e9});
    REQUIRE(c1);
    CHECK(c1->o == 59500);
    CHECK(c1->h == 59500);
    CHECK(std::isnan(c1->v));
    auto c2 = builder.add(8, "CC", S{utc_ms(2026, 11, 16, 12, 1), 59000, 60000, 58000, 59600, 0.9e9});
    REQUIRE(c2);
    CHECK(c2->o == 59500);
    CHECK(c2->c == 59600);
    CHECK(std::isnan(c2->v));
}

TEST_CASE("a delayed session snapshot sets today's daily bar", "[live][delayed]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    history::HistoryService hist(*s.market, cal, master, hub);
    const SeriesKey key{in.id, Interval::D1, SessionMode::Regular, AdjustMode::Raw, {}};
    hist.open(key);
    spin(100);
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    hub::LiveBar lb;
    lb.instrument = in.id;
    lb.session = true;
    lb.bar.t = now;
    lb.bar.t_end = now + 60000;
    lb.bar.o = 100;
    lb.bar.h = 104;
    lb.bar.l = 98;
    lb.bar.c = 103;
    lb.bar.v = 123456;
    lb.bar.status = kBarProvisional | kBarDelayed;
    hub.publish(hub::LiveBarTopic{in.id}, lb);
    spin(50);
    const auto snap = hist.snapshot(key);
    REQUIRE(snap);
    REQUIRE(snap->tail.size() == 1);
    const BarRec& day = snap->tail.front();
    CHECK(day.t == cal.daily_bar_time("US", cal.trading_date("US", now)));
    CHECK(day.o == 100);
    CHECK(day.h == 104);
    CHECK(day.l == 98);
    CHECK(day.c == 103);
    CHECK(day.v == 123456);
    CHECK((day.status & kBarDelayed));
    CHECK(hist.session_so_far(in.id).valid);
    CHECK(hist.session_so_far(in.id).last == 103);
}

TEST_CASE("a chart's unpublished gap asks for delayed snapshots even when the symbol streams", "[live][delayed]") {
    TempStores s;
    hub::DataHub hub;
    market::InstrumentMaster master(*s.market, "");
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    history::LiveBarBuilder builder(hub, *s.market);
    struct FakeLive final : market::ILiveProvider {
        QVector<QPair<Instrument, int>> last;
        QVector<QPair<Instrument, int>> gap;
        void set_demands(const QVector<QPair<Instrument, int>>& i, const QVector<QPair<QString, int>>&) override { last = i; }
        void set_gap_fill(const QVector<QPair<Instrument, int>>& g) override { gap = g; }
    } provider;
    app::LiveCoordinator coordinator(hub, master, builder, &provider);
    Instrument btc;
    btc.code = "BTC-USD";
    btc.exchange = "CC";
    btc.currency = "USD";
    btc.id = master.ensure(btc);
    QObject chart;
    chart.setProperty("swaLiveUser", "Chart: BTC-USD.CC - 5m");
    QVector<hub::LiveSymbol> rows;
    auto rows_sub = hub.subscribe(hub::LiveSymbolsTopic{}, &chart, [&](const QVector<hub::LiveSymbol>& r) { rows = r; });
    auto live = hub.subscribe(hub::TradeTopic{btc.id}, &chart, [](const hub::TradeEvent&) {}, hub::Throttle::none(), hub::ChartDemand);
    auto gap = hub.subscribe(hub::GapTopic{btc.id, 15}, &chart, [](const hub::QuoteSnapshot&) {}, hub::Throttle::none(), hub::GapFillDemand);
    QObject chart2;
    auto gap5 = hub.subscribe(hub::GapTopic{btc.id, 5}, &chart2, [](const hub::QuoteSnapshot&) {}, hub::Throttle::none(), hub::GapFillDemand);
    spin(400);
    REQUIRE(provider.last.size() == 1);
    CHECK(provider.last[0].second == hub::ChartDemand);  // still streamed: the gap does not change that
    REQUIRE(provider.gap.size() == 1);
    CHECK(provider.gap[0].first.id == btc.id);
    CHECK(provider.gap[0].second == 5);  // two charts with gaps: the smaller interval
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].users == QStringList{"Chart: BTC-USD.CC - 5m"});  // the gap request is not a live user
    gap.reset();
    gap5.reset();
    spin(400);
    CHECK(provider.gap.isEmpty());
    // A gap snapshot for a streamed symbol publishes the session so far but makes no bars.
    history::DelayedBarBuilder delayed(hub, *s.market, cal);
    QVector<hub::LiveBar> published;
    auto lb = hub.subscribe_direct(hub::LiveBarTopic{btc.id}, [&](const hub::LiveBar& b) { published << b; });
    CHECK_FALSE(delayed.add(btc.id, "CC", {utc_ms(2026, 11, 16, 12, 0), 59000, 60000, 58000, 59500, 1e9}, false));
    REQUIRE(published.size() == 1);
    CHECK(published[0].session);
    CHECK(s.market->read_bars(btc.id, SourceInterval::M1, 0, std::numeric_limits<Millis>::max()).isEmpty());
}

TEST_CASE("snapshots are polled 1 s after each bar should be there; the US bulk quote only when cheaper", "[live][delayed]") {
    TempStores s;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    using P = app::EodhdLiveProvider;
    // Delayed symbols: each minute at :01.
    CHECK(P::next_poll_time(&cal, "SIP.BR", 60000, false, utc_ms(2026, 11, 16, 12, 2) + 30000) == utc_ms(2026, 11, 16, 12, 3) + 1000);
    // A 5-minute chart's gap: 1 s after each 5-minute bar.
    CHECK(P::next_poll_time(&cal, "BTC-USD.CC", 300000, true, utc_ms(2026, 11, 16, 12, 2) + 30000) == utc_ms(2026, 11, 16, 12, 5) + 1000);
    CHECK(P::next_poll_time(&cal, "BTC-USD.CC", 300000, true, utc_ms(2026, 11, 16, 12, 5) + 1000) == utc_ms(2026, 11, 16, 12, 10) + 1000);
    // US hourly bars run from the 09:30 New York open (14:30 UTC): they end at :30.
    CHECK(P::next_poll_time(&cal, "AAPL.US", 3600000, true, utc_ms(2026, 11, 16, 14, 37)) == utc_ms(2026, 11, 16, 15, 30) + 1000);
    // ...and the session's last bar ends at the close.
    CHECK(P::next_poll_time(&cal, "AAPL.US", 3600000, true, utc_ms(2026, 11, 16, 20, 40)) == utc_ms(2026, 11, 16, 21, 0) + 1000);
    // EODHD charges 1 call per symbol however they are grouped; ex=US costs 100 for every US share.
    CHECK_FALSE(P::use_us_bulk(50));
    CHECK_FALSE(P::use_us_bulk(100));
    CHECK(P::use_us_bulk(101));
}

TEST_CASE("delayed quotes are polled only while the market trades and just after it closes", "[live][delayed]") {
    TempStores s;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    using P = app::EodhdLiveProvider;
    CHECK(P::should_poll(&cal, "AAPL.US", utc_ms(2026, 11, 16, 15)));            // Monday 10:00 New York
    CHECK(P::should_poll(&cal, "AAPL.US", utc_ms(2026, 11, 16, 21, 10)));        // 10 minutes after the close
    CHECK_FALSE(P::should_poll(&cal, "AAPL.US", utc_ms(2026, 11, 16, 21, 30)));  // 30 minutes after: no calls
    CHECK_FALSE(P::should_poll(&cal, "AAPL.US", utc_ms(2026, 11, 21, 15)));      // Saturday
    CHECK(P::should_poll(&cal, "BTC-USD.CC", utc_ms(2026, 11, 21, 15)));         // crypto trades on Saturdays
    CHECK_FALSE(P::should_poll(&cal, "EURUSD.FOREX", utc_ms(2026, 11, 21, 15)));
    CHECK(P::should_poll(&cal, "GSPC.INDX", utc_ms(2026, 11, 21, 15)));          // hours not known: polled
}

TEST_CASE("a first Buy creates the portfolio and shows as a position", "[portfolio]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    fx::FxService fx(hub, hist, master, *s.market);
    history::QuoteService quotes(hub, hist, cal);
    portfolio::PortfolioService pf(*s.user, *s.market, master, fx, quotes, hub);
    pf.load();
    REQUIRE(s.user->portfolios().size() == 1);  // the default portfolio exists from the start
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    store::TxnRow buy;
    buy.type = "buy";
    buy.symbol = "SYNTH.US";
    buy.instrument = in.id;
    buy.currency = "USD";
    buy.txn_currency = "USD";
    buy.units = 10;
    buy.price = 100;
    buy.total = 1000;
    buy.date = QDateTime::currentMSecsSinceEpoch() - 86400000LL;
    CHECK(pf.add(buy).isEmpty());
    CHECK(pf.transactions().size() == 1);
    REQUIRE(pf.valuation().positions.size() == 1);
    CHECK(pf.valuation().positions.front().units == 10);
    // Even without load(), a transaction has a portfolio to go to.
    TempStores s2;
    portfolio::PortfolioService fresh(*s2.user, *s2.market, master, fx, quotes, hub);
    CHECK(fresh.add(buy).isEmpty());
    CHECK(s2.user->portfolios().size() == 1);
    CHECK(fresh.transactions().size() == 1);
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

TEST_CASE("cache retention removes old intraday bars, their coverage and no-trade rows", "[store]") {
    TempStores s;
    const Millis now = QDateTime::currentMSecsSinceEpoch(), day = 86400000LL;
    s.market->write_bars(9, SourceInterval::M1, {bar(now - 500 * day, 1, 1, 1, 1), bar(now - 10 * day, 2, 2, 2, 2)});
    s.market->add_coverage(9, SourceInterval::M1, now - 501 * day, now - 499 * day, 0);
    s.market->write_no_trade(9, SourceInterval::M1, {now - 500 * day + 60000, now - 10 * day + 60000});
    s.market->prune(SourceInterval::M1, now - 400 * day);
    const auto left = s.market->read_bars(9, SourceInterval::M1, 0, std::numeric_limits<Millis>::max());
    REQUIRE(left.size() == 1);
    CHECK(left[0].c == 2);
    CHECK(s.market->coverage(9, SourceInterval::M1).isEmpty());  // fetched again if needed
    CHECK(s.market->read_no_trade(9, SourceInterval::M1, 0, std::numeric_limits<Millis>::max()).size() == 1);
}

TEST_CASE("live, delayed and closed symbols get distinct icons", "[ui]") {
    const QIcon live = ui::symbol_state_icon(ui::SymbolState::Live);
    const QIcon delayed = ui::symbol_state_icon(ui::SymbolState::Delayed);
    const QIcon closed = ui::symbol_state_icon(ui::SymbolState::Closed);
    CHECK_FALSE(live.isNull());
    CHECK_FALSE(delayed.isNull());
    CHECK_FALSE(closed.isNull());
    CHECK(ui::symbol_state_icon(ui::SymbolState::Unknown).isNull());
    const QImage a = live.pixmap(16, 16).toImage(), b = delayed.pixmap(16, 16).toImage(), c = closed.pixmap(16, 16).toImage();
    CHECK(a != b);
    CHECK(b != c);
    CHECK(a != c);
    CHECK(ui::symbol_state_tip(ui::SymbolState::Delayed).startsWith("Delayed"));
}

TEST_CASE("whether a market is open: forex weekends, crypto always, unknown hours never claimed", "[market]") {
    TempStores s;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    const auto utc = [](int d, int h, int m = 0) {
        return QDateTime(QDate(2026, 11, d), QTime(h, m), QTimeZone::UTC).toMSecsSinceEpoch();
    };
    // 27 Nov 2026 is a Friday, 28 a Saturday, 29 a Sunday, 30 a Monday.
    CHECK(cal.is_open("FOREX", utc(27, 21, 59)) == true);
    CHECK(cal.is_open("FOREX", utc(27, 22, 0)) == false);  // closes Friday 22:00 UTC
    CHECK(cal.is_open("FOREX", utc(28, 22, 0)) == false);  // the Saturday of the GBPEUR question
    CHECK(cal.is_open("FOREX", utc(29, 21, 59)) == false);
    CHECK(cal.is_open("FOREX", utc(29, 22, 0)) == true);   // opens Sunday 22:00 UTC
    CHECK(cal.is_open("CC", utc(28, 22, 0)) == true);      // crypto trades every day
    CHECK(cal.is_open("US", utc(28, 15, 0)) == false);
    CHECK(cal.is_open("US", utc(30, 15, 0)) == true);      // 10:00 New York on a Monday
    CHECK_FALSE(cal.is_open("INDX", utc(28, 3, 0)).has_value());  // index hours are not known
    CHECK_FALSE(cal.is_open("XYZ", utc(30, 3, 0)).has_value());   // nor an unknown exchange's
    // A forex weekend is not a gap in the data; an index night is never marked either.
    CHECK(history::trading_time_between(cal.open_calendar("FOREX"), utc(27, 22, 0), utc(29, 22, 0)) == 0);
    CHECK(history::trading_time_between(cal.open_calendar("FOREX"), utc(27, 21, 0), utc(29, 23, 0)) == 2 * 3600000LL);
    CHECK(history::trading_time_between(cal.open_calendar("INDX"), utc(27, 21, 0), utc(30, 14, 0)) == 0);
}

// ================================================================ other free sources (design 5.8)
namespace {
Instrument crypto_instrument(InstrumentId id, const QString& code) {
    Instrument in;
    in.id = id;
    in.code = code;
    in.exchange = "CC";
    in.currency = "USD";
    return in;
}
}  // namespace

TEST_CASE("free sources map EODHD symbols to their own", "[sources]") {
    const auto all = sources::make_sources();
    auto src = [&](const QString& id) -> const sources::Source& {
        for (const auto& s : all)
            if (s->info().id == id) return *s;
        FAIL("no source " << id.toStdString());
        return *all.front();
    };
    Instrument btc = crypto_instrument(1, "BTC-USD");
    CHECK(src("kraken").map(btc) == "XBTUSD");
    CHECK(src("coinbase").map(btc) == "BTC-USD");
    CHECK(src("binance").map(btc) == "BTCUSDT");
    CHECK(src("alpaca").map(btc).isEmpty());
    CHECK(src("oanda").map(btc).isEmpty());
    Instrument brk;
    brk.code = "BRK-B";
    brk.exchange = "US";
    CHECK(src("alpaca").map(brk) == "BRK.B");
    CHECK(src("kraken").map(brk).isEmpty());
    Instrument fx;
    fx.exchange = "FOREX";
    fx.code = "GBPEUR";
    CHECK(src("oanda").map(fx) == "EUR_GBP!");  // OANDA quotes EUR_GBP: prices are inverted
    fx.code = "EURUSD";
    CHECK(src("oanda").map(fx) == "EUR_USD");
    fx.code = "USDJPY";
    CHECK(src("oanda").map(fx) == "USD_JPY");
    Instrument demo = btc;
    demo.synthetic = true;
    CHECK(src("kraken").map(demo).isEmpty());
    // Every source says what it needs; indexes are unique and named for the chart header.
    QSet<int> idx;
    for (const auto& s : all) {
        const auto& i = s->info();
        CHECK_FALSE(i.covers.isEmpty());
        CHECK_FALSE(i.access.isEmpty());
        CHECK(i.signup_url.startsWith("https://"));
        CHECK(i.docs_url.startsWith("https://"));
        CHECK(alt_source_name(i.index) == i.name);
        idx.insert(i.index);
        if (!i.fields.isEmpty()) CHECK_FALSE(i.steps.isEmpty());
    }
    CHECK(idx.size() == int(all.size()));
    CHECK(alt_source_index(alt_source_status(4) | kBarProvisional) == 4);
    CHECK(alt_source_index(kBarProvisional | kBarDelayed) == 0);
    CHECK_FALSE(sources::planned_sources().isEmpty());
}

TEST_CASE("free source answers are parsed to closed 1-minute bars", "[sources]") {
    const Millis t0 = 1795900000LL / 60 * 60 * 1000;  // a minute boundary
    const Millis now = t0 + 3 * 60000 + 5000;          // the third minute is still forming
    const qint64 s0 = t0 / 1000;
    // Kraken: [time, open, high, low, close, vwap, volume, count], strings; the last row is forming.
    const QByteArray kraken = QString(R"({"error":[],"result":{"XXBTZUSD":[[%1,"100.0","101.0","99.0","100.5","100.2","2.5",10],)"
                                      R"([%2,"100.5","102.0","100.0","101.5","101.0","1.5",8],[%3,"101.5","101.6","101.4","101.5","101.5","0.1",1]],"last":%3}})")
                                  .arg(s0)
                                  .arg(s0 + 60)
                                  .arg(s0 + 180)
                                  .toUtf8();
    auto k = sources::parse_kraken(kraken, 200, now);
    REQUIRE(k.error.isEmpty());
    REQUIRE(k.bars.size() == 2);
    CHECK(k.bars[0].t == t0);
    CHECK(k.bars[0].t_end == t0 + 60000);
    CHECK(k.bars[1].h == 102.0);
    CHECK(k.bars[0].v == 2.5);
    auto ku = sources::parse_kraken(R"({"error":["EQuery:Unknown asset pair"]})", 200, now);
    CHECK(ku.unknown_symbol);
    // Coinbase: newest first, strings.
    const QByteArray cb = QString(R"({"candles":[{"start":"%2","low":"99","high":"102","open":"100.5","close":"101.5","volume":"3"},)"
                                  R"({"start":"%1","low":"98","high":"101","open":"100","close":"100.5","volume":"4"}]})")
                              .arg(s0)
                              .arg(s0 + 60)
                              .toUtf8();
    auto c = sources::parse_coinbase(cb, 200, now);
    REQUIRE(c.bars.size() == 2);
    CHECK(c.bars[0].t == t0);
    CHECK(c.bars[0].l == 98);
    CHECK(sources::parse_coinbase("{}", 404, now).unknown_symbol);
    // Binance: [openTime ms, "o","h","l","c","v", closeTime, ...].
    const QByteArray bn = QString(R"([[%1,"100","101","99","100.5","7",%2,"0",1,"0","0","0"]])").arg(t0).arg(t0 + 59999).toUtf8();
    auto b = sources::parse_binance(bn, 200, now);
    REQUIRE(b.bars.size() == 1);
    CHECK(b.bars[0].v == 7);
    CHECK(sources::parse_binance(R"({"code":-1121,"msg":"Invalid symbol."})", 400, now).unknown_symbol);
    // Alpaca: bars per symbol with RFC 3339 times, and a page token.
    const QString iso = QDateTime::fromMSecsSinceEpoch(t0, QTimeZone::UTC).toString(Qt::ISODate);
    const QByteArray al = QString(R"({"bars":{"AAPL":[{"t":"%1","o":200,"h":201,"l":199,"c":200.5,"v":1200,"n":40,"vw":200.2}]},"next_page_token":"abc"})")
                              .arg(iso)
                              .toUtf8();
    auto a = sources::parse_alpaca(al, 200, now, "AAPL");
    REQUIRE(a.bars.size() == 1);
    CHECK(a.bars[0].t == t0);
    CHECK(a.bars[0].c == 200.5);
    CHECK(a.next_page == "abc");
    CHECK(sources::parse_alpaca(R"({"message":"forbidden."})", 401, now, "AAPL").rejected_key);
    auto recent = sources::parse_alpaca(R"({"message":"subscription does not permit querying recent SIP data"})", 403, now, "AAPL");
    CHECK_FALSE(recent.rejected_key);  // asked for the last 15 minutes: not a bad key
    CHECK_FALSE(recent.error.isEmpty());
    // OANDA: incomplete candles are dropped; inverted pairs swap high and low.
    const QString ns = iso.left(19) + ".000000000Z";
    const QByteArray oa = QString(R"({"instrument":"EUR_GBP","granularity":"M1","candles":[{"complete":true,"volume":12,"time":"%1","mid":{"o":"0.8000","h":"0.8100","l":"0.7900","c":"0.8050"}},)"
                                  R"({"complete":false,"volume":2,"time":"%1","mid":{"o":"0.8","h":"0.8","l":"0.8","c":"0.8"}}]})")
                              .arg(ns)
                              .toUtf8();
    auto o = sources::parse_oanda(oa, 200, now, false);
    REQUIRE(o.bars.size() == 1);
    CHECK(o.bars[0].t == t0);
    CHECK(std::isnan(o.bars[0].v));  // a tick count, not volume
    auto inv = sources::parse_oanda(oa, 200, now, true);
    REQUIRE(inv.bars.size() == 1);
    CHECK(inv.bars[0].h == Catch::Approx(1.0 / 0.79));
    CHECK(inv.bars[0].l == Catch::Approx(1.0 / 0.81));
    CHECK(inv.bars[0].o == Catch::Approx(1.25));
    CHECK(sources::parse_oanda("{}", 401, now, false).rejected_key);
}

TEST_CASE("a gap is filled from the first free source that carries the symbol; EODHD's bars replace it", "[sources]") {
    TempStores s;
    const Millis now = (QDateTime::currentMSecsSinceEpoch() / 60000) * 60000 + 10000;
    QStringList hosts;
    int kraken_calls = 0;
    auto fetch = [&](const sources::Request& r, std::function<void(int, QByteArray)> done) {
        hosts << r.url.host();
        const qint64 s0 = (now - 30 * 60000) / 60000 * 60;
        if (r.url.host() == "api.kraken.com") {
            ++kraken_calls;
            // Kraken does not carry this pair.
            return done(200, R"({"error":["EQuery:Unknown asset pair"]})");
        }
        if (r.url.host() == "api.coinbase.com") {
            QString rows;
            for (int i = 0; i < 20; ++i)
                rows += QString(R"(%1{"start":"%2","low":"9","high":"11","open":"10","close":"10.5","volume":"1"})").arg(i ? "," : "").arg(s0 + i * 60);
            return done(200, ("{\"candles\":[" + rows + "]}").toUtf8());
        }
        done(500, "{}");
    };
    sources::SourceManager m(*s.market, s.user.get(), nullptr, fetch);
    m.set_clock([now] { return now; });
    const Instrument in = crypto_instrument(7, "ABC-USD");
    // A live stream minute is already stored: a free source never replaces it.
    const Millis live_t = (now - 30 * 60000) / 60000 * 60000 + 5 * 60000;
    BarRec live = bar(live_t, 50, 50, 50, 50, 1);
    live.status = kBarProvisional;
    s.market->write_bars(in.id, SourceInterval::M1, {live});
    QVector<QString> filled;
    QObject::connect(&m, &sources::SourceManager::filled, [&](InstrumentId id, int n, const QString& name) {
        CHECK(id == in.id);
        filled << name + ":" + QString::number(n);
    });
    m.request_fill(in, now - 40 * 60000, now);
    for (int i = 0; i < 50 && filled.isEmpty(); ++i) spin(10);
    REQUIRE(filled.size() == 1);
    CHECK(filled[0] == "Coinbase:20");
    CHECK(hosts.first() == "api.kraken.com");  // tried first, then remembered as not carrying the pair
    auto bars = s.market->read_bars(in.id, SourceInterval::M1, 0, std::numeric_limits<Millis>::max());
    REQUIRE(bars.size() == 20);
    int alt = 0;
    for (const auto& b : bars) {
        if (b.t == live_t) {
            CHECK(b.c == 50);  // the live minute stayed
            CHECK(alt_source_index(b.status) == 0);
        } else if (alt_source_index(b.status) == 2) {
            ++alt;
            CHECK(is_provisional(b));
        }
    }
    CHECK(alt == 19);
    // EODHD's own bar for a filled minute replaces the free source's.
    BarRec eod = bar(bars[0].t, 20, 21, 19, 20.5, 5);
    s.market->write_bars(in.id, SourceInterval::M1, {eod});
    CHECK(s.market->read_bars(in.id, SourceInterval::M1, bars[0].t, bars[0].t + 1)[0].c == 20.5);
    // Within a minute the same instrument is not asked again.
    const int before = int(hosts.size());
    m.request_fill(in, now - 40 * 60000, now);
    spin(30);
    CHECK(hosts.size() == before);
    CHECK(kraken_calls == 1);
    CHECK(m.active_for(in) == m.find("coinbase"));  // Kraken is skipped for this pair from now on
}

TEST_CASE("sources that need a key are suggested, not used, until it is saved", "[sources]") {
    TempStores s;
    int calls = 0;
    sources::SourceManager m(*s.market, s.user.get(), nullptr, [&](const sources::Request&, std::function<void(int, QByteArray)> done) {
        ++calls;
        done(200, "{}");
    });
    Instrument aapl;
    aapl.id = 3;
    aapl.code = "AAPL";
    aapl.exchange = "US";
    const auto* alpaca = m.find("alpaca");
    REQUIRE(alpaca);
    if (!m.configured(*alpaca)) {  // (this machine has no Alpaca key saved)
        CHECK(m.state("alpaca") == sources::State::NeedsKey);
        CHECK(m.active_for(aapl) == nullptr);
        CHECK(m.suggestion(aapl) == alpaca);
        m.set_suggest("alpaca", false);
        CHECK(m.suggestion(aapl) == nullptr);
        m.request_fill(aapl, QDateTime::currentMSecsSinceEpoch() - 3600000, QDateTime::currentMSecsSinceEpoch());
        spin(30);
        CHECK(calls == 0);
    }
    // Keyless sources are ready; Binance (USDT for USD) is off until switched on.
    CHECK(m.state("kraken") == sources::State::Ready);
    CHECK(m.state("binance") == sources::State::Off);
    m.set_enabled("binance", true);
    CHECK(m.state("binance") == sources::State::Ready);
    CHECK(s.user->setting("source_enabled/binance").toBool());
    // A test with an empty key never reaches the network.
    bool ok = true;
    QString msg;
    m.test("alpaca", {}, [&](bool o, QString t) {
        ok = o;
        msg = t;
    });
    CHECK_FALSE(ok);
    CHECK(msg.contains("empty"));
    CHECK(calls == 0);
}

TEST_CASE("an intraday chart with a recent gap asks the free sources to fill it", "[sources][history]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in = crypto_instrument(0, "ABC-USD");
    in.id = master.ensure(in);
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    const Millis start = (now - 6 * 3600000LL) / 60000 * 60000;
    QVector<BarRec> bars;
    for (Millis t = start; t < start + 2 * 3600000LL; t += 60000) bars << bar(t, 10, 11, 9, 10.5);
    s.market->write_bars(in.id, SourceInterval::M1, bars);
    std::atomic<Millis> asked_from{0};
    std::atomic<bool> asked_well{true};
    history::HistoryService hist(*s.market, cal, master, hub);  // after what its hooks use: it waits for them first
    hist.set_gap_filler([&](const Instrument& i, Millis from, Millis to) {  // a worker thread: no CHECK here
        if (i.id != in.id || to < from) asked_well = false;
        asked_from = from;
    });
    const SeriesKey key{in.id, Interval::M5, SessionMode::Regular, AdjustMode::Raw, {}};
    hist.open(key);
    for (int i = 0; i < 200 && asked_from == 0; ++i) spin(10);
    // From the start of the last stored bar's 5-minute bucket (it may be only partly filled).
    CHECK(asked_from.load() <= start + 2 * 3600000LL - 60000);
    CHECK(asked_from.load() > start + 2 * 3600000LL - 6 * 60000);
    CHECK(asked_well.load());
    // The free source's bars arrive: the chart is rebuilt with them, marked by source.
    QVector<BarRec> alt;
    for (Millis t = start + 2 * 3600000LL; t < start + 3 * 3600000LL; t += 60000) {
        BarRec b = bar(t, 12, 13, 11, 12.5);
        b.status = quint16(kBarProvisional | alt_source_status(1));
        alt << b;
    }
    s.market->write_bars(in.id, SourceInterval::M1, alt);
    int updates = 0;
    QObject::connect(&hist, &history::HistoryService::series_updated, [&](SeriesKey, bool) { ++updates; });
    hist.rebuild_instrument(in.id);
    for (int i = 0; i < 200 && updates == 0; ++i) spin(10);
    auto snap = hist.snapshot(key);
    REQUIRE(snap);
    const BarRec* filled = nullptr;
    for (const auto& b : snap->bars)
        if (b.t >= start + 2 * 3600000LL + 10 * 60000 && !is_placeholder(b)) {
            filled = &b;
            break;
        }
    REQUIRE(filled);
    CHECK(alt_source_index(filled->status) == 1);
    CHECK(filled->c == 12.5);
    hist.close(key);
}

TEST_CASE("the Data sources dialog explains each source and how to get its key", "[sources][ui]") {
    TempStores s;
    sources::SourceManager m(*s.market, s.user.get(), nullptr, [](const sources::Request&, std::function<void(int, QByteArray)> done) {
        done(200, "{}");
    });
    ui::AppContext ctx;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.sources = &m;
    ui::DataSourcesDialog d(ctx, "alpaca");
    CHECK(d.selected() == "alpaca");
    const QString t = d.detail_text();
    CHECK(t.contains("Alpaca"));
    CHECK(t.contains("https://app.alpaca.markets/signup"));
    CHECK(t.contains("Generate New Keys"));
    CHECK(t.contains("API key ID"));
    auto* secret = d.findChild<QLineEdit*>("field_secret");
    REQUIRE(secret);
    CHECK(secret->echoMode() == QLineEdit::Password);
    d.select("kraken");
    CHECK(d.detail_text().contains("no account or key needed"));
    auto* left = d.findChild<QLineEdit*>("field_secret");
    CHECK((left == nullptr || !left->isVisible()));
    d.select("planned");
    CHECK(d.detail_text().contains("LSEG"));
    CHECK(d.detail_text().contains("https://dmd.lseg.com/"));
}

TEST_CASE("free sources reach back by source; what one cannot reach goes to the next, and failure hands over to EODHD", "[sources]") {
    TempStores s;
    const Millis now = (QDateTime::currentMSecsSinceEpoch() / 60000) * 60000 + 10000;
    QStringList asked;  // "host from-to" in minutes before now
    bool fail = false;
    auto fetch = [&](const sources::Request& r, std::function<void(int, QByteArray)> done) {
        const QUrlQuery q(r.url);
        if (fail) return done(503, R"({"message":"unavailable"})");
        if (r.url.host() == "api.kraken.com") {
            const qint64 since = q.queryItemValue("since").toLongLong();
            asked << QString("kraken %1").arg((now / 1000 - since) / 60);
            QString rows;
            for (qint64 t = (since / 60 + 1) * 60; t * 1000 + 60000 <= now; t += 60)
                rows += QString("%1[%2,\"10\",\"11\",\"9\",\"10.5\",\"10\",\"1\",1]").arg(rows.isEmpty() ? "" : ",").arg(t);
            return done(200, ("{\"error\":[],\"result\":{\"XXBTZUSD\":[" + rows + "]}}").toUtf8());
        }
        if (r.url.host() == "api.coinbase.com") {
            const qint64 a = q.queryItemValue("start").toLongLong(), b = q.queryItemValue("end").toLongLong();
            asked << QString("coinbase %1-%2").arg((now / 1000 - a) / 60).arg((now / 1000 - b) / 60);
            QString rows;
            for (qint64 t = a; t < b; t += 60)
                rows += QString(R"(%1{"start":"%2","low":"9","high":"11","open":"10","close":"10.5","volume":"1"})").arg(rows.isEmpty() ? "" : ",").arg(t);
            return done(200, ("{\"candles\":[" + rows + "]}").toUtf8());
        }
        done(500, "{}");
    };
    sources::SourceManager m(*s.market, s.user.get(), nullptr, fetch);
    m.set_clock([now] { return now; });
    const Instrument btc = crypto_instrument(11, "BTC-USD");
    // Kraken reaches 12 hours, Coinbase ten requests (50 hours): free sources serve the last 50 hours.
    CHECK(m.free_from(btc, now) == now - 3000 * 60000LL);
    Instrument aapl;
    aapl.id = 12;
    aapl.code = "AAPL";
    aapl.exchange = "US";
    if (!m.configured(*m.find("alpaca"))) CHECK(m.free_from(aapl, now) == 0);  // EODHD until a key is entered
    int filled_bars = 0;
    QStringList by;
    QObject::connect(&m, &sources::SourceManager::filled, [&](InstrumentId, int n, const QString& name) {
        filled_bars += n;
        by << name;
    });
    int failed = 0;
    QObject::connect(&m, &sources::SourceManager::fill_failed, [&](InstrumentId) { ++failed; });
    m.request_fill(btc, now - 20 * 3600000LL, now);
    for (int i = 0; i < 100 && by.size() < 2; ++i) spin(10);
    REQUIRE(by.size() == 2);
    CHECK(by[0] == "Kraken");    // the newest 12 hours
    CHECK(by[1] == "Coinbase");  // the 8 hours before them
    CHECK(asked.first().startsWith("kraken"));
    for (const auto& a : asked.mid(1)) CHECK(a.startsWith("coinbase"));
    const auto bars = s.market->read_bars(btc.id, SourceInterval::M1, 0, std::numeric_limits<Millis>::max());
    CHECK(bars.size() >= 20 * 60 - 2);
    CHECK(alt_source_index(bars.front().status) == 2);
    CHECK(alt_source_index(bars.back().status) == 1);
    CHECK(failed == 0);
    // Every free source failing hands the instrument to EODHD for a while.
    fail = true;
    const Instrument eth = crypto_instrument(13, "ETH-USD");
    m.request_fill(eth, now - 3600000LL, now);
    for (int i = 0; i < 100 && failed == 0; ++i) spin(10);
    CHECK(failed == 1);
    CHECK(m.free_from(eth, now) == 0);
    CHECK(m.free_from(btc, now) > 0);
    m.retry(eth);  // a manual retry forgets it
    CHECK(m.free_from(eth, now) > 0);
    // Keys are asked for once per source after start-up.
    CHECK_FALSE(m.prompted("alpaca"));
    m.set_prompted("alpaca");
    CHECK(m.prompted("alpaca"));
}

namespace {
struct RecordingHistory final : market::IHistoryProvider {
    std::mutex mu;
    QVector<QPair<Millis, Millis>> asked;
    QString id() const override { return "eodhd"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    void fetch(const Instrument&, SourceInterval, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        {
            std::lock_guard l(mu);
            asked << qMakePair(from, to);
        }
        market::FetchResult r;
        r.status = 200;
        r.bars.push_back(bar(from / 60000 * 60000 + 60000, 1, 2, 0.5, 1.5));  // EODHD has 1-minute data for it
        done(std::move(r));
    }
    void fetch_splits(const Instrument&, std::function<void(QVector<QPair<QString, double>>)> done) override { done({}); }
};
}  // namespace

TEST_CASE("an intraday chart asks the free sources, not EODHD, for the time they reach", "[sources][history]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in = crypto_instrument(0, "ABC-USD");
    in.id = master.ensure(in);
    RecordingHistory eod;
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    const Millis free_from = now - 6 * 3600000LL;
    std::atomic<Millis> filler_from{0};
    history::HistoryService hist(*s.market, cal, master, hub);  // after what its hooks use: it waits for them first
    hist.set_provider(&eod);
    hist.set_intraday_available(true);
    hist.set_gap_filler([&](const Instrument&, Millis from, Millis) {
        if (!filler_from) filler_from = from;
    });
    hist.set_free_window([&](const Instrument&, Millis) { return free_from; });
    const SeriesKey key{in.id, Interval::M5, SessionMode::Regular, AdjustMode::Raw, {}};
    hist.open(key);
    for (int i = 0; i < 300; ++i) {
        spin(10);
        std::lock_guard l(eod.mu);
        if (filler_from && !eod.asked.isEmpty()) break;
    }
    CHECK(filler_from.load() == free_from);
    std::lock_guard l(eod.mu);
    REQUIRE_FALSE(eod.asked.isEmpty());
    for (const auto& [f, t] : eod.asked) CHECK(t <= free_from);  // EODHD only for the older part
    hist.close(key);
}

TEST_CASE("right-clicking a no-data block finds that gap", "[chart][gaps][sources]") {
    auto series = std::make_shared<BarSeries>();
    series->interval = Interval::M1;
    const Millis t0 = utc_ms(2026, 11, 27, 22);
    for (int i = 0; i < 200; ++i) {
        BarRec b = bar(t0 + i * 60000LL, 100, 101, 99, 100.5);
        if (i >= 120 && i < 150) {
            b.o = b.h = b.l = b.c = kNaN;
            b.v = kNaN;
            b.status = kBarPending;
        }
        series->bars << b;
    }
    chart::ChartView v;
    v.resize(800, 500);
    v.set_header("BTC-USD.CC", "USD", Interval::M1, 2);
    v.set_series(series, false);
    int hits = 0, misses = 0;
    for (int x = 0; x < 800; x += 2) {
        if (const auto g = v.gap_at(QPoint(x, 250))) {
            ++hits;
            CHECK(g->first == 120);
            CHECK(g->last == 149);
            CHECK(g->pending);
            CHECK(g->from == t0 + 120 * 60000LL);
        } else {
            ++misses;
        }
    }
    CHECK(hits > 0);
    CHECK(misses > 0);
}

TEST_CASE("a gap EODHD did not fill asks for a free source's key once per start-up", "[sources][ui]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    fx::FxService fx(hub, hist, master, *s.market);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    sources::SourceManager m(*s.market, s.user.get(), nullptr, [](const sources::Request&, std::function<void(int, QByteArray)> done) {
        done(200, "{}");
    });
    if (m.configured(*m.find("oanda"))) {
        SUCCEED("this machine has an OANDA key saved: nothing to ask");
        return;
    }
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.fx = &fx;
    ctx.indicators = &host;
    ctx.sources = &m;
    Instrument fxi;
    fxi.code = "EURUSD";
    fxi.exchange = "FOREX";
    fxi.currency = "USD";
    fxi.id = master.ensure(fxi);
    // Two hours of 1-minute bars on a weekday, then nothing for an hour while the market was open.
    const Millis start = utc_ms(2026, 11, 25, 10);
    QVector<BarRec> bars;
    for (Millis t = start; t < start + 2 * 3600000LL; t += 60000) bars << bar(t, 1.05, 1.06, 1.04, 1.055);
    for (Millis t = start + 3 * 3600000LL; t < start + 4 * 3600000LL; t += 60000) bars << bar(t, 1.05, 1.06, 1.04, 1.055);
    s.market->write_bars(fxi.id, SourceInterval::M1, bars);
    s.market->add_coverage(fxi.id, SourceInterval::M1, start - 86400000LL, QDateTime::currentMSecsSinceEpoch(), 0);
    {
        ui::ChartWindow w(ctx, "chart-gap");
        w.set_interval(Interval::M5);
        w.set_instrument(fxi);
        ui::DataSourcesDialog* asked = nullptr;
        for (int i = 0; i < 300 && !asked; ++i) {
            spin(10);
            asked = w.findChild<ui::DataSourcesDialog*>();
        }
        REQUIRE(asked);
        CHECK(asked->selected() == "oanda");
        auto* why = asked->findChild<QLabel*>("context");
        REQUIRE(why);
        CHECK(why->text().contains("EURUSD.FOREX"));
        CHECK(why->text().contains("OANDA"));
        CHECK(m.prompted("oanda"));
        asked->close();
        spin(20);
        // Not asked again this session.
        w.set_interval(Interval::M15);
        spin(300);
        CHECK(w.findChild<ui::DataSourcesDialog*>() == nullptr);
    }
}

namespace {
// EODHD: 1-minute bars (close 20) for every minute asked, except a quiet 10-minute stretch.
struct PublishedHistory final : market::IHistoryProvider {
    std::mutex mu;
    QVector<QPair<Millis, Millis>> asked;
    Millis quiet_from{0};
    Millis only_from{0}, only_to{0};  // EODHD has data only here (0 = everywhere)
    QString id() const override { return "eodhd"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    void fetch(const Instrument&, SourceInterval iv, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        {
            std::lock_guard l(mu);
            asked << qMakePair(from, to);
        }
        market::FetchResult r;
        r.status = 200;
        if (iv == SourceInterval::M1)
            for (Millis t = std::max(from, only_from); t < (only_to ? std::min(to, only_to) : to); t += 60000) {
                if (t >= quiet_from && t < quiet_from + 10 * 60000) continue;
                r.bars.push_back(bar(t, 20, 21, 19, 20));
            }
        done(std::move(r));
    }
    void fetch_splits(const Instrument&, std::function<void(QVector<QPair<QString, double>>)> done) override { done({}); }
};
}  // namespace

TEST_CASE("once EODHD publishes a day, its bars replace the free sources' and that day is not filled again", "[sources][history]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in = crypto_instrument(0, "ABC-USD");
    in.id = master.ensure(in);
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    const Millis published = history::HistoryService::eodhd_published_until(now);
    CHECK(published % 86400000LL == 0);
    CHECK(published <= now - 2 * 3600000LL);
    CHECK(published > now - 26 * 3600000LL);
    // An hour of free-source bars (Kraken, close 10) on the published day, and some after it.
    const Millis a = published - 14 * 3600000LL;
    QVector<BarRec> alt;
    for (Millis t = a; t < a + 3600000LL; t += 60000) {
        BarRec b = bar(t, 10, 11, 9, 10);
        b.status = quint16(kBarProvisional | alt_source_status(1));
        alt << b;
    }
    for (Millis t = published + 60000; t < std::min(now - 120000, published + 3600000LL); t += 60000) {
        BarRec b = bar(t, 10, 11, 9, 10);
        b.status = quint16(kBarProvisional | alt_source_status(1));
        alt << b;
    }
    s.market->write_bars(in.id, SourceInterval::M1, alt);
    // Store helpers.
    const auto span = s.market->alt_bar_span(in.id, SourceInterval::M1, 0, published);
    REQUIRE(span);
    CHECK(span->first == a);
    CHECK(span->second == a + 59 * 60000LL);
    PublishedHistory eod;
    eod.quiet_from = a + 20 * 60000LL;
    eod.only_to = published;  // nothing after the published day yet
    std::mutex fm;
    QVector<Millis> filler_from;
    history::HistoryService hist(*s.market, cal, master, hub);  // after what its hooks use: it waits for them first
    hist.set_provider(&eod);
    hist.set_intraday_available(true);
    hist.set_gap_filler([&](const Instrument&, Millis from, Millis) {
        std::lock_guard l(fm);
        filler_from << from;
    });
    hist.set_free_window([&](const Instrument&, Millis n) { return n - 3 * 86400000LL; });
    const SeriesKey key{in.id, Interval::M5, SessionMode::Regular, AdjustMode::Raw, {}};
    hist.open(key);
    for (int i = 0; i < 300 && s.market->alt_bar_span(in.id, SourceInterval::M1, 0, published); ++i) spin(10);
    CHECK_FALSE(s.market->alt_bar_span(in.id, SourceInterval::M1, 0, published));  // the published day is EODHD's only
    const auto bars = s.market->read_bars(in.id, SourceInterval::M1, a, a + 3600000LL);
    CHECK(bars.size() == 50);  // 60 minutes less the 10 EODHD has no row for
    for (const auto& b : bars) {
        CHECK(b.c == 20);
        CHECK(alt_source_index(b.status) == 0);
    }
    // Bars after the published day stay until EODHD publishes them.
    CHECK(s.market->alt_bar_span(in.id, SourceInterval::M1, published, now));
    // The backfill asked EODHD for whole days up to the published time.
    {
        std::lock_guard l(eod.mu);
        bool asked = false;
        for (const auto& [f, t] : eod.asked)
            if (f == a / 86400000LL * 86400000LL && t == published) asked = true;
        CHECK(asked);
    }
    // Loads again: the replaced day is not filled from the free sources, and EODHD is not asked again within the hour.
    int before;
    {
        std::lock_guard l(eod.mu);
        before = int(eod.asked.size());
    }
    {
        std::lock_guard l(fm);
        filler_from.clear();
    }
    hist.reload(key);
    for (int i = 0; i < 300; ++i) {
        spin(10);
        std::lock_guard l(fm);
        if (!filler_from.isEmpty()) break;
    }
    {
        std::lock_guard l(fm);
        REQUIRE_FALSE(filler_from.isEmpty());
        CHECK(filler_from.first() >= published);
    }
    {
        std::lock_guard l(eod.mu);
        for (int i = before; i < eod.asked.size(); ++i) CHECK(eod.asked[i].second != published);
    }
    hist.close(key);
    CHECK(s.market->delete_alt_bars(in.id, SourceInterval::M1, published, now) > 0);
    CHECK_FALSE(s.market->alt_bar_span(in.id, SourceInterval::M1, 0, now));
}

TEST_CASE("panel columns can be dragged to a new place and keep it", "[ui][columns]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    history::QuoteService quotes(hub, hist, cal);
    fx::FxService fx(hub, hist, master, *s.market);
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.quotes = &quotes;
    ctx.fx = &fx;
    // Live symbols (a tree): "Feed" dragged to the front is remembered for the next panel.
    {
        ui::LiveSymbolsPanel p(ctx);
        auto* h = p.findChild<QTreeWidget*>()->header();
        CHECK(h->sectionsMovable());
        h->moveSection(h->visualIndex(2), 0);
        spin(600);  // saved once dragging settles
    }
    CHECK_FALSE(s.user->setting("live_symbols_columns").toString().isEmpty());
    {
        ui::LiveSymbolsPanel p(ctx);
        auto* h = p.findChild<QTreeWidget*>()->header();
        CHECK(h->logicalIndex(0) == 2);  // Feed first
        CHECK(h->logicalIndex(1) == 0);  // then Symbol
        CHECK(h->sectionsMovable());
    }
    // Trigger events without a store: movable, nothing saved.
    {
        ui::TriggerEventsPanel t;
        CHECK(t.findChild<QTreeWidget*>()->header()->sectionsMovable());
    }
    // Watchlist: dragging a column reorders the chosen columns (Settings shows the same order).
    {
        ui::WatchlistPanel w(ctx);
        auto* table = w.findChild<QTableWidget*>();
        REQUIRE(table);
        auto* h = table->horizontalHeader();
        CHECK(h->sectionsMovable());
        const QStringList before = s.user->setting("watchlist_columns", QStringList{"Symbol", "Last", "Chg", "Chg %", "Currency", "Status"}).toStringList();
        REQUIRE(before.size() >= 3);
        h->moveSection(0, 2);  // Symbol to third place
        spin(50);
        const QStringList after = s.user->setting("watchlist_columns").toStringList();
        REQUIRE(after.size() == before.size());
        CHECK(after[0] == before[1]);
        CHECK(after[1] == before[2]);
        CHECK(after[2] == before[0]);
        // The table is rebuilt in that order, with no section left out of place.
        for (int i = 0; i < table->columnCount(); ++i) {
            CHECK(h->visualIndex(i) == i);
            CHECK(table->horizontalHeaderItem(i)->text() == after[i]);
        }
    }
}

TEST_CASE("portfolio gains are green and losses red, in money and in percent", "[portfolio][ui]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    fx::FxService fx(hub, hist, master, *s.market);
    fx.set_base_currency("USD");
    history::QuoteService quotes(hub, hist, cal);
    portfolio::PortfolioService pf(*s.user, *s.market, master, fx, quotes, hub);
    pf.load();
    const Millis day = 86400000LL;
    const Millis bought = QDateTime::currentMSecsSinceEpoch() - 10 * day;
    auto position = [&](const QString& code, double close) {
        Instrument in;
        in.code = code;
        in.exchange = "US";
        in.currency = "USD";
        in.id = master.ensure(in);
        // Daily closes since the purchase: the last one prices the position.
        QVector<BarRec> bars;
        for (int i = 9; i >= 1; --i) bars << bar(cal.daily_bar_time("US", QDateTime::currentDateTimeUtc().date().addDays(-i)), close, close, close, close, 1000, day);
        s.market->write_bars(in.id, SourceInterval::D1, bars);
        store::TxnRow buy;
        buy.type = "buy";
        buy.symbol = in.symbol();
        buy.instrument = in.id;
        buy.currency = "USD";
        buy.txn_currency = "USD";
        buy.units = 10;
        buy.price = 100;
        buy.total = 1000;
        buy.date = bought;
        REQUIRE(pf.add(buy).isEmpty());
    };
    position("UPP", 110);
    position("DWN", 90);
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.quotes = &quotes;
    ctx.fx = &fx;
    ctx.portfolio = &pf;
    ui::PortfolioPanel panel(ctx);
    QTableWidget* positions = nullptr;
    for (auto* t : panel.findChildren<QTableWidget*>())
        if (t->columnCount() == 12) positions = t;
    REQUIRE(positions);
    for (int i = 0; i < 100 && positions->rowCount() < 2; ++i) spin(10);
    REQUIRE(positions->rowCount() == 2);
    int checked = 0;
    for (int r = 0; r < positions->rowCount(); ++r) {
        const bool up = positions->item(r, 0)->text().contains("UPP");
        const QColor want = up ? QColor("#26a69a") : QColor("#ef5350");
        for (int c : {7, 8}) {  // Unrealised and Unrealised %
            INFO(positions->horizontalHeaderItem(c)->text().toStdString() << " " << positions->item(r, c)->text().toStdString());
            CHECK(positions->item(r, c)->foreground().color() == want);
            ++checked;
        }
    }
    CHECK(checked == 4);
}

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    return Catch::Session().run(argc, argv);
}
