// SPDX-License-Identifier: Apache-2.0
// SWA tests: chart view, chart window and UI. Synthetic fixtures only (P21).
#include "test_support.hpp"
#include "ui/column_chooser.hpp"
#include <DockAreaTitleBar.h>
#include <DockAreaWidget.h>
#include <DockWidget.h>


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
    const int x = 600 - v.price_axis_width() - (5 + 10) * 8 - 4;  // bar 29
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
    const int x = 600 - v.price_axis_width() - 20;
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
    dlg.show();
    // Enter is OK's, never Delete's.
    auto* del = dlg.findChild<QPushButton*>("deleteDrawing");
    REQUIRE(del);
    CHECK_FALSE(del->isDefault());
    CHECK_FALSE(del->autoDefault());
    CHECK(dlg.findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->isDefault());
    // Every visible field sits inside a tab or the button row: nothing floats over the tabs.
    for (auto* w : dlg.findChildren<QWidget*>(Qt::FindDirectChildrenOnly))
        if (w->isVisible()) CHECK((qobject_cast<QTabWidget*>(w) || qobject_cast<QDialogButtonBox*>(w) || w == del));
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
    const int right = 600 - v.price_axis_width();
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
    market::InstrumentMaster master(*s.market);
    history::HistoryService hist(*s.market, cal, master, hub);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.indicators = &host;
    Instrument real;
    real.code = "ORY";
    real.id = master.ensure(real);
    // Demo mode with a real symbol: only the demo symbols have data.
    ctx.demo = true;
    {
        ui::ChartWindow w(ctx, "chart-demo");
        w.set_instrument(real);
        auto* v = w.findChild<chart::ChartView*>();
        REQUIRE(v);
        CHECK(v->empty_hint().startsWith("Demo mode"));
        CHECK_FALSE(v->empty_hint().contains("API key"));
    }
    // No data provider connected.
    ctx.demo = false;
    ui::ChartWindow w(ctx, "chart-noprovider");
    w.set_interval(Interval::D1);  // the failure below is for the daily series
    w.set_instrument(real);
    spin(200);  // reopening the cached series rebuilds it
    auto* v = w.findChild<chart::ChartView*>();
    CHECK(v->empty_hint().contains("No data provider"));
    // A refused request says what the refusal means.
    ScriptedHistory src;
    src.error = market::FetchError::Other;
    hist.set_provider(&src);
    Q_EMIT hist.fetch_failed(SeriesKey{real.id, Interval::D1, SessionMode::Regular}, market::fetch_error_text(market::FetchError::Auth));
    spin(20);
    CHECK(v->empty_hint().contains(market::fetch_error_text(market::FetchError::Auth)));
    hist.set_provider(nullptr);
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

TEST_CASE("the price axis is as wide as the prices need and never narrower than four integer digits", "[ui]") {
    chart::ChartView v;
    v.resize(600, 400);
    auto series = [](double price) {
        auto s = std::make_shared<BarSeries>();
        for (int k = 0; k < 20; ++k)
            s->bars.push_back(bar(utc(2026, 7, 1, 13, 30) + k * 60000LL, price, price * 1.01, price * 0.99, price));
        s->interval = Interval::M1;
        return s;
    };
    const QFontMetrics fm(v.font());
    const int four_digits = std::max(fm.horizontalAdvance("0000.00"), fm.horizontalAdvance("-000000")) + 14;
    const int empty = v.price_axis_width();
    CHECK(empty == four_digits);
    v.set_series(series(50), false);
    CHECK(v.price_axis_width() == four_digits);  // a $50 stock does not reserve room for $100,000
    v.set_series(series(9990), false);
    CHECK(v.price_axis_width() > four_digits);  // the axis margin above 9990 reaches 10000
    v.set_series(series(250000), false);
    const int six_digits = v.price_axis_width();
    CHECK(six_digits >= fm.horizontalAdvance("000000.00") + 14);
    // More decimals widen it too; back to a small price narrows it again.
    v.set_header("X", "USD", Interval::M1, 4);
    CHECK(v.price_axis_width() > six_digits);
    v.set_header("X", "USD", Interval::M1, 2);
    v.set_series(series(50), false);
    CHECK(v.price_axis_width() == four_digits);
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
    market::InstrumentMaster master(*s.market);
    history::HistoryService hist(*s.market, cal, master, hub);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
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
    REQUIRE(w.layers().size() == 4);  // chart, volume, drawings, trades (0016)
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

    // Double-clicking a drawing opens its settings: Delete removes that drawing only, as one undo step; Cancel and OK keep it.
    chart::Drawing other = d;
    other.uid = "d2";
    Q_EMIT w.view()->drawing_created(other);
    REQUIRE(w.drawings().size() == 2);
    auto edit = [&](const std::function<QPushButton*(ui::DrawingStyleDialog*)>& button) {
        bool seen = false;
        QTimer::singleShot(150, [&] {
            auto* dlg = qobject_cast<ui::DrawingStyleDialog*>(QApplication::activeModalWidget());
            CHECK(dlg);
            if (!dlg) return;
            seen = true;
            auto* b = button(dlg);
            CHECK(b);
            b ? b->click() : dlg->reject();
        });
        Q_EMIT w.view()->drawing_edit_requested("d1");
        CHECK(seen);
    };
    auto standard = [](QDialogButtonBox::StandardButton which) {
        return [which](ui::DrawingStyleDialog* dlg) -> QPushButton* { return dlg->findChild<QDialogButtonBox*>()->button(which); };
    };
    edit(standard(QDialogButtonBox::Cancel));
    CHECK(w.drawings().size() == 2);
    edit(standard(QDialogButtonBox::Ok));
    CHECK(w.drawings().size() == 2);
    edit([](ui::DrawingStyleDialog* dlg) { return dlg->findChild<QPushButton*>("deleteDrawing"); });
    REQUIRE(w.drawings().size() == 1);
    CHECK(w.drawings()[0].uid == "d2");
    w.undo();
    REQUIRE(w.drawings().size() == 2);
    CHECK(w.drawings()[0].uid == "d1");
    w.delete_drawing("d2");

    // Save: the setup for AAA, drawings included.
    w.save_symbol_setup();
    CHECK(!w.dirty());
    REQUIRE(s.user->layout_template("AAA"));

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
    QJsonObject legacy{{"symbol", "AAA"},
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


TEST_CASE("one built indicator module serves instances with different inputs, without rebuilding", "[ui][integration][indicators]") {
    // The MA module the build put in bin (built once through the indicator pipeline).
    const QString path = QCoreApplication::applicationDirPath() + "/share/swa/plugins/swa_ma.ntfplugin" SWA_TEST_MODULE_SUFFIX;
    if (!QFileInfo::exists(path)) SKIP("the bundled EMA module is built with the app (target swa_bundle)");
    auto mod = trading::plugin::PluginModule::load(path.toStdString(), trading::plugin::TrustDecision{true, "test"});
    REQUIRE(mod);
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    history::HistoryService hist(*s.market, cal, master, hub);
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
    s.market->write_bars(hist.series_id(in, SourceInterval::D1), bars);
    ui::ChartWindow w(ctx, "chart-ema");
    w.set_interval(Interval::D1);  // daily bars (new charts start on Settings -> Charts' default)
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


TEST_CASE("the chart draws a slot run without data as a band that keeps its width", "[chart][gaps]") {
    auto series = std::make_shared<BarSeries>();
    series->interval = Interval::M1;
    const Millis t0 = utc_ms(2026, 11, 27, 22);
    for (int i = 0; i < 200; ++i) {
        BarRec b = bar(t0 + i * 60000LL, 100, 101, 99, 100.5);
        if (i >= 120 && i < 150) {
            b.o = b.h = b.l = b.c = kNaN;
            b.v = kNaN;
            b.status = kBarMissing;
        }
        series->bars << b;
    }
    chart::ChartView v;
    v.resize(800, 500);
    v.set_header("SYNTH", "USD", Interval::M1, 2);
    v.set_series(series, false);
    CHECK(v.display_bars().size() == 200);  // the slots keep their places on the axis
    const auto gaps = v.data_gaps();
    REQUIRE(gaps.size() == 1);
    CHECK(gaps[0].first == 120);
    CHECK(gaps[0].last == 149);
    CHECK(gaps[0].trading == 30 * 60000LL);
    v.set_render_log(true);
    v.grab();
    CHECK(v.render_log().filter("gap 120..149 missing minutes=30").size() == 1);
}


TEST_CASE("live, snapshot and closed symbols get distinct icons", "[ui]") {
    const QIcon live = ui::symbol_state_icon(ui::SymbolState::Live);
    const QIcon delayed = ui::symbol_state_icon(ui::SymbolState::Snapshot);
    const QIcon closed = ui::symbol_state_icon(ui::SymbolState::Closed);
    CHECK_FALSE(live.isNull());
    CHECK_FALSE(delayed.isNull());
    CHECK_FALSE(closed.isNull());
    CHECK(ui::symbol_state_icon(ui::SymbolState::Unknown).isNull());
    const QImage a = live.pixmap(16, 16).toImage(), b = delayed.pixmap(16, 16).toImage(), c = closed.pixmap(16, 16).toImage();
    CHECK(a != b);
    CHECK(b != c);
    CHECK(a != c);
    CHECK(ui::symbol_state_tip(ui::SymbolState::Snapshot).startsWith("Snapshot"));
}


TEST_CASE("panel columns can be dragged to a new place and keep it", "[ui][columns]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    history::HistoryService hist(*s.market, cal, master, hub);
    history::QuoteService quotes(hub, cal);
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.quotes = &quotes;
    // Live symbols (a tree): "Feed" dragged to the front is remembered for the next panel.
    {
        ui::LiveSymbolsPanel p(ctx);
        auto* h = p.findChild<QTreeWidget*>()->header();
        CHECK(h->sectionsMovable());
        h->moveSection(h->visualIndex(2), 0);
        // saved once dragging settles (400 ms debounce); wait for it rather than a fixed time
        for (int i = 0; i < 150 && s.user->setting("live_symbols_layout").toString().isEmpty(); ++i) spin(20);
    }
    CHECK_FALSE(s.user->setting("live_symbols_layout").toString().isEmpty());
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
        auto* table = w.findChild<QTableView*>();
        REQUIRE(table);
        auto* h = table->horizontalHeader();
        CHECK(h->sectionsMovable());
        CHECK(w.columns()->shown() == QStringList{"Symbol", "Last", "Chg", "Chg %", "Currency", "Status"});
        const int chg = int(ui::WatchlistModel::all_columns().indexOf("Chg"));
        h->moveSection(0, h->visualIndex(chg));  // Symbol to third place
        CHECK(w.columns()->shown() == QStringList{"Last", "Chg", "Symbol", "Chg %", "Currency", "Status"});
        for (int i = 0; i < 150 && !s.user->has_setting("watchlist_layout"); ++i) spin(20);
    }
    {
        ui::WatchlistPanel w(ctx);
        CHECK(w.columns()->shown() == QStringList{"Last", "Chg", "Symbol", "Chg %", "Currency", "Status"});
    }
}

TEST_CASE("the watchlist keeps the column widths the user drags and widens the others for wider values", "[ui]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    history::HistoryService hist(*s.market, cal, master, hub);
    history::QuoteService quotes(hub, cal);
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.quotes = &quotes;
    ctx.demo = false;
    for (const char* code : {"AAPL", "MSFT", "SPY", "QQQ"}) master.ensure(stock(0, code));
    s.user->set_setting("watchlist_columns", QStringList{"Symbol", "Last", "Chg", "Currency"});
    auto saved_widths = [&s] {
        return QJsonDocument::fromJson(s.user->setting("watchlist_layout").toString().toUtf8()).object()["widths"].toObject();
    };
    const int symbol = int(ui::WatchlistModel::all_columns().indexOf("Symbol")), last = int(ui::WatchlistModel::all_columns().indexOf("Last"));
    {
        ui::WatchlistPanel w(ctx);
        auto* table = w.view();
        auto* h = table->horizontalHeader();
        w.resize(500, 300);
        w.show();
        spin(20);
        // Fitted before any price, Last is as wide as its header; a wider price widens it.
        const int last_before = h->sectionSize(last);
        hub::QuoteSnapshot snap;
        snap.instrument = w.model()->rows()[0]->in.id;
        snap.last = 123456.78;
        snap.previous_close = 120000.0;
        w.model()->apply_snapshot(snap.instrument, snap);
        for (int i = 0; i < 100 && h->sectionSize(last) <= last_before; ++i) spin(20);
        CHECK(h->sectionSize(last) > last_before);
        CHECK(h->sectionSize(last) >= static_cast<QAbstractItemView*>(table)->sizeHintForColumn(last));
        // Our own fitting is not a width the user chose: nothing is saved.
        CHECK(saved_widths().isEmpty());
        // The user widens Symbol: saved, and a later value leaves it alone.
        h->resizeSection(symbol, 260);
        for (int i = 0; i < 100 && saved_widths().isEmpty(); ++i) spin(20);
        CHECK(saved_widths().value("Symbol").toInt() == 260);
        snap.last = 9876543.21;
        w.model()->apply_snapshot(snap.instrument, snap);
        spin(700);
        CHECK(h->sectionSize(symbol) == 260);
        // The last column stretches to the panel's edge: never saved as the user's width.
        w.resize(900, 300);
        spin(600);
        CHECK_FALSE(saved_widths().contains("Currency"));
        // Moving a column keeps the widths.
        h->moveSection(h->visualIndex(symbol), h->visualIndex(last));
        spin(600);
        CHECK(w.columns()->shown() == QStringList{"Last", "Symbol", "Chg", "Currency"});
        CHECK(h->sectionSize(symbol) == 260);
        CHECK(saved_widths().keys() == QStringList{"Symbol"});
        // At the right edge it stretches, which isn't its width; moved back, it has its own again, and Currency its fit.
        const int currency = int(ui::WatchlistModel::all_columns().indexOf("Currency"));
        h->moveSection(h->visualIndex(symbol), h->visualIndex(currency));
        spin(600);
        CHECK(h->sectionSize(symbol) != 260);
        h->moveSection(h->visualIndex(currency), h->visualIndex(symbol));
        spin(600);
        CHECK(h->sectionSize(symbol) == 260);
        CHECK(saved_widths().keys() == QStringList{"Symbol"});
    }
    // The next start brings the width back; "Fit columns to contents" forgets it.
    {
        ui::WatchlistPanel w(ctx);
        auto* h = w.view()->horizontalHeader();
        CHECK(h->sectionSize(symbol) == 260);
        w.fit_columns_to_contents();
        CHECK(h->sectionSize(symbol) < 260);
        CHECK(saved_widths().isEmpty());
    }
}


TEST_CASE("visibility drives demand: a hidden watchlist and a hidden chart window release theirs", "[ui][live]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    history::HistoryService hist(*s.market, cal, master, hub);
    history::QuoteService quotes(hub, cal);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.quotes = &quotes;
    ctx.indicators = &host;
    ctx.demo = false;
    for (const char* code : {"AAPL", "MSFT", "SPY", "QQQ"}) master.ensure(stock(0, code));
    {
        ui::WatchlistPanel w(ctx);
        REQUIRE(w.model()->rows().size() == 4);  // the default seeds
        CHECK(w.demanded().isEmpty());           // not shown yet
        w.resize(400, 300);
        w.show();
        for (int i = 0; i < 50 && w.demanded().isEmpty(); ++i) spin(20);
        CHECK(w.demanded().size() == 4);
        CHECK(hub.demand_priority("trade", QString::number(w.model()->rows()[0]->in.id)) == hub::WatchlistDemand);
        w.hide();
        spin(20);
        CHECK(w.demanded().isEmpty());
        CHECK(hub.demand_priority("trade", QString::number(w.model()->rows()[0]->in.id)) == hub::NoDemand);
    }
    // A chart window demands live data only while shown; restored while hidden, it loads its
    // history only when first shown.
    const auto aapl = *master.resolve("AAPL");
    ui::ChartWindow w(ctx, "chart-vis");
    w.restore(QJsonObject{{"symbol", "AAPL"}, {"interval", "5m"}});
    CHECK(w.load_pending());
    CHECK(hub.demand_priority("trade", QString::number(aapl.id)) == hub::NoDemand);
    w.resize(600, 400);
    w.show();
    spin(20);
    CHECK_FALSE(w.load_pending());
    CHECK(hub.demand_priority("trade", QString::number(aapl.id)) == hub::ChartDemand);
    CHECK(hub.demand_channels("trade", QString::number(aapl.id)) & hub::FinalBarsChannel);
    w.hide();
    spin(20);
    CHECK(hub.demand_priority("trade", QString::number(aapl.id)) == hub::NoDemand);
}

TEST_CASE("changing a chart's symbol, interval or session scales the price axis to the new bars", "[ui][integration]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    history::HistoryService hist(*s.market, cal, master, hub);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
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
    const QJsonObject manual{{"panes", QJsonArray{QJsonObject{{"id", 0}, {"auto", false}, {"min", 400.0}, {"max", 420.0}}}}};
    ui::ChartWindow w(ctx, "chart-scale");
    // A chart restored with its saved view keeps its manual range.
    QJsonObject first = w.state();
    first["symbol"] = "AAA";
    first["view"] = manual;
    w.restore(first);
    REQUIRE(w.instrument().id == aaa.id);
    CHECK_FALSE(w.view()->y_auto(0));
    // Another symbol: the old symbol's range would hide the new one's bars.
    w.set_instrument(bbb);
    CHECK(w.view()->y_auto(0));
    // Choosing the same symbol again changes nothing.
    w.view()->restore_view_state(manual);
    w.set_instrument(bbb);
    CHECK_FALSE(w.view()->y_auto(0));

    // A restored window keeps its saved range for its own symbol only. One saved without a symbol (or whose
    // symbol no longer resolves) shows "M" while empty; a symbol sent from the watchlist rescales it.
    auto saved = [&](const QString& symbol) {
        QJsonObject o = w.state();
        o["symbol"] = symbol;
        o["view"] = manual;
        return o;
    };
    ui::ChartWindow restored(ctx, "chart-restored");
    restored.restore(saved("AAA"));
    CHECK(restored.instrument().id == aaa.id);
    CHECK_FALSE(restored.view()->y_auto(0));
    ui::ChartWindow empty(ctx, "chart-empty");
    empty.restore(saved(""));
    CHECK_FALSE(empty.instrument().valid());
    CHECK_FALSE(empty.view()->y_auto(0));
    empty.set_instrument(bbb);
    CHECK(empty.view()->y_auto(0));
    ui::ChartWindow unresolved(ctx, "chart-unresolved");
    unresolved.restore(saved("ZZZNOTHERE"));
    CHECK_FALSE(unresolved.instrument().valid());
    unresolved.set_instrument(aaa);
    CHECK(unresolved.view()->y_auto(0));

    // Another interval or session: a range set on the old bars would clip the new ones.
    w.view()->restore_view_state(manual);
    w.set_interval(Interval::D1 == w.interval() ? Interval::H1 : Interval::D1);
    CHECK(w.view()->y_auto(0));
    w.view()->restore_view_state(manual);
    w.set_interval(w.interval());  // the same interval changes nothing
    CHECK_FALSE(w.view()->y_auto(0));
    w.set_interval(Interval::M5);
    REQUIRE(w.toolbar_button("session")->isEnabled());
    w.view()->restore_view_state(manual);
    w.toolbar_button("session")->toggle();
    CHECK(w.view()->y_auto(0));
}

TEST_CASE("Settings -> Display sets the interface font and size, per machine", "[ui][settings]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    history::HistoryService hist(*s.market, cal, master, hub);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    QTemporaryDir tmp;
    scripting::BuildService builds(tmp.path() + "/sdk", tmp.path() + "/builds");
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.indicators = &host;
    ctx.builds = &builds;
    const QFont sys = ui::system_ui_font();
    struct Restore {
        ~Restore() { ui::apply_ui_font(ui::UiFont{}); }
    } restore;
    // Nothing stored: the system's font and size.
    CHECK(ui::load_ui_font(*s.user).family.isEmpty());
    CHECK(ui::load_ui_font(*s.user).size == 0);
    const QString other = [&] {
        for (const auto& f : QFontDatabase::families())
            if (f != sys.family() && !QFontDatabase::isPrivateFamily(f)) return f;
        return sys.family();
    }();
    {
        ui::SettingsDialog d(ctx);
        CHECK(d.system_font()->isChecked());
        CHECK_FALSE(d.font_family()->isEnabled());
        CHECK(d.font_size()->value() == Approx(sys.pointSizeF()));
        d.system_font()->setChecked(false);
        d.font_family()->setCurrentFont(QFont(other));
        d.font_size()->setValue(sys.pointSizeF() + 4);
        CHECK(d.font_preview()->font().pointSizeF() == Approx(sys.pointSizeF() + 4));
        d.save();
    }
    const ui::UiFont saved = ui::load_ui_font(*s.user);
    CHECK(saved.family == QFont(other).family());
    CHECK(saved.size == Approx(sys.pointSizeF() + 4));
    // Applied app-wide: the chart's axes grow with the text.
    chart::ChartView v;
    const int axis_before = v.price_axis_width(), time_before = v.time_axis_height();
    ui::apply_ui_font(ui::UiFont{QString(), 24});
    CHECK(QApplication::font().pointSizeF() == Approx(24));
    // Classes with a platform font of their own (menus, tables...) follow, in proportion.
    CHECK(QApplication::font("QMenuBar").pointSizeF() > sys.pointSizeF() * 1.5);
    CHECK(QApplication::font("QAbstractItemView").pointSizeF() > sys.pointSizeF() * 1.5);
    QApplication::processEvents();
    CHECK(v.price_axis_width() > axis_before);
    CHECK(v.time_axis_height() > time_before);
    // The dialog reopens with what is stored; "System default" goes back to the system's font.
    {
        ui::SettingsDialog d(ctx);
        CHECK_FALSE(d.system_font()->isChecked());
        CHECK(d.font_size()->value() == Approx(sys.pointSizeF() + 4));
        auto* reset = [&]() -> QPushButton* {
            for (auto* b : d.findChildren<QPushButton*>())
                if (b->text() == "System default") return b;
            return nullptr;
        }();
        REQUIRE(reset);
        reset->click();
        CHECK(d.system_font()->isChecked());
        CHECK(d.font_size()->value() == Approx(sys.pointSizeF()));
        d.save();
    }
    CHECK(ui::load_ui_font(*s.user).family.isEmpty());
    CHECK(ui::load_ui_font(*s.user).size == 0);
    // The hidden-bars note (Settings -> Charts): off unless asked for.
    {
        ui::SettingsDialog d(ctx);
        CHECK_FALSE(d.show_outside_hours()->isChecked());
        d.show_outside_hours()->setChecked(true);
        d.save();
    }
    CHECK(s.user->setting("show_outside_hours_notice", false).toBool());
}

TEST_CASE("the hidden-bars note shows only when Settings -> Charts asks for it", "[ui][settings]") {
    chart::ChartView v;
    auto s = std::make_shared<BarSeries>();
    s->bars.push_back(bar(utc(2026, 7, 1, 13, 30), 100, 101, 99, 100));
    s->interval = Interval::M5;
    s->source = "1m";
    s->outside_hours = 763;
    v.set_series(s, false);
    CHECK(v.notice_text().isEmpty());  // off by default
    v.set_show_outside_hours(true);
    CHECK(v.notice_text() == "763 1-minute source bars outside the chart's session hidden");
    // Other notices are always shown, with the note after them when it is on.
    s->notice = "showing 5-minute bars";
    CHECK(v.notice_text() == "showing 5-minute bars; 763 1-minute source bars outside the chart's session hidden");
    v.set_show_outside_hours(false);
    CHECK(v.notice_text() == "showing 5-minute bars");
}

TEST_CASE("panels send symbols to the charts in their link colour", "[ui][integration][link]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    history::HistoryService hist(*s.market, cal, master, hub);
    history::QuoteService quotes(hub, cal);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    QTemporaryDir tmp;
    scripting::BuildService builds(tmp.path() + "/sdk", tmp.path() + "/builds");
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.quotes = &quotes;
    ctx.indicators = &host;
    ctx.builds = &builds;
    struct Restore {
        ~Restore() { ui::apply_ui_font(ui::UiFont{}); }
    } restore;  // MainWindow applies the display settings
    auto make = [&](const QString& code) {
        Instrument in;
        in.code = code;
        in.exchange = "US";
        in.currency = "USD";
        in.synthetic = true;
        in.id = master.ensure(in);
        return in;
    };
    const Instrument aaa = make("AAA"), bbb = make("BBB"), ccc = make("CCC"), ddd = make("DDD");
    // Restoring a workspace closes chart windows with delete-on-close (a deferred delete): run those
    // while the services above still exist, not in a later test's event loop.
    struct FlushDeletes {
        ~FlushDeletes() { QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); }
    } flush_after;
    auto owner = std::make_unique<ui::MainWindow>(ctx);
    struct FlushFirst {
        std::unique_ptr<ui::MainWindow>& w;
        ~FlushFirst() {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            w.reset();
        }
    } flush_first{owner};
    ui::MainWindow& mw = *owner;
    mw.restore_workspace("no-such-workspace");  // a new workspace
    REQUIRE(mw.chart_windows().size() == 1);
    auto* red = mw.chart_windows()[0];
    // A new workspace links its chart, the watchlist and the portfolio in Red.
    CHECK(red->link_group() == 1);
    CHECK(mw.watchlist()->link_group() == 1);
    CHECK(mw.portfolio()->link_group() == 1);

    // Red watchlist: the Red chart gets the symbol.
    Q_EMIT mw.watchlist()->open_symbol(aaa, false);
    CHECK(red->instrument().id == aaa.id);
    CHECK(mw.chart_windows().size() == 1);

    // No Red chart left: a new chart opens, in Red; the other chart keeps its symbol.
    red->set_link_group(2);
    Q_EMIT mw.watchlist()->open_symbol(bbb, false);
    REQUIRE(mw.chart_windows().size() == 2);
    ui::ChartWindow* opened = nullptr;
    for (auto* w : mw.chart_windows())
        if (w != red) opened = w;
    REQUIRE(opened);
    CHECK(opened->link_group() == 1);
    CHECK(opened->instrument().id == bbb.id);
    CHECK(red->instrument().id == aaa.id);

    // No link: the chart that last had focus, as before.
    mw.watchlist()->set_link_group(0);
    Q_EMIT mw.watchlist()->open_symbol(ccc, false);
    CHECK(mw.active_window()->instrument().id == ccc.id);
    CHECK(mw.chart_windows().size() == 2);

    // "Open in new window" from a Green portfolio: the new chart joins Green, with the other Green chart.
    mw.portfolio()->set_link_group(2);
    Q_EMIT mw.portfolio()->open_symbol(ddd, true);
    REQUIRE(mw.chart_windows().size() == 3);
    int green = 0;
    for (auto* w : mw.chart_windows())
        if (w->link_group() == 2) {
            ++green;
            CHECK(w->instrument().id == ddd.id);
        }
    CHECK(green == 2);

    // The panels' colours are saved with the workspace; one saved before the buttons means No link.
    mw.watchlist()->set_link_group(3);
    mw.save_workspace("links");
    mw.watchlist()->set_link_group(0);
    mw.portfolio()->set_link_group(0);
    mw.restore_workspace("links");
    CHECK(mw.watchlist()->link_group() == 3);
    CHECK(mw.portfolio()->link_group() == 2);
    auto old = s.user->workspace("links").value();
    QJsonObject wl = old["watchlist"].toObject();
    wl.remove("link");
    old["watchlist"] = wl;
    old.remove("portfolio");
    s.user->save_workspace("old", old);
    mw.restore_workspace("old");
    CHECK(mw.watchlist()->link_group() == 0);
    CHECK(mw.portfolio()->link_group() == 0);
}

TEST_CASE("chart windows follow Settings -> Charts: timeframe, name and toolbar buttons", "[ui][integration][settings]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    history::HistoryService hist(*s.market, cal, master, hub);
    history::QuoteService quotes(hub, cal);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    QTemporaryDir tmp;
    scripting::BuildService builds(tmp.path() + "/sdk", tmp.path() + "/builds");
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.quotes = &quotes;
    ctx.indicators = &host;
    ctx.builds = &builds;
    struct Restore {
        ~Restore() { ui::apply_ui_font(ui::UiFont{}); }
    } restore;
    Instrument in;
    in.code = "AAA";
    in.name = "Aaa Holdings Inc";
    in.exchange = "US";
    in.currency = "USD";
    in.synthetic = true;
    in.id = master.ensure(in);

    // Defaults: 5-minute charts, no company name, every button, no hidden-bars note.
    const ui::ChartPrefs d0 = ui::load_chart_prefs(*s.user);
    CHECK(d0.default_interval == Interval::M5);
    CHECK_FALSE(d0.show_name);
    CHECK_FALSE(d0.show_outside_hours);
    CHECK(d0.hidden_buttons.isEmpty());

    struct FlushDeletes {
        ~FlushDeletes() { QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); }
    } flush_after;
    auto owner = std::make_unique<ui::MainWindow>(ctx);
    struct FlushFirst {
        std::unique_ptr<ui::MainWindow>& w;
        ~FlushFirst() {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            w.reset();
        }
    } flush_first{owner};
    ui::MainWindow& mw = *owner;
    mw.restore_workspace("no-such-workspace");
    REQUIRE(mw.chart_windows().size() == 1);
    auto* w = mw.chart_windows()[0];
    CHECK(w->interval() == Interval::M5);
    REQUIRE(w->set_instrument(in));
    spin(100);
    CHECK(w->view()->header_title() == "AAA");  // the symbol only
    for (const auto& b : ui::chart_toolbar_buttons())
        if (auto* tb = w->toolbar_button(b.key)) CHECK_FALSE(tb->isHidden());  // the + is the dock area's

    // Settings -> Charts: 15-minute default, the name on, the type / session / drawing buttons off.
    {
        ui::SettingsDialog d(ctx);
        CHECK(d.default_interval()->currentData().toInt() == int(Interval::M5));
        CHECK_FALSE(d.show_name()->isChecked());
        d.default_interval()->setCurrentIndex(d.default_interval()->findData(int(Interval::M15)));
        d.show_name()->setChecked(true);
        for (const char* k : {"type", "session", "drawing"}) d.toolbar_button(k)->setChecked(false);
        d.save();
    }
    mw.apply_display_settings();
    CHECK(w->interval() == Interval::M5);  // an open chart keeps its timeframe
    CHECK(w->view()->header_title() == "AAA  Aaa Holdings Inc");
    for (const char* k : {"type", "session", "drawing"}) CHECK(w->toolbar_button(k)->isHidden());
    for (const char* k : {"search", "live", "indicators", "layers"}) CHECK_FALSE(w->toolbar_button(k)->isHidden());
    auto* fresh = mw.new_chart_window();
    REQUIRE(fresh);
    CHECK(fresh->interval() == Interval::M15);
    CHECK(fresh->toolbar_button("type")->isHidden());

    // Extended hours with the session button hidden: an ETH badge says so.
    CHECK_FALSE(w->view()->badges().contains("ETH"));
    w->toolbar_button("session")->setChecked(true);  // still works when hidden (the chart settings set it)
    spin(50);
    w->apply_chart_prefs(ui::load_chart_prefs(*s.user));
    CHECK(w->view()->badges().contains("ETH"));

    // A saved workspace keeps its own timeframe whatever the default.
    mw.save_workspace("prefs");
    mw.restore_workspace("prefs");
    bool five = false;
    for (auto* c : mw.chart_windows()) five = five || c->interval() == Interval::M5;
    CHECK(five);
}

TEST_CASE("a chart's New chart opens its symbol in its link colour, as a tab or split beside it", "[ui][integration][link]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    history::HistoryService hist(*s.market, cal, master, hub);
    history::QuoteService quotes(hub, cal);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    QTemporaryDir tmp;
    scripting::BuildService builds(tmp.path() + "/sdk", tmp.path() + "/builds");
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.quotes = &quotes;
    ctx.indicators = &host;
    ctx.builds = &builds;
    struct Restore {
        ~Restore() { ui::apply_ui_font(ui::UiFont{}); }
    } restore;
    Instrument in;
    in.code = "AAA";
    in.exchange = "US";
    in.currency = "USD";
    in.synthetic = true;
    in.id = master.ensure(in);
    struct FlushDeletes {
        ~FlushDeletes() { QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); }
    } flush_after;
    auto owner = std::make_unique<ui::MainWindow>(ctx);
    struct FlushFirst {
        std::unique_ptr<ui::MainWindow>& w;
        ~FlushFirst() {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            w.reset();
        }
    } flush_first{owner};
    ui::MainWindow& mw = *owner;
    mw.restore_workspace("no-such-workspace");
    REQUIRE(mw.chart_windows().size() == 1);
    auto* first = mw.chart_windows()[0];
    first->set_interval(Interval::H1);
    REQUIRE(first->set_instrument(in));
    first->set_link_group(3);
    // A hidden tab leaves its area's widget tree: ask the dock window. Panels are found by parent.
    auto area_of = [&](QWidget* w) -> ads::CDockAreaWidget* {
        if (auto* c = qobject_cast<ui::ChartWindow*>(w)) return mw.chart_dock(c) ? mw.chart_dock(c)->dockAreaWidget() : nullptr;
        for (QObject* o = w; o; o = o->parent())
            if (auto* a = qobject_cast<ads::CDockAreaWidget*>(o)) return a;
        return nullptr;
    };
    auto plus_of = [](ads::CDockAreaWidget* a) { return a ? a->titleBar()->findChild<QToolButton*>("newChartButton") : nullptr; };

    // The + shows beside chart tabs only, not the panels'.
    auto* plus = plus_of(area_of(first));
    REQUIRE(plus);
    CHECK_FALSE(plus->isHidden());
    CHECK(plus_of(area_of(mw.watchlist()))->isHidden());

    // Default: a tab in the same area, same symbol and colour, the default timeframe.
    plus->click();
    REQUIRE(mw.chart_windows().size() == 2);
    ui::ChartWindow* tab = nullptr;
    for (auto* w : mw.chart_windows())
        if (w != first) tab = w;
    REQUIRE(tab);
    CHECK(tab->instrument().id == in.id);
    CHECK(tab->link_group() == 3);
    CHECK(tab->interval() == Interval::M5);
    CHECK(area_of(tab) == area_of(first));

    // Settings -> Charts "Split beside it": a new area; the right-click entry does the same.
    {
        ui::SettingsDialog d(ctx);
        CHECK(d.new_chart_split()->currentIndex() == 0);
        d.new_chart_split()->setCurrentIndex(1);
        d.toolbar_button("new_chart")->setChecked(false);
        d.save();
    }
    mw.apply_display_settings();
    CHECK(plus->isHidden());  // the + follows its toolbar checkbox
    Q_EMIT first->new_chart_requested(first);
    REQUIRE(mw.chart_windows().size() == 3);
    ui::ChartWindow* split = nullptr;
    for (auto* w : mw.chart_windows())
        if (w != first && w != tab) split = w;
    REQUIRE(split);
    CHECK(split->instrument().id == in.id);
    CHECK(split->link_group() == 3);
    CHECK(area_of(split) != area_of(first));

    // Ctrl+N with a chart focused: a chart in its colour, no symbol search.
    QAction* ctrl_n = nullptr;
    for (auto* a : mw.findChildren<QAction*>())
        if (a->shortcut() == QKeySequence(QKeySequence::New)) ctrl_n = a;
    REQUIRE(ctrl_n);
    mw.show();
    mw.chart_dock(first)->setAsCurrentTab();
    mw.activateWindow();
    auto* box = first->findChild<QLineEdit*>();
    REQUIRE(box);
    box->setFocus();
    spin(50);
    if (QApplication::focusWidget() == box) {
        ctrl_n->trigger();
        REQUIRE(mw.chart_windows().size() == 4);
        int linked = 0;
        for (auto* w : mw.chart_windows()) linked += w->link_group() == 3 && w->instrument().id == in.id;
        CHECK(linked == 4);
    } else {
        WARN("no keyboard focus on this platform: Ctrl+N from a chart not checked");
    }

    // At the window limit the action is refused, and nothing else opens.
    while (mw.chart_windows().size() < ui::MainWindow::kMaxWindows) REQUIRE(mw.new_chart_beside(first));
    CHECK_FALSE(mw.new_chart_beside(first));
    CHECK(mw.chart_windows().size() == ui::MainWindow::kMaxWindows);
    mw.hide();
}

TEST_CASE("every chart area of a layout preset shows its New chart +", "[ui][integration]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    history::HistoryService hist(*s.market, cal, master, hub);
    history::QuoteService quotes(hub, cal);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    QTemporaryDir tmp;
    scripting::BuildService builds(tmp.path() + "/sdk", tmp.path() + "/builds");
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.quotes = &quotes;
    ctx.indicators = &host;
    ctx.builds = &builds;
    struct FlushDeletes {
        ~FlushDeletes() { QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); }
    } flush_after;
    auto owner = std::make_unique<ui::MainWindow>(ctx);
    struct FlushFirst {
        std::unique_ptr<ui::MainWindow>& w;
        ~FlushFirst() {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            w.reset();
        }
    } flush_first{owner};
    ui::MainWindow& mw = *owner;
    mw.restore_workspace("no-such-workspace");
    mw.show();
    // Each preset builds new dock areas; the + of every one that holds a chart is shown, the
    // last area built included (its chart is current from the start, so ADS reports no change).
    for (const QString p : {"2 side by side", "2 stacked", "2x2", "1+2", "1+3", "2x3", "2x4", "1"}) {
        mw.apply_layout_preset(p);
        spin(50);
        for (auto* w : mw.chart_windows()) {
            auto* dock = mw.chart_dock(w);
            REQUIRE(dock);
            auto* area = dock->dockAreaWidget();
            REQUIRE(area);
            auto* plus = area->titleBar()->findChild<QToolButton*>("newChartButton");
            INFO("preset " << p.toStdString() << ", chart " << w->id().toStdString());
            REQUIRE(plus);
            CHECK_FALSE(plus->isHidden());
        }
    }
    mw.hide();
}

TEST_CASE("the main window opens up to 20 chart windows", "[ui][integration]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    history::HistoryService hist(*s.market, cal, master, hub);
    history::QuoteService quotes(hub, cal);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    QTemporaryDir tmp;
    scripting::BuildService builds(tmp.path() + "/sdk", tmp.path() + "/builds");
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.quotes = &quotes;
    ctx.indicators = &host;
    ctx.builds = &builds;
    struct Restore {
        ~Restore() { ui::apply_ui_font(ui::UiFont{}); }
    } restore;
    struct FlushDeletes {
        ~FlushDeletes() { QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); }
    } flush_after;
    auto owner = std::make_unique<ui::MainWindow>(ctx);
    struct FlushFirst {
        std::unique_ptr<ui::MainWindow>& w;
        ~FlushFirst() {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            w.reset();
        }
    } flush_first{owner};
    ui::MainWindow& mw = *owner;
    STATIC_REQUIRE(ui::MainWindow::kMaxWindows == 20);  // e.g. 4 link groups of 4 timeframes, with room to spare
    QAction* new_chart = nullptr;
    for (auto* a : mw.findChildren<QAction*>())
        if (a->shortcut() == QKeySequence(QKeySequence::New)) new_chart = a;
    REQUIRE(new_chart);
    while (mw.chart_windows().size() < ui::MainWindow::kMaxWindows) REQUIRE(mw.new_chart_window());
    CHECK_FALSE(new_chart->isEnabled());
    CHECK(new_chart->toolTip() == "At most 20 chart windows may be open");
    CHECK_FALSE(mw.new_chart_window());
    CHECK(mw.chart_windows().size() == 20);
    // Saved and restored, all 20 come back.
    mw.save_workspace("twenty");
    mw.restore_workspace("twenty");
    CHECK(mw.chart_windows().size() == 20);
}



namespace {
// Two sessions of 5-minute bars (1-2 July 2026, EDT): day 1 regular, then after hours; day 2 pre-market, an empty slot,
// then regular hours. Day 1's last regular close is 101.
std::shared_ptr<BarSeries> two_sessions() {
    auto s = std::make_shared<BarSeries>();
    s->interval = Interval::M5;
    s->session = SessionMode::Extended;
    auto add = [&](Millis t, double c, quint16 status = 0) {
        BarRec b = bar(t, c, c + 0.5, c - 0.5, c, 100, 300000);
        b.status = status;
        s->bars.push_back(b);
    };
    add(utc(2026, 7, 1, 13, 30), 100);
    add(utc(2026, 7, 1, 13, 35), 101);
    add(utc(2026, 7, 1, 20, 30), 105, kBarExtended);  // 16:30 New York: after hours still belong to 1 July
    add(utc(2026, 7, 2, 12, 0), 103, kBarExtended);   // 08:00 New York: pre-market of 2 July
    BarRec gap = bar(utc(2026, 7, 2, 13, 30), kNaN, kNaN, kNaN, kNaN, kNaN, 300000);
    gap.status = kBarMissing;
    s->bars.push_back(gap);
    add(utc(2026, 7, 2, 13, 35), 99.99);
    return s;
}
QDate new_york_date(Millis t) { return QDateTime::fromMSecsSinceEpoch(t - 4 * 3600000LL, QTimeZone::UTC).date(); }
}  // namespace

TEST_CASE("chart legend: the day's change runs from the previous session's regular close", "[ui][chart]") {
    chart::ChartView v;
    v.resize(800, 400);
    v.set_trading_date(new_york_date);
    v.set_series(two_sessions());
    // Day 1 has no session before it in the bars; after hours stay on day 1.
    CHECK(std::isnan(v.day_change(0)));
    CHECK(std::isnan(v.day_change(1)));
    CHECK(std::isnan(v.day_change(2)));
    // Day 2 runs from day 1's last regular close (101), not its after-hours close (105).
    CHECK(v.day_change(3) == Approx((103 - 101) / 101.0 * 100));
    CHECK(std::isnan(v.day_change(4)));  // an empty slot has no price
    CHECK(v.day_change(5) == Approx((99.99 - 101) / 101.0 * 100));
    CHECK(std::isnan(v.day_change(-1)));
    CHECK(std::isnan(v.day_change(6)));

    // The quote's previous close, for its session, replaces the bars' close there and nowhere else.
    v.set_previous_close(QDate(2026, 7, 2), 100.0);
    CHECK(v.day_change(5) == Approx(-0.01));
    CHECK(v.day_change(3) == Approx(3.0));
    CHECK(std::isnan(v.day_change(1)));
    v.set_previous_close(QDate(2026, 7, 2), kNaN);  // cleared
    CHECK(v.day_change(5) == Approx((99.99 - 101) / 101.0 * 100));

    // Heikin Ashi: the change is the real close's, not the averaged one's.
    auto cfg = v.config();
    cfg.type = chart::ChartType::HeikinAshi;
    v.set_config(cfg);
    CHECK(v.day_change(5) == Approx((99.99 - 101) / 101.0 * 100));
    // Renko bricks aren't bars of a day: no change.
    cfg.type = chart::ChartType::Renko;
    v.set_config(cfg);
    CHECK(std::isnan(v.day_change(int(v.display_bars().size()) - 1)));
    cfg.type = chart::ChartType::Candles;
    v.set_config(cfg);

    // Daily bars: the bar before. Weekly bars: a day's change isn't in them.
    auto d = std::make_shared<BarSeries>();
    d->interval = Interval::D1;
    d->bars = {bar(utc(2026, 7, 1, 13, 30), 50, 51, 49, 50, 100, 86400000), bar(utc(2026, 7, 2, 13, 30), 50, 56, 49, 55, 100, 86400000)};
    v.set_series(d);
    CHECK(v.day_change(1) == Approx(10.0));
    auto w = std::make_shared<BarSeries>(*d);
    w->interval = Interval::W1;
    v.set_series(w);
    CHECK(std::isnan(v.day_change(1)));
}

TEST_CASE("chart window: the legend's day's change takes the quote's previous close", "[ui][integration]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    history::HistoryService hist(*s.market, cal, master, hub);
    history::QuoteService quotes(hub, cal);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.indicators = &host;
    ctx.quotes = &quotes;
    Instrument in;
    in.code = "AAA";
    in.exchange = "US";
    in.currency = "USD";
    in.synthetic = true;
    in.id = master.ensure(in);
    ui::ChartWindow w(ctx, "chart-day-change");
    w.set_instrument(in);
    w.view()->set_series(two_sessions());
    CHECK(w.view()->day_change(5) == Approx((99.99 - 101) / 101.0 * 100));  // from the bars until a quote comes

    // The quote's latest price is on 2 July (New York): its previous close is the close before that session.
    hub::QuoteSnapshot q;
    q.instrument = in.id;
    q.last = 99.99;
    q.time = utc(2026, 7, 2, 14, 0);
    q.previous_close = 100.0;
    hub.publish(hub::SnapshotTopic{in.id}, q);
    spin(400);  // past the window's 250 ms throttle
    w.view()->set_series(two_sessions());  // the history service may have sent its own (empty) series meanwhile
    CHECK(w.view()->day_change(5) == Approx(-0.01));
    CHECK(std::isnan(w.view()->day_change(1)));  // 1 July keeps its own (none in the bars)

    // Another symbol drops the old one's previous close.
    Instrument other = in;
    other.code = "BBB";
    other.id = 0;
    other.id = master.ensure(other);
    w.set_instrument(other);
    w.view()->set_series(two_sessions());
    CHECK(w.view()->day_change(5) == Approx((99.99 - 101) / 101.0 * 100));
}

namespace {
// A chart view with only its chart layer, logging what it draws: five regular-hours 5-minute bars on 1 July 2026, the
// last one up from 100.50 to 101.
struct TagView {
    chart::ChartView v;
    TagView() {
        v.resize(800, 400);
        v.set_render_log(true);
        v.set_header("AAA", "", Interval::M5, 2);
        chart::LayerState c;
        c.id = "chart";
        c.kind = chart::LayerKind::Chart;
        v.layers() = {c};
        v.layers_changed();
        auto s = std::make_shared<BarSeries>();
        s->interval = Interval::M5;
        for (int i = 0; i < 5; ++i) {
            const double o = 100 + i * 0.125;
            s->bars.push_back(bar(utc(2026, 7, 1, 13, 30 + 5 * i), o, o + 0.5, o - 0.5, i == 4 ? 101.0 : o + 0.1, 100, 300000));
        }
        v.set_series(s);
    }
    QStringList paint(const QString& prefix) {
        (void)v.grab();
        QStringList out;
        for (const auto& l : v.render_log())
            if (l.startsWith(prefix)) out << l;
        return out;
    }
};
chart::ExtendedPrice extended(chart::ExtendedPhase phase, double price, bool on_chart = false) {
    chart::ExtendedPrice e;
    e.phase = phase;
    e.price = price;
    e.time = utc(2026, 7, 1, 21, 0);
    e.on_chart = on_chart;
    return e;
}
}  // namespace

TEST_CASE("chart: the Pre/Post tag sits on the price axis, beside the last-price tag or in its place", "[ui][chart]") {
    TagView t;
    CHECK(t.paint("last price tag") == QStringList{"last price tag 101.00"});
    CHECK(t.paint("extended").isEmpty());

    // A regular-hours chart after the close: the close keeps its tag, the after-hours price gets its own, with a line.
    // 102.50 is above every bar: the auto-scale takes it in, so the tag is on the axis.
    t.v.set_extended_price(extended(chart::ExtendedPhase::Post, 102.5));
    CHECK(t.paint("last price tag") == QStringList{"last price tag 101.00"});
    CHECK(t.paint("extended tag") == QStringList{"extended tag Post 102.50"});
    CHECK(t.paint("extended line") == QStringList{"extended line 102.50"});

    // An extended-hours chart: its newest bar is at that price, so the Pre tag takes the last-price tag's place.
    t.v.set_extended_price(extended(chart::ExtendedPhase::Pre, 101.0, true));
    CHECK(t.paint("last price tag").isEmpty());
    CHECK(t.paint("extended tag") == QStringList{"extended tag Pre 101.00 on chart"});

    // The line has its own setting; the tag stays.
    auto cfg = t.v.config();
    cfg.extended_price_line = false;
    t.v.set_config(cfg);
    CHECK(t.paint("extended line").isEmpty());
    CHECK(t.paint("extended tag") == QStringList{"extended tag Pre 101.00 on chart"});
    CHECK(chart::ChartConfig::from_json(cfg.to_json()).extended_price_line == false);
    CHECK(chart::ChartConfig::from_json(QJsonObject{}).extended_price_line == true);  // on unless switched off

    // A hidden chart layer hides its price tags; clearing the price brings the last-price tag back.
    t.v.layers()[0].visible = false;
    t.v.layers_changed();
    CHECK(t.paint("extended tag").isEmpty());
    t.v.layers()[0].visible = true;
    t.v.layers_changed();
    t.v.set_extended_price({});
    CHECK(t.paint("extended tag").isEmpty());
    CHECK(t.paint("last price tag") == QStringList{"last price tag 101.00"});

    // Its orange is never the open-trade amber.
    CHECK(t.v.extended_colour() != t.v.trade_colour(chart::TradeColourRole::Open));
    t.v.set_theme(chart::Theme::light_theme());
    CHECK(t.v.extended_colour() != t.v.trade_colour(chart::TradeColourRole::Open));
}

TEST_CASE("chart window: a pre-market or after-hours trade shows as a Pre or Post tag until a regular-hours one",
          "[ui][integration]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    history::HistoryService hist(*s.market, cal, master, hub);
    history::QuoteService quotes(hub, cal);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.indicators = &host;
    ctx.quotes = &quotes;
    Instrument in;
    in.code = "AAA";
    in.exchange = "US";
    in.currency = "USD";
    in.synthetic = true;
    in.id = master.ensure(in);
    ui::ChartWindow w(ctx, "chart-extended-price");
    w.set_instrument(in);
    w.set_interval(Interval::M5);
    auto trade = [&](double price, Millis t) {
        hub::TradeEvent e;
        e.instrument = in.id;
        e.price = price;
        e.size = 100;
        e.time = t;
        hub.publish(hub::TradeTopic{in.id}, e);
        spin(500);  // the quote service's 100 ms throttle, then the window's 250 ms
    };
    auto ext = [&]() -> const chart::ExtendedPrice& { return w.view()->extended_price(); };

    trade(101.0, utc(2026, 7, 1, 19, 59));  // 15:59 New York: regular hours, no tag
    CHECK(ext().phase == chart::ExtendedPhase::None);
    trade(102.5, utc(2026, 7, 1, 21, 0));  // 17:00: after-hours
    CHECK(ext().phase == chart::ExtendedPhase::Post);
    CHECK(ext().price == 102.5);
    CHECK_FALSE(ext().on_chart);  // a regular-hours chart doesn't have the after-hours bars
    trade(102.75, utc(2026, 7, 2, 12, 0));  // 08:00 the next day: pre-market
    CHECK(ext().phase == chart::ExtendedPhase::Pre);
    CHECK(ext().price == 102.75);

    // Extended hours on the chart: the tag takes the last-price tag's place. The quote the window already held shows at
    // once, with no new trade.
    QToolButton* session = nullptr;
    for (auto* b : w.findChildren<QToolButton*>())
        if (b->toolTip().startsWith("Session:")) session = b;
    REQUIRE(session);
    session->setChecked(true);
    CHECK(ext().phase == chart::ExtendedPhase::Pre);
    CHECK(ext().price == 102.75);
    CHECK(ext().on_chart);
    // Daily bars never hold the extended hours.
    w.set_interval(Interval::D1);
    CHECK(ext().phase == chart::ExtendedPhase::Pre);
    CHECK_FALSE(ext().on_chart);

    trade(103.0, utc(2026, 7, 2, 13, 31));  // 09:31: regular hours again, the tag goes
    CHECK(ext().phase == chart::ExtendedPhase::None);
    trade(103.5, utc(2026, 7, 3, 1, 0));  // 21:00: after every session, so no trade there counts as Pre or Post
    CHECK(ext().phase == chart::ExtendedPhase::None);
}
