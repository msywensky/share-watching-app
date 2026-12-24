// SPDX-License-Identifier: Apache-2.0
// Trades on the charts, C3 (docs/chart-trade-overlays-plan.md, decision 0016): the Trades layer, the view's marks, lines,
// badges, hit tests and card, the overlay builder, the Trades menu, the shared account and the window's lease. Offscreen;
// synthetic fills only. The view's cases build an overlay by hand or through the builder and read the render log, the hit
// geometry and the card; the window's cases run a main window over a trade history service.
#include "trades_rig.hpp"

#include <DockAreaWidget.h>
#include <DockManager.h>
#include <DockWidget.h>
#include <QActionGroup>
#include <QApplication>
#include <QLabel>
#include <QMenu>

#include <cmath>

#include "options/options.hpp"
#include "portfolio/portfolio.hpp"
#include "trades/chart_trades.hpp"
#include "trades/trade_history.hpp"
#include "ui/chart_trades.hpp"
#include "ui/chart_window.hpp"
#include "ui/main_window.hpp"
#include "ui/pnl_style.hpp"

using namespace swa_test;
using chart::LayerKind;
using chart::TradeColourRole;
using chart::TradesConfig;
using View = ui::MainWindow::View;

namespace {

// ---------------------------------------------------------------- the view, with an overlay
// 5-minute regular-session bars, 09:30 to 15:55 New York (78 a day). Each bar's high and low are 1 above and below its
// open, so a fill price inside a bar is easy to pick.
QVector<BarRec> rth_bars(const TradesRig& r, const QVector<QDate>& days, double base = 100) {
    QVector<BarRec> out;
    for (const auto& d : days)
        for (int k = 0; k < 78; ++k) {
            const double o = base + (k % 7) * 0.1;
            out.push_back(bar(r.ny_time(d, 9 * 60 + 30 + 5 * k), o, o + 1, o - 1, o + 0.5, 1000, 5 * 60000LL));
        }
    return out;
}

// Daily bars as the app builds them: from 09:30 New York to the next day's 09:30.
QVector<BarRec> daily_bars(const TradesRig& r, const QVector<QDate>& days) {
    QVector<BarRec> out;
    for (const auto& d : days) out.push_back(bar(r.ny_time(d, 9 * 60 + 30), 100, 101, 99, 100.5, 1000, 24 * 3600000LL));
    return out;
}

// The display bar of a New York time on the k-th day of rth_bars.
int bar_index(int day, int h, int mi) { return day * 78 + (h * 60 + mi - 570) / 5; }

struct ViewRig {
    TradesRig r;
    chart::ChartView v;
    QVector<BarRec> bars;
    QStringList last;

    explicit ViewRig(Interval iv = Interval::M5, double spacing = 4, int width = 1300) {
        r.now = r.ny(2026, 12, 15, 12, 0);
        v.resize(width, 520);
        v.set_render_log(true);
        v.set_header("SPY", "", iv, 2);
        chart::LayerState c;
        c.id = "chart";
        c.kind = LayerKind::Chart;
        chart::LayerState t;
        t.id = "trades";
        t.kind = LayerKind::Trades;
        t.z = 110 * 64;
        t.config = TradesConfig{}.to_json();
        v.layers() = {c, t};
        v.layers_changed();
        v.restore_view_state(QJsonObject{{"spacing", spacing}});
    }
    void set_bars(QVector<BarRec> b, Interval iv = Interval::M5) {
        bars = std::move(b);
        auto s = std::make_shared<BarSeries>();
        s->bars = bars;
        s->interval = iv;
        v.set_series(s, false);
    }
    chart::LayerState& layer() {
        for (auto& l : v.layers())
            if (l.kind == LayerKind::Trades) return l;
        FAIL("no Trades layer");
        return v.layers()[0];
    }
    void config(const TradesConfig& c) {
        layer().config = c.to_json();
        v.layers_changed();
    }
    // Paints, and returns the render log's lines that start with `prefix` (all of them when empty).
    QStringList paint(const QString& prefix = {}) {
        (void)v.grab();
        last = v.render_log();
        QStringList out;
        for (const auto& l : last)
            if (l.startsWith(prefix)) out << l;
        return out;
    }
    QString summary() {
        const auto s = paint("trades marks");
        return s.isEmpty() ? QString() : s.front();
    }
    // Geometry: a display bar's x, and a price's y in the main pane (the only pane: from the top to the time axis).
    double x_of(int i) const {
        const double right = v.width() - v.price_axis_width();
        return right - (5 + (bars.size() - 1 - i)) * v.bar_spacing() - v.bar_spacing() / 2.0;
    }
    double y_of(double price) const {
        const auto p = v.view_state()["panes"].toArray()[0].toObject();
        const double lo = p["min"].toDouble(), hi = p["max"].toDouble();
        const int height = v.height() - v.time_axis_height();
        return (height - 1) - (price - lo) / (hi - lo) * height;
    }
    double half() const { return std::clamp(v.bar_spacing() * 0.5, 4.0, 8.0); }
    // A mark's centre: below the bar's low or above its high, `off` px from the wick (CV2).
    QPointF centre(int bar, bool above, double off = 8) const {
        const auto& b = bars[bar];
        return above ? QPointF(x_of(bar), y_of(b.h) - off - half()) : QPointF(x_of(bar), y_of(b.l) + off + half());
    }
    void move(QPointF pos) {
        QMouseEvent e(QEvent::MouseMove, pos, v.mapToGlobal(pos), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&v, &e);
        (void)v.grab();
    }
    ui::ChartTradesEnv env(bool intraday = true) const {
        ui::ChartTradesEnv e;
        e.to_ny = [this](Millis t) -> qint64 { return r.cal.zone("America/New_York")->utc_to_local(t); };
        e.ny_time = [this](const QDate& d, int minute) { return r.ny_time(d, minute); };
        e.intraday = intraday;
        return e;
    }
    // The builder over the rig's fills: one account's trades on one symbol.
    chart::TradeOverlay build(const QString& symbol = "SPY", bool intraday = true, const TradesConfig& cfg = {},
                              const QString& account = "ib/DU1", std::optional<ui::ChartTradesEnv> with = std::nullopt) const {
        const auto n = r.normalised();
        const auto t = trades::build_trades(n.fills, r.env());
        const auto sel = trades::for_underlying(t, n.fills, symbol, account, trades::ChartMode::All, {}, {});
        return ui::chart_trades(sel, cfg, with ? *with : env(intraday));
    }
};

chart::OverlayTrade overlay_trade(const QString& id, TradeColourRole result = TradeColourRole::Scratch, bool option = false,
                                  bool open = false) {
    chart::OverlayTrade t;
    t.id = id;
    t.result = result;
    t.option = option;
    t.open = open;
    t.card.title = id;
    t.card.account = "PAPER · DU•••123 · IB";
    return t;
}

chart::TradeMark mark(int trade, int leg, Millis t, bool buy, bool opening, bool above, bool option, double price = kNaN) {
    chart::TradeMark m;
    m.trade = trade;
    m.leg = leg;
    m.time = t;
    m.buy = buy;
    m.opening = opening;
    m.above = above;
    m.option = option;
    m.price = price;
    m.label = option ? "100C ×1 @ 1.00" : "10";
    return m;
}

// ---------------------------------------------------------------- the window, over a trade history service
Instrument add_stock(market::InstrumentMaster& m, const QString& code) {
    Instrument in;
    in.code = code;
    in.name = code + " Synthetic Inc";
    in.synthetic = true;
    in.id = m.ensure(in);
    return in;
}

const QString kCall = "SPY261218C00100000";

struct WindowRig : TradesRig {
    hub::DataHub hub;
    market::InstrumentMaster im{*stores.market};
    history::HistoryService hist{*stores.market, cal, im, hub};
    history::QuoteService quotes{hub, cal};
    indicators::IndicatorHost host{hist, im, cal, SWA_TEST_TZDATA};
    QTemporaryDir tmp;
    scripting::BuildService builds{tmp.path() + "/sdk", tmp.path() + "/builds"};
    options::OptionChainService chain{hub, im, cal, nullptr, [] { return now_ms(); }};
    std::unique_ptr<trades::TradeHistoryService> svc;
    ui::AppContext ctx;
    std::unique_ptr<ui::MainWindow> win;
    Instrument spy, cha;

    // Monday 14 Dec 2026, 15:00 New York. On IB paper DU1: a SPY round trip on Friday, a SPY call bought and sold today, and
    // 50 SPY bought today and still open. On IB live U2: a TSLA round trip. The charts start on DU1 (the saved account).
    explicit WindowRig(bool saved_account = true) {
        now = ny(2026, 12, 14, 15, 0);
        fill("SPY", market::Side::Buy, 100, 100.00, ny(2026, 12, 11, 10, 0));
        fill("SPY", market::Side::Sell, 100, 101.00, ny(2026, 12, 11, 11, 0));
        fill(kCall, market::Side::Buy, 2, 3.10, ny(2026, 12, 14, 10, 0));
        fill(kCall, market::Side::Sell, 2, 3.50, ny(2026, 12, 14, 10, 30));
        fill("SPY", market::Side::Buy, 50, 100.50, ny(2026, 12, 14, 11, 0));
        exec("ib", "U2", "TSLA", market::Side::Buy, 10, 250, ny(2026, 12, 1, 10), 1.0, market::PaperFlag::Live);
        exec("ib", "U2", "TSLA", market::Side::Sell, 10, 255, ny(2026, 12, 1, 11), 1.0, market::PaperFlag::Live);
        ctx.hub = &hub;
        ctx.market = stores.market.get();
        ctx.user = stores.user.get();
        ctx.calendar = &cal;
        ctx.master = &im;
        ctx.history = &hist;
        ctx.quotes = &quotes;
        ctx.indicators = &host;
        ctx.builds = &builds;
        ctx.chain = &chain;
        ctx.option_capacity = [] { return 12; };
        spy = add_stock(im, "SPY");
        cha = add_stock(im, "CHA");
        if (saved_account) ctx.user->set_setting("chart_trades_account", "ib/DU1");
        svc = std::make_unique<trades::TradeHistoryService>(std::make_unique<RowsSource>(&rows), env(), &hub);
        ctx.trade_history = svc.get();
        win = std::make_unique<ui::MainWindow>(ctx);
    }
    ~WindowRig() {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        win.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    FillRow& fill(const QString& sym, market::Side side, double qty, double price, Millis t) {
        return exec("ib", "DU1", sym, side, qty, price, t, 1.0, market::PaperFlag::Paper);
    }
    // A shown main window with one chart of `in` in front, its trades read.
    ui::ChartWindow* start(const Instrument& in) {
        win->resize(1400, 900);
        win->restore_workspace("none");
        REQUIRE(win->chart_windows().size() == 1);
        auto* w = win->chart_windows()[0];
        w->set_instrument(in);
        win->show();
        REQUIRE(wait_until([&] { return svc->loaded() && w->trades_on_symbol() >= 0; }, 3000));
        return w;
    }
    // The window's series has no provider here: show bars in its view directly (the window never replaces them, as no
    // data arrives).
    void show_bars(ui::ChartWindow* w, const QVector<QDate>& days) {
        spin(50);
        auto s = std::make_shared<BarSeries>();
        s->bars = rth_bars(*this, days);
        s->interval = Interval::M5;
        w->view()->set_series(s, false);
        w->view()->set_render_log(true);
    }
    static chart::LayerState trades_layer(const ui::ChartWindow* w) {
        const auto* l = w->trades_layer();
        REQUIRE(l);
        return *l;
    }
    static TradesConfig config(const ui::ChartWindow* w) { return TradesConfig::from_json(trades_layer(w).config); }
    static int count_trades_layers(const QVector<chart::LayerState>& ls) {
        return int(std::count_if(ls.cbegin(), ls.cend(), [](const chart::LayerState& l) { return l.kind == LayerKind::Trades; }));
    }
};

QAction* action(const QMenu& m, const QString& text) {
    for (auto* a : m.actions())
        if (!a->isSeparator() && a->text().startsWith(text)) return a;
    return nullptr;
}

QStringList action_texts(const QMenu& m) {
    QStringList out;
    for (auto* a : m.actions()) out << a->text();
    return out;
}

QJsonArray without_trades(const QJsonArray& layers) {
    QJsonArray out;
    for (const auto& v : layers)
        if (v.toObject()["kind"].toString() != "trades") out.append(v);
    return out;
}

QJsonObject trades_json(const QJsonArray& layers) {
    for (const auto& v : layers)
        if (v.toObject()["kind"].toString() == "trades") return v.toObject();
    return {};
}

}  // namespace

// ================================================================ the layer
TEST_CASE("a new window has a Trades layer, shown, showing All with every switch on and text always", "[chart][trades]") {
    WindowRig r;
    auto* w = r.start(r.spy);
    REQUIRE(WindowRig::count_trades_layers(w->layers()) == 1);
    const auto l = WindowRig::trades_layer(w);
    CHECK(l.id == "trades");
    CHECK(l.name == "Trades");
    CHECK(l.visible);
    CHECK(l.z == 110);  // above the Drawings layer's 100
    CHECK(l.opacity == 1.0);
    CHECK(l.config == QJsonObject{{"mode", "all"}, {"stocks", true}, {"options", true}, {"lines", true}, {"text", "always"}});
    // The toolbar has its button, after the drawing tools, and Settings -> Charts can hide it.
    REQUIRE(w->toolbar_button("trades"));
    CHECK(w->toolbar_button("trades")->text() == QString::fromUtf8("⇅ Trades · All"));
    QStringList keys;
    for (const auto& b : ui::chart_toolbar_buttons()) keys << b.key;
    CHECK(keys.indexOf("trades") == keys.indexOf("drawing") + 1);
    // Shown in the workspace: the window holds a lease, and the service has read.
    CHECK(w->holds_trades_lease());
    CHECK(r.svc->leases() >= 1);
    CHECK(w->trades_on_symbol() == 3);
    CHECK(w->view()->trade_overlay().trades.size() == 3);
}

TEST_CASE("a workspace or setup saved without a Trades layer gets one on load, shown", "[chart][trades]") {
    WindowRig r;
    auto* w = r.start(r.spy);
    // A setup saved before C3 (no Trades layer) for CHA: switching to CHA loads it, and the layer is added.
    QJsonObject setup = w->setup(false);
    setup["layers"] = without_trades(setup["layers"].toArray());
    r.ctx.user->save_layout_template("CHA", setup);
    REQUIRE(w->set_instrument(r.cha));
    REQUIRE(WindowRig::count_trades_layers(w->layers()) == 1);
    CHECK(WindowRig::trades_layer(w).visible);
    CHECK(WindowRig::config(w) == TradesConfig{});
    // A workspace saved before C3: the restored window gets it too.
    QJsonObject state = w->state();
    state["layers"] = without_trades(state["layers"].toArray());
    auto* w2 = r.win->new_chart_window();
    REQUIRE(w2);
    w2->restore(state);
    REQUIRE(WindowRig::count_trades_layers(w2->layers()) == 1);
    CHECK(WindowRig::trades_layer(w2).visible);
    // Two in the saved data (edited by hand): the first is kept, with its settings.
    QJsonArray two = state["layers"].toArray();
    chart::LayerState t1;
    t1.id = "t1";
    t1.kind = LayerKind::Trades;
    t1.config = QJsonObject{{"mode", "today"}};
    chart::LayerState t2 = t1;
    t2.id = "t2";
    t2.config = QJsonObject{{"mode", "all"}};
    two.append(t1.to_json());
    two.append(t2.to_json());
    state["layers"] = two;
    w2->restore(state);
    REQUIRE(WindowRig::count_trades_layers(w2->layers()) == 1);
    CHECK(WindowRig::trades_layer(w2).id == "t1");
    CHECK(WindowRig::config(w2).today);
}

TEST_CASE("the Trades layer can be hidden, renamed, moved and faded, but not duplicated or deleted", "[chart][trades]") {
    WindowRig r;
    auto* w = r.start(r.spy);
    const QString id = WindowRig::trades_layer(w).id;
    w->remove_layer(id);
    CHECK(WindowRig::count_trades_layers(w->layers()) == 1);
    w->duplicate_layer(id);
    CHECK(WindowRig::count_trades_layers(w->layers()) == 1);
    // Hidden: drawn nowhere, and the lease is released.
    w->change([&] { w->layer(id)->visible = false; });
    CHECK_FALSE(WindowRig::trades_layer(w).visible);
    CHECK_FALSE(w->holds_trades_lease());
    w->change([&] { w->layer(id)->visible = true; });
    CHECK(w->holds_trades_lease());
    w->change([&] { w->layer(id)->name = "My trades"; });
    CHECK(WindowRig::trades_layer(w).name == "My trades");
    const int z = WindowRig::trades_layer(w).z;
    w->move_layer(id, -1);
    CHECK(WindowRig::trades_layer(w).z < z);
    // Faded: the opacity alone doesn't rebuild the overlay.
    const int builds = w->trades_builds();
    w->change_live([&] { w->layer(id)->opacity = 0.5; });
    CHECK(WindowRig::trades_layer(w).opacity == 0.5);
    CHECK(w->trades_builds() == builds);
    // The layer manager's row: Settings…, Rename…, Move up and down; no Duplicate or Delete.
    w->toolbar_button("layers")->setChecked(true);
    auto* tree = w->findChild<QTreeWidget*>();
    REQUIRE(tree);
    QMenu* more = nullptr;
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        auto* row = tree->itemWidget(tree->topLevelItem(i), 0);
        bool is_trades = false;
        for (auto* lbl : row->findChildren<QLabel*>()) is_trades |= lbl->text().contains("My trades");
        if (!is_trades) continue;
        for (auto* b : row->findChildren<QToolButton*>())
            if (b->text() == QString::fromUtf8("⋮")) more = b->menu();
    }
    REQUIRE(more);
    const QStringList texts = action_texts(*more);
    CHECK(texts.contains(QString::fromUtf8("Settings…")));
    CHECK(texts.contains(QString::fromUtf8("Rename…")));
    CHECK(texts.contains("Move up"));
    CHECK(texts.contains("Move down"));
    CHECK_FALSE(texts.contains("Duplicate"));
    CHECK_FALSE(texts.contains("Delete"));
}

TEST_CASE("the Trades layer's settings are saved with the workspace, the symbol's setup and the default setup, and undo "
          "restores them",
          "[chart][trades]") {
    WindowRig r;
    auto* w = r.start(r.spy);
    QMenu m;
    w->fill_trades_menu(&m);
    REQUIRE(action(m, "Today"));
    action(m, "Today")->trigger();
    CHECK(WindowRig::config(w).today);
    CHECK(w->dirty());  // an undo point, and the setup has changed
    QMenu m2;
    w->fill_trades_menu(&m2);
    REQUIRE(action(m2, "Lines"));
    action(m2, "Lines")->trigger();
    REQUIRE(action(m2, "Only on mouseover"));
    action(m2, "Only on mouseover")->trigger();
    const TradesConfig want{true, true, true, false, true};
    CHECK(WindowRig::config(w) == want);
    // The workspace, the symbol's setup and the default setup.
    CHECK(TradesConfig::from_json(trades_json(w->state()["layers"].toArray())["config"].toObject()) == want);
    w->save_symbol_setup();
    w->save_default_setup();
    const auto symbol_setup = r.ctx.user->layout_template("SPY");
    const auto default_setup = r.ctx.user->layout_template(QString());
    REQUIRE(symbol_setup);
    REQUIRE(default_setup);
    CHECK(TradesConfig::from_json(trades_json((*symbol_setup)["layers"].toArray())["config"].toObject()) == want);
    CHECK(TradesConfig::from_json(trades_json((*default_setup)["layers"].toArray())["config"].toObject()) == want);
    // Undo, one choice at a time.
    w->undo();
    CHECK_FALSE(WindowRig::config(w).text_hover);
    w->undo();
    CHECK(WindowRig::config(w).lines);
    w->undo();
    CHECK(WindowRig::config(w) == TradesConfig{});
    // Off hides the layer and keeps the switches; undo shows it again.
    QMenu m3;
    w->fill_trades_menu(&m3);
    action(m3, "Off")->trigger();
    CHECK_FALSE(WindowRig::trades_layer(w).visible);
    w->undo();
    CHECK(WindowRig::trades_layer(w).visible);
}

TEST_CASE("a config missing a key takes its default", "[chart][trades]") {
    CHECK(TradesConfig::from_json({}) == TradesConfig{});
    const auto c = TradesConfig::from_json(QJsonObject{{"mode", "today"}, {"lines", false}});
    CHECK(c.today);
    CHECK(c.stocks);
    CHECK(c.options);
    CHECK_FALSE(c.lines);
    CHECK_FALSE(c.text_hover);
    // A value it doesn't know takes its default too.
    const auto odd = TradesConfig::from_json(QJsonObject{{"mode", "week"}, {"text", "sometimes"}, {"stocks", "yes"}});
    CHECK(odd == TradesConfig{});
    // A Trades layer always writes its whole config, and reads back what it wrote.
    chart::LayerState l;
    l.id = "trades";
    l.kind = LayerKind::Trades;
    l.config = QJsonObject{{"mode", "today"}};
    const QJsonObject o = l.to_json();
    CHECK(o["kind"].toString() == "trades");
    CHECK(o["config"].toObject() ==
          QJsonObject{{"mode", "today"}, {"stocks", true}, {"options", true}, {"lines", true}, {"text", "always"}});
    const auto back = chart::LayerState::from_json(o);
    CHECK(back.kind == LayerKind::Trades);
    CHECK(TradesConfig::from_json(back.config).today);
    CHECK(chart::layer_kind_from("trades") == LayerKind::Trades);
    CHECK(chart::layer_kind_name(LayerKind::Trades) == "trades");
}

// ================================================================ the view
TEST_CASE("the Trades layer draws at its place in z-order and at its opacity", "[chart][trades]") {
    ViewRig v;
    v.set_bars(rth_bars(v.r, {QDate(2026, 12, 14)}));
    chart::TradeOverlay o;
    o.trades = {overlay_trade("a")};
    o.marks = {mark(0, 0, v.r.ny(2026, 12, 14, 10, 1), true, true, false, false, 100.2)};
    v.v.set_trade_overlay(o);
    chart::LayerState d;
    d.id = "drawings";
    d.kind = LayerKind::Drawings;
    d.z = 100 * 64;
    v.v.layers().push_back(d);
    v.layer().opacity = 0.4;
    v.v.layers_changed();
    auto index_of = [&](const QString& prefix) {
        for (int i = 0; i < v.last.size(); ++i)
            if (v.last[i].startsWith(prefix)) return i;
        return -1;
    };
    v.paint();
    CHECK(v.last.contains(QString("trades layer z %1 opacity 0.4").arg(110 * 64)));
    REQUIRE(index_of("pane 0 drawings") >= 0);
    CHECK(index_of("pane 0 drawings") < index_of("trades layer"));  // above the drawings
    v.layer().z = 50 * 64;
    v.v.layers_changed();
    v.paint();
    CHECK(index_of("trades layer") < index_of("pane 0 drawings"));  // moved under them
}

TEST_CASE("a fill goes on the bar whose span holds its time, on 5-minute and daily charts", "[chart][trades]") {
    // CV1, 5-minute RTH bars on Friday 11 and Monday 14 Dec. SPY bought at 08:10 (before the session) and sold at 10:02:30;
    // bought again at 10:05:00 and sold at 17:42 (after it).
    ViewRig v;
    v.set_bars(rth_bars(v.r, {QDate(2026, 12, 11), QDate(2026, 12, 14)}));
    v.r.buy("SPY", 10, 100.0, v.r.ny(2026, 12, 14, 8, 10));
    v.r.sell("SPY", 10, 100.4, v.r.ny(2026, 12, 14, 10, 2) + 30000);
    v.r.buy("SPY", 10, 100.5, v.r.ny(2026, 12, 14, 10, 5));
    v.r.sell("SPY", 10, 100.9, v.r.ny(2026, 12, 14, 17, 42));
    v.v.set_trade_overlay(v.build());
    const QStringList marks = v.paint("trade mark");
    REQUIRE(marks.size() == 4);
    // Trade 0: the 08:10 buy on the 09:30 bar (the nearer), the 10:02:30 sell on the 10:00 bar.
    CHECK(marks[0].startsWith(QString("trade mark 0 leg 0 bar %1 triangle filled buy below").arg(bar_index(1, 9, 30))));
    CHECK(marks[0].endsWith(" outside"));
    CHECK(marks[1].startsWith(QString("trade mark 0 leg 1 bar %1 triangle hollow sell above").arg(bar_index(1, 10, 0))));
    CHECK_FALSE(marks[1].endsWith(" outside"));
    // Trade 1: 10:05:00 exactly is the 10:05 bar (t <= time < t_end); 17:42 the 15:55 bar, the nearest.
    CHECK(marks[2].startsWith(QString("trade mark 1 leg 0 bar %1 ").arg(bar_index(1, 10, 5))));
    CHECK_FALSE(marks[2].endsWith(" outside"));
    CHECK(marks[3].startsWith(QString("trade mark 1 leg 1 bar %1 ").arg(bar_index(1, 15, 55))));
    CHECK(marks[3].endsWith(" outside"));

    // CV1 on a chart of Monday alone: the 08:10 buy goes on the 09:30 bar, marked; a fill on Friday (not loaded) isn't
    // drawn, and no older trade piles up on the first bar.
    ViewRig one;
    one.set_bars(rth_bars(one.r, {QDate(2026, 12, 14)}));
    one.r.buy("SPY", 10, 100.0, one.r.ny(2026, 12, 11, 15, 0));
    one.r.sell("SPY", 10, 100.4, one.r.ny(2026, 12, 11, 15, 30));
    one.r.buy("SPY", 10, 100.0, one.r.ny(2026, 12, 14, 8, 10));
    one.r.sell("SPY", 10, 100.4, one.r.ny(2026, 12, 14, 10, 2) + 30000);
    one.v.set_trade_overlay(one.build());
    const QStringList first = one.paint("trade mark");
    REQUIRE(first.size() == 2);
    CHECK(first[0].startsWith("trade mark 1 leg 0 bar 0 triangle filled buy below"));
    CHECK(first[0].endsWith(" outside"));
    CHECK(first[1].startsWith(QString("trade mark 1 leg 1 bar %1 ").arg(bar_index(0, 10, 0))));

    // Daily: the 10:02:30 and 17:42 fills of one day both go on that day's bar (the builder places them at noon, D16).
    ViewRig d(Interval::D1, 12);
    d.set_bars(daily_bars(d.r, {QDate(2026, 12, 10), QDate(2026, 12, 11), QDate(2026, 12, 14), QDate(2026, 12, 15)}), Interval::D1);
    d.r.buy("SPY", 10, 100.0, d.r.ny(2026, 12, 14, 10, 2) + 30000);
    d.r.sell("SPY", 10, 100.4, d.r.ny(2026, 12, 14, 17, 42));
    d.v.set_trade_overlay(d.build("SPY", false));
    const QStringList daily = d.paint("trade mark");
    REQUIRE(daily.size() == 2);
    CHECK(daily[0].startsWith("trade mark 0 leg 0 bar 2 "));
    CHECK(daily[1].startsWith("trade mark 0 leg 1 bar 2 "));
    CHECK_FALSE(daily[0].endsWith(" outside"));
    CHECK_FALSE(daily[1].endsWith(" outside"));
}

TEST_CASE("a fill outside the chart's session goes on the nearest bar and the card says so", "[chart][trades]") {
    ViewRig v;
    v.set_bars(rth_bars(v.r, {QDate(2026, 12, 11), QDate(2026, 12, 14)}));
    v.r.buy("SPY", 10, 100.5, v.r.ny(2026, 12, 14, 10, 5));
    v.r.sell("SPY", 10, 100.9, v.r.ny(2026, 12, 14, 17, 42));
    v.v.set_trade_overlay(v.build());
    v.paint();
    const QStringList card = v.v.trade_card_text(0);
    CHECK(card.contains("Filled 17:42 ET, outside this chart's session"));
    CHECK_FALSE(card.join('\n').contains("Filled 10:05"));
    // Hovering the 15:55 bar's mark opens the card with the note.
    v.move(v.centre(bar_index(1, 15, 55), true).toPoint());
    CHECK(v.v.hovered_trade() == 0);
    // At 4 px spacing the chart draws no labels; the hovered trade's are drawn all the same, with its badge.
    CHECK(v.last.contains("trades labels 0"));
    CHECK(v.v.overlay_log().value(0) == QString("hover trade 0 labels 2 badge 1"));
    CHECK(v.v.trade_card_rect().isValid());
}

TEST_CASE("marks on the same side of a bar stack 4 px apart in time order, with +N past three", "[chart][trades]") {
    // CV2: three buys in the 14:00 bar (stock, stock, an option on the same underlying), half-size 6 px.
    ViewRig v(Interval::M5, 12);
    v.set_bars(rth_bars(v.r, {QDate(2026, 12, 11), QDate(2026, 12, 14)}));
    REQUIRE(v.half() == 6);
    const int bar = bar_index(1, 14, 0);
    chart::TradeOverlay o;
    o.trades = {overlay_trade("a"), overlay_trade("b"), overlay_trade("c", TradeColourRole::Scratch, true)};
    o.marks = {mark(0, 0, v.r.ny(2026, 12, 14, 14, 1), true, true, false, false, 100.2),
               mark(1, 0, v.r.ny(2026, 12, 14, 14, 2), true, true, false, false, 100.3),
               mark(2, 0, v.r.ny(2026, 12, 14, 14, 3), true, true, false, true)};
    v.v.set_trade_overlay(o);
    QStringList marks = v.paint("trade mark");
    REQUIRE(marks.size() == 3);
    CHECK(marks[0].startsWith(QString("trade mark 0 leg 0 bar %1 triangle filled buy below off 8 ").arg(bar)));
    CHECK(marks[1].startsWith(QString("trade mark 1 leg 0 bar %1 triangle filled buy below off 24 ").arg(bar)));
    CHECK(marks[2].startsWith(QString("trade mark 2 leg 0 bar %1 diamond filled buy below off 40 ").arg(bar)));
    CHECK(v.paint("trade more").isEmpty());
    // A fourth: "+1", and no mark drawn for it. Its trade is found from its tick (a stock), not from the chip.
    o.trades << overlay_trade("d");
    o.marks << mark(3, 0, v.r.ny(2026, 12, 14, 14, 4), true, true, false, false, 100.4);
    v.v.set_trade_overlay(o);
    marks = v.paint("trade mark");
    CHECK(marks.size() == 3);
    CHECK(v.paint("trade more") == QStringList{QString("trade more bar %1 below +1").arg(bar)});
    CHECK(v.summary() == "trades marks 3 links 0 badges 0 open 0");
    // In time order whatever order the overlay lists them in.
    std::swap(o.marks[0], o.marks[1]);
    v.v.set_trade_overlay(o);
    marks = v.paint("trade mark");
    CHECK(marks[0].startsWith("trade mark 0 leg 0 bar"));
    CHECK(marks[0].contains(" off 8 "));
}

TEST_CASE("a label goes left of its mark at the plot's right edge or beside another mark, and is left out with no room",
          "[chart][trades]") {
    ViewRig v(Interval::M5, 12);
    QVector<BarRec> flat;  // equal bars: marks on neighbouring bars are level with one another
    for (int k = 0; k < 78; ++k) flat.push_back(bar(v.r.ny_time(QDate(2026, 12, 14), 570 + 5 * k), 100, 101, 99, 100.5, 1000, 5 * 60000LL));
    v.set_bars(flat);
    auto at = [&](int h, int mi) { return v.r.ny(2026, 12, 14, h, mi); };
    chart::TradeOverlay o;
    for (int k = 0; k < 4; ++k) o.trades << overlay_trade(QString("t%1").arg(k), TradeColourRole::Scratch, true);
    // Three option buys on the 11:55, 12:00 and 12:05 bars, and one on the last bar.
    o.marks = {mark(0, 0, at(11, 56), true, true, false, true), mark(1, 0, at(12, 1), true, true, false, true),
               mark(2, 0, at(12, 6), true, true, false, true), mark(3, 0, at(15, 57), true, true, false, true)};
    v.v.set_trade_overlay(o);
    // 11:55: its right side would cover the 12:00 mark, so left. 12:00: marks on both sides, so none. 12:05: right. The last
    // bar's: past the plot's right edge, so left.
    CHECK(v.paint("trade label") ==
          QStringList{"trade label 0 leg 0 left", "trade label 2 leg 0 right", "trade label 3 leg 0 left"});
    CHECK(v.last.contains("trades labels 3"));
    // Hovered, the 12:00 trade's label is drawn all the same.
    v.move(v.centre(bar_index(0, 12, 0), false).toPoint());
    CHECK(v.v.overlay_log().value(0) == QString("hover trade 1 labels 1 badge 0"));
}

TEST_CASE("a stock fill's tick is at its price and its triangle is outside the wick", "[chart][trades]") {
    ViewRig v(Interval::M5, 12);
    v.set_bars(rth_bars(v.r, {QDate(2026, 12, 14)}));
    const int i = bar_index(0, 10, 0);
    const double low = v.bars[i].l, high = v.bars[i].h;
    v.r.buy("SPY", 100, low + 0.5, v.r.ny(2026, 12, 14, 10, 2));
    v.r.sell("SPY", 100, high - 0.25, v.r.ny(2026, 12, 14, 10, 3));
    v.v.set_trade_overlay(v.build());
    const QStringList marks = v.paint("trade mark");
    REQUIRE(marks.size() == 2);
    CHECK(marks[0].contains("triangle filled buy below off 8"));
    CHECK(marks[0].endsWith(" tick " + fmt::plain(low + 0.5, 2)));
    CHECK(marks[1].contains("triangle hollow sell above off 8"));
    CHECK(marks[1].endsWith(" tick " + fmt::plain(high - 0.25, 2)));
    const QImage img = v.v.grab().toImage();
    const QColor buy = v.v.trade_colour(TradeColourRole::Buy);
    // The buy's triangle: below the low, 8 px clear of the wick (its apex), filled with the buy colour.
    const QPointF c = v.centre(i, false);
    CHECK(img.pixelColor(QPoint(int(c.x()), int(std::lround(c.y())))) == buy);
    CHECK(img.pixelColor(QPoint(int(c.x()), int(std::lround(v.y_of(low) + 4)))) != buy);
    CHECK(c.y() - v.half() > v.y_of(low));
    // The tick: across the bar at the fill price; the pointer on it finds the trade.
    CHECK(v.v.trade_at(QPoint(int(v.x_of(i) + v.half() - 1), int(std::lround(v.y_of(low + 0.5))))) == 0);
    CHECK(v.v.trade_at(c.toPoint()) == 0);
}

TEST_CASE("a bullish option trade's marks are below the bars and a bearish one's above", "[chart][trades]") {
    ViewRig v(Interval::M5, 4);
    v.set_bars(rth_bars(v.r, {QDate(2026, 12, 11), QDate(2026, 12, 14)}));
    const QString call = "SPY261218C00600000", put = "SPY261218P00600000";
    auto at = [&](int h, int mi) { return v.r.ny(2026, 12, 14, h, mi); };
    v.r.buy(call, 1, 2.0, at(10, 0));    // long call: bullish
    v.r.sell(call, 1, 2.5, at(10, 30));
    v.r.sell(put, 1, 3.0, at(11, 0));    // short put: bullish
    v.r.buy(put, 1, 2.0, at(11, 30));
    v.r.buy(put, 1, 2.0, at(12, 0));     // long put: bearish
    v.r.sell(put, 1, 2.2, at(12, 30));
    v.r.sell(call, 1, 2.5, at(13, 0));   // short call: bearish
    v.r.buy(call, 1, 2.4, at(13, 30));
    // A long put on Friday's expiry, left to expire: its close is estimated at Friday's regular close.
    const QString expired = "SPY261211P00600000";
    v.r.closes["SPY 2026-12-11"] = 650;
    v.r.buy(expired, 1, 0.5, v.r.ny(2026, 12, 11, 14, 0));
    const auto o = v.build();
    REQUIRE(o.trades.size() == 5);
    auto above = [&](const QString& title_part) {
        QSet<bool> sides;
        for (int i = 0; i < o.trades.size(); ++i)
            if (o.trades[i].card.title.contains(title_part))
                for (const auto& m : o.marks)
                    if (m.trade == i) sides.insert(m.above);
        return sides;
    };
    CHECK(above("Long call · Closed") == QSet<bool>{false});
    CHECK(above("Short put") == QSet<bool>{false});
    CHECK(above("Long put · Closed") == QSet<bool>{true});
    CHECK(above("Short call") == QSet<bool>{true});
    CHECK(above("Expired") == QSet<bool>{true});
    // Every option mark is a diamond; the expiry close is dashed and hollow, in the session's last bar, labelled.
    v.v.set_trade_overlay(o);
    const QStringList marks = v.paint("trade mark");
    CHECK(marks.size() == 10);
    for (const auto& m : marks) CHECK(m.contains(" diamond "));
    QString expiry;
    for (const auto& m : marks)
        if (m.contains(" expiry ")) expiry = m;
    REQUIRE_FALSE(expiry.isEmpty());
    CHECK(expiry.contains(QString(" bar %1 ").arg(bar_index(0, 15, 55))));
    CHECK(expiry.contains(" sell above "));
    CHECK_FALSE(expiry.endsWith(" outside"));
    bool labelled = false;
    for (const auto& m : o.marks) labelled |= m.expiry && m.label == "Expired (est.)";
    CHECK(labelled);
    // An option's label: strike and right, quantity and price.
    bool call_label = false;
    for (const auto& m : o.marks) call_label |= m.label == QString::fromUtf8("600C ×1 @ 2.00");
    CHECK(call_label);
}

TEST_CASE("lines follow the FIFO matches and take the trade's P&L colour", "[chart][trades]") {
    // CV4 (V1): F1 BUY 5 @ 2.00, F2 BUY 5 @ 2.20, F3 SELL 4 @ 3.00, F4 SELL 6 @ 2.50.
    ViewRig v(Interval::M5, 12);
    v.r.now = v.r.ny(2026, 10, 19, 12, 0);
    v.set_bars(rth_bars(v.r, {QDate(2026, 10, 15)}));
    add_v1(v.r);
    const auto o = v.build();
    REQUIRE(o.trades.size() == 1);
    REQUIRE(o.marks.size() == 4);
    CHECK(o.trades[0].result == TradeColourRole::Win);
    REQUIRE(o.links.size() == 3);
    CHECK(o.links[0].from == 0);
    CHECK(o.links[0].to == 2);  // F1 -> F3
    CHECK(o.links[1].from == 0);
    CHECK(o.links[1].to == 3);  // F1 -> F4
    CHECK(o.links[2].from == 1);
    CHECK(o.links[2].to == 3);  // F2 -> F4
    v.v.set_trade_overlay(o);
    CHECK(v.summary() == "trades marks 4 links 3 badges 1 open 0");
    CHECK(v.v.trade_colour(TradeColourRole::Win) == v.v.config().up);
    CHECK(v.v.trade_colour(TradeColourRole::Loss) == v.v.config().down);
    // Lines off: none drawn, from the builder or from the view.
    TradesConfig off;
    off.lines = false;
    CHECK(v.build("SPY", true, off).links.isEmpty());
    v.config(off);
    CHECK(v.summary() == "trades marks 4 links 0 badges 1 open 0");
    // A losing trade's lines are in the down colour.
    TradesRig loss;
    loss.buy("SPY", 10, 100, loss.ny(2026, 10, 15, 10, 0));
    loss.sell("SPY", 10, 99, loss.ny(2026, 10, 15, 10, 30));
    const auto n = loss.normalised();
    const auto lo = ui::chart_trades(trades::for_underlying(trades::build_trades(n.fills, loss.env()), n.fills, "SPY", "ib/DU1",
                                                            trades::ChartMode::All, {}, {}),
                                     {}, v.env());
    REQUIRE(lo.trades.size() == 1);
    CHECK(lo.trades[0].result == TradeColourRole::Loss);
}

TEST_CASE("a badge shows the trade's net and hold, the same as the trade history", "[chart][trades]") {
    ViewRig v(Interval::M5, 12);
    v.r.now = v.r.ny(2026, 10, 19, 12, 0);
    v.set_bars(rth_bars(v.r, {QDate(2026, 10, 15)}));
    add_v1(v.r);
    const auto o = v.build();
    const auto t = v.r.build();
    REQUIRE(t.closed.size() == 1);
    REQUIRE(o.badges.size() == 1);
    CHECK(o.badges[0].text == QString::fromUtf8("+$587.00 · 40m"));  // CV4
    CHECK(o.badges[0].text == fmt::money_signed(t.closed[0].net) + QString::fromUtf8(" · ") + trades::hold_label(t.closed[0].hold()));
    CHECK(o.badges[0].mark == 3);  // beside F4, the last closing fill
    CHECK(o.badges[0].role == TradeColourRole::Win);
    CHECK(o.trades[0].card.figures.join(' ').contains(QString::fromUtf8("Net +$587.00")));
    // Drawn just outside the marks, clear of them.
    v.v.set_trade_overlay(o);
    CHECK(v.summary().contains("badges 1"));
    // Estimated fees (Alpaca, a fee rate set): "≈"; an IB commission not in yet: "fees pending".
    TradesRig est;
    est.rates["alpaca"] = trades::FeeRate{0.65, std::nullopt};
    est.exec("alpaca", "PA1", kV1, market::Side::Buy, 1, 2.0, est.ny(2026, 10, 15, 10, 0), std::nullopt);
    est.exec("alpaca", "PA1", kV1, market::Side::Sell, 1, 2.5, est.ny(2026, 10, 15, 10, 20), std::nullopt);
    est.exec("ib", "DU1", kV1, market::Side::Buy, 1, 2.0, est.ny(2026, 10, 15, 11, 0), std::nullopt);
    est.exec("ib", "DU1", kV1, market::Side::Sell, 1, 2.5, est.ny(2026, 10, 15, 11, 20), std::nullopt);
    auto badge_of = [&](const QString& account) {
        const auto n = est.normalised();
        const auto ov = ui::chart_trades(trades::for_underlying(trades::build_trades(n.fills, est.env()), n.fills, "SPY", account,
                                                                trades::ChartMode::All, {}, {}),
                                         {}, v.env());
        REQUIRE(ov.badges.size() == 1);
        return ov.badges[0].text;
    };
    CHECK(badge_of("alpaca/PA1") == QString::fromUtf8("≈+$48.70 · 20m"));
    CHECK(badge_of("ib/DU1") == QString::fromUtf8("+$50.00 · 20m · fees pending"));
}

TEST_CASE("an open stock trade draws a line to the right edge and an axis tag, an open option trade a ring and no line, and "
          "neither draws a pill",
          "[chart][trades]") {
    ViewRig v(Interval::M5, 8);
    v.set_bars(rth_bars(v.r, {QDate(2026, 12, 14)}));
    v.r.buy("SPY", 100, 100.2, v.r.ny(2026, 12, 14, 10, 0));
    v.r.buy("SPY", 100, 100.4, v.r.ny(2026, 12, 14, 10, 30));
    v.r.sell("SPY", 50, 100.8, v.r.ny(2026, 12, 14, 11, 0));  // FIFO: 50 of the first lot closed
    v.r.buy(kCall, 2, 3.10, v.r.ny(2026, 12, 14, 12, 0));
    const auto o = v.build();
    REQUIRE(o.trades.size() == 2);
    REQUIRE(o.open_lines.size() == 1);  // the stock only
    // What is still open: 50 @ 100.20 and 100 @ 100.40, average 100.333…; from the first opening fill.
    CHECK(o.open_lines[0].price == Approx((50 * 100.2 + 100 * 100.4) / 150));
    CHECK(o.open_lines[0].from == v.r.ny(2026, 12, 14, 10, 0));
    CHECK(o.badges.isEmpty());  // no badge for an open trade, and no pill
    int rings = 0;
    for (const auto& m : o.marks) rings += m.ring;
    CHECK(rings == 1);
    v.v.set_trade_overlay(o);
    CHECK(v.summary() == "trades marks 4 links 1 badges 0 open 2");
    CHECK(v.last.contains("trade axis tag " + fmt::plain((50 * 100.2 + 100 * 100.4) / 150, 2)));
    int ring_lines = 0;
    for (const auto& l : v.last) ring_lines += l.startsWith("trade mark") && l.contains(" diamond ") && l.contains(" ring");
    CHECK(ring_lines == 1);
    // The open line runs to the plot's right edge: the pointer near its end finds the stock trade.
    const double y = v.y_of(o.open_lines[0].price);
    const int stock = o.trades[0].option ? 1 : 0;
    CHECK(v.v.trade_at(QPoint(v.v.width() - v.v.price_axis_width() - 3, int(std::lround(y)))) == stock);
}

TEST_CASE("the card of an open trade gives its quantity, average, mark and the portfolio's unrealised P&L, or — and why",
          "[chart][trades]") {
    ViewRig v;
    v.r.buy("SPY", 100, 100.20, v.r.ny(2026, 12, 14, 10, 0));
    portfolio::PositionRow row;
    row.broker = "ib";
    row.pos.account = "DU1";
    row.pos.symbol = "SPY";
    row.pos.qty = 100;
    row.pos.avg_cost = 100.20;
    row.pos.market_price = 101.00;
    row.pos.unrealised = 80.00;
    row.pos.time = v.r.now;
    const portfolio::PositionRow* given = &row;
    auto env = v.env();
    env.position = [&](const QString& b, const QString& a, const QString& s) -> const portfolio::PositionRow* {
        return given && given->broker == b && given->pos.account == a && given->pos.symbol == s ? given : nullptr;
    };
    auto card = [&] {
        const auto o = v.build("SPY", true, {}, "ib/DU1", env);
        REQUIRE(o.trades.size() == 1);
        return o.trades[0].card;
    };
    auto c = card();
    CHECK(c.title == QString::fromUtf8("SPY · Long stock · Open"));
    CHECK(c.account == QString::fromUtf8("PAPER · •••1 · ib"));
    CHECK(c.figures.value(0).startsWith(QString::fromUtf8("Open 100 · avg 100.20")));
    CHECK(c.figures.contains(QString::fromUtf8("Mark 101.00 · Unrealised +$80.00 (Portfolio panel)")));
    CHECK(c.notes.isEmpty());
    // The panel holds another quantity: the journal's, "—", and why.
    row.pos.qty = 60;
    c = card();
    CHECK(c.figures.value(0).startsWith("Open 100"));
    CHECK(c.figures.contains(QString::fromUtf8("Mark — · Unrealised —")));
    CHECK(c.notes.contains("Unrealised not shown: the Portfolio panel holds 60, the journal 100"));
    // No row at all.
    given = nullptr;
    c = card();
    CHECK(c.figures.contains(QString::fromUtf8("Mark — · Unrealised —")));
    CHECK(c.notes.contains("Unrealised not shown: the Portfolio panel has no SPY position in this account"));

    // A short stock position: the panel's quantity is negative, as the journal's.
    ViewRig sv;
    sv.r.sell("QQQ", 30, 500.00, sv.r.ny(2026, 12, 14, 10, 0));
    portfolio::PositionRow short_row;
    short_row.broker = "ib";
    short_row.pos.account = "DU1";
    short_row.pos.symbol = "QQQ";
    short_row.pos.qty = -30;
    short_row.pos.avg_cost = 500.00;
    short_row.pos.market_price = 498.00;
    short_row.pos.unrealised = 60.00;
    short_row.pos.time = sv.r.now;
    auto senv = sv.env();
    senv.position = [&](const QString& b, const QString& a, const QString& s) -> const portfolio::PositionRow* {
        return b == "ib" && a == "DU1" && s == "QQQ" ? &short_row : nullptr;
    };
    auto so = sv.build("QQQ", true, {}, "ib/DU1", senv);
    REQUIRE(so.trades.size() == 1);
    CHECK(so.trades[0].card.title == QString::fromUtf8("QQQ · Short stock · Open"));
    CHECK(so.trades[0].card.figures.contains(QString::fromUtf8("Mark 498.00 · Unrealised +$60.00 (Portfolio panel)")));
    short_row.pos.qty = 30;  // the opposite side: not the same position
    so = sv.build("QQQ", true, {}, "ib/DU1", senv);
    CHECK(so.trades[0].card.figures.contains(QString::fromUtf8("Mark — · Unrealised —")));

    // An option: the panel's row is the contract's (its OCC symbol), not the underlying's.
    ViewRig ov;
    ov.r.buy(kCall, 2, 3.10, ov.r.ny(2026, 12, 14, 10, 0));
    portfolio::PositionRow opt_row;
    opt_row.broker = "ib";
    opt_row.pos.account = "DU1";
    opt_row.pos.symbol = kCall;
    opt_row.pos.qty = 2;
    opt_row.pos.avg_cost = 3.10;
    opt_row.pos.multiplier = 100;
    opt_row.pos.market_price = 3.40;
    opt_row.pos.unrealised = 60.00;
    opt_row.pos.time = ov.r.now;
    QStringList asked;
    auto oenv = ov.env();
    oenv.position = [&](const QString& b, const QString& a, const QString& s) -> const portfolio::PositionRow* {
        asked << s;
        return b == "ib" && a == "DU1" && s == kCall ? &opt_row : nullptr;
    };
    const auto oo = ov.build("SPY", true, {}, "ib/DU1", oenv);
    REQUIRE(oo.trades.size() == 1);
    CHECK(asked.contains(kCall));
    CHECK(oo.trades[0].card.figures.contains(QString::fromUtf8("Mark 3.40 · Unrealised +$60.00 (Portfolio panel)")));
}

TEST_CASE("the card lists every fill with the underlying's recorded price, or — and why", "[chart][trades]") {
    ViewRig v;
    v.r.now = v.r.ny(2026, 12, 16, 12, 0);
    const QString c1 = "SPY261218C00600000";
    auto& f1 = v.r.buy(c1, 1, 2.0, v.r.ny(2026, 12, 15, 10, 0), 1.0);
    f1.underlying_px = 581.12;
    f1.underlying_basis = "mid";
    f1.underlying_at = f1.time;
    v.r.sell(c1, 1, 2.5, v.r.ny(2026, 12, 15, 10, 20), 1.0);  // recorded without a fresh quote
    v.r.buy(c1, 1, 2.0, v.r.ny(2026, 12, 14, 10, 0));    // before C1 merged
    v.r.sell(c1, 1, 2.1, v.r.ny(2026, 12, 14, 10, 5));
    const auto o = v.build();
    REQUIRE(o.trades.size() == 2);
    const auto& older = o.trades[0].card;
    const auto& newer = o.trades[1].card;
    CHECK(newer.fill_header == "\tTime (ET)\tSide\tQty\tPrice\tSPY at fill");
    REQUIRE(newer.fills.size() == 2);
    CHECK(newer.fills[0] == "Entry\t10:00:00\tBUY\t1\t2.00\t581.12 mid");
    CHECK(newer.fills[1] == QString::fromUtf8("Exit\t10:20:00\tSELL\t1\t2.50\t— not recorded: no fresh quote"));
    CHECK(older.fills[0].endsWith(QString::fromUtf8("— recorded before this version")));
    CHECK(newer.figures.value(0) == QString::fromUtf8("Hold 20m · Gross +$50.00 · Fees $2.00 · Net +$48.00"));
    CHECK(newer.title == QString::fromUtf8("SPY 600C 18 Dec 26 · Long call · Closed"));
    // As the view gives it: every line, the columns spaced.
    v.v.set_trade_overlay(o);
    v.set_bars(rth_bars(v.r, {QDate(2026, 12, 14), QDate(2026, 12, 15)}));
    v.paint();
    const QStringList text = v.v.trade_card_text(1);
    CHECK(text.value(0) == newer.title);
    CHECK(text.contains("Entry  10:00:00  BUY  1  2.00  581.12 mid"));
}

TEST_CASE("Off, Today and All, and each switch, change what is drawn", "[chart][trades]") {
    WindowRig r;
    auto* w = r.start(r.spy);
    auto shown = [&] { return w->view()->trade_overlay(); };
    auto options = [&] {
        int n = 0;
        for (const auto& t : shown().trades) n += t.option;
        return n;
    };
    // All: Friday's round trip, today's call, the open position.
    CHECK(shown().trades.size() == 3);
    CHECK(options() == 1);
    auto pick = [&](const QString& text) {
        QMenu m;
        w->fill_trades_menu(&m);
        auto* a = action(m, text);
        REQUIRE(a);
        REQUIRE(a->isEnabled());
        a->trigger();
    };
    pick("Today");  // today's call and every open trade
    CHECK(shown().trades.size() == 2);
    pick("Stock trades");
    CHECK(shown().trades.size() == 1);
    CHECK(options() == 1);
    pick("Stock trades");
    pick("Option trades");
    CHECK(shown().trades.size() == 1);
    CHECK(options() == 0);
    pick("Option trades");
    pick("All");
    CHECK(shown().trades.size() == 3);
    CHECK_FALSE(shown().links.isEmpty());
    pick("Lines");
    CHECK(shown().links.isEmpty());
    // Off hides the layer: nothing is drawn and nothing is found.
    r.show_bars(w, {QDate(2026, 12, 11), QDate(2026, 12, 14)});
    (void)w->view()->grab();
    CHECK(w->view()->render_log().join('\n').contains("trades marks"));
    pick("Off");
    CHECK_FALSE(WindowRig::trades_layer(w).visible);
    (void)w->view()->grab();
    CHECK_FALSE(w->view()->render_log().join('\n').contains("trades"));
    QMenu m;
    w->fill_trades_menu(&m);
    CHECK(action(m, "Off")->isChecked());
    CHECK_FALSE(action(m, "Lines")->isEnabled());  // the switches wait for the layer
}

TEST_CASE("with no trades for the account on the symbol, the menu says so", "[chart][trades]") {
    WindowRig r(false);  // no saved account: the live one is chosen first (D2)
    auto* w = r.start(r.spy);
    CHECK(w->trades_account() == "ib/U2");
    CHECK(w->trades_on_symbol() == 0);
    QMenu m;
    w->fill_trades_menu(&m);
    auto* note = action(m, "No SPY trades in");
    REQUIRE(note);
    CHECK(note->text() == QString::fromUtf8("No SPY trades in •••2"));
    CHECK_FALSE(note->isEnabled());
    // The accounts, with their badges: the live one chosen.
    auto* live = action(m, QString::fromUtf8("LIVE · •••2 · ib"));
    auto* paper = action(m, QString::fromUtf8("PAPER · •••1 · ib"));
    REQUIRE(live);
    REQUIRE(paper);
    CHECK(live->isChecked());
    CHECK_FALSE(paper->isChecked());
    // The paper account has SPY trades: no note.
    paper->trigger();
    CHECK(w->trades_on_symbol() == 3);
    QMenu m2;
    w->fill_trades_menu(&m2);
    CHECK_FALSE(action(m2, "No SPY trades"));
}

TEST_CASE("with Text on mouseover, labels and badges are drawn only for the hovered trade", "[chart][trades]") {
    ViewRig v(Interval::M5, 12);
    v.r.now = v.r.ny(2026, 10, 19, 12, 0);
    v.set_bars(rth_bars(v.r, {QDate(2026, 10, 15)}));
    add_v1(v.r);
    v.v.set_trade_overlay(v.build());
    // Text always: labels (one that would cover another is left out; the card lists every fill) and the badge.
    const QString always = v.paint("trades labels").value(0);
    CHECK(always.section(' ', 2).toInt() >= 2);
    CHECK(v.last.contains("trades marks 4 links 3 badges 1 open 0"));
    TradesConfig hover;
    hover.text_hover = true;
    v.config(hover);
    v.paint();
    CHECK(v.last.contains("trades labels 0"));
    CHECK(v.last.contains("trades marks 4 links 3 badges 0 open 0"));
    CHECK(v.v.overlay_log().isEmpty());
    // Hover F1: its trade's four labels and its badge, in the hover pass.
    v.move(v.centre(bar_index(0, 9, 30), false).toPoint());
    CHECK(v.v.hovered_trade() == 0);
    CHECK(v.v.overlay_log().value(0) == QString("hover trade 0 labels 4 badge 1"));
    // A badge isn't found where it isn't drawn.
    v.move(QPoint(5, 5));
    CHECK(v.v.hovered_trade() == -1);
    CHECK(v.v.overlay_log().isEmpty());
}

TEST_CASE("the pointer within 8 px of a mark or 5 px of a line finds its trade, and the card stays inside the chart",
          "[chart][trades]") {
    ViewRig v(Interval::M5, 8);
    v.set_bars(rth_bars(v.r, {QDate(2026, 12, 14)}));
    const int a = bar_index(0, 11, 0), b = bar_index(0, 13, 0), last = bar_index(0, 15, 55);
    chart::TradeOverlay o;
    o.trades = {overlay_trade("option", TradeColourRole::Win, true), overlay_trade("late", TradeColourRole::Scratch, true, true)};
    o.trades[0].card.fills = {"Entry\t11:00:00\tBUY\t1\t1.00\t—", "Exit\t13:00:00\tSELL\t1\t1.50\t—"};
    o.trades[1].card.fills = {"Entry\t15:57:00\tBUY\t1\t1.00\t—"};
    o.marks = {mark(0, 0, v.r.ny(2026, 12, 14, 11, 0), true, true, false, true), mark(0, 1, v.r.ny(2026, 12, 14, 13, 0), false, false, false, true),
               mark(1, 0, v.r.ny(2026, 12, 14, 15, 57), true, true, false, true)};
    o.links = {{0, 0, 1}};
    o.badges = {{0, 1, "+$50.00 · 2h 00m", TradeColourRole::Win}};
    v.v.set_trade_overlay(o);
    v.paint();
    const double s = v.half();
    const QPointF ca = v.centre(a, false), cb = v.centre(b, false);
    // A mark: within 8 px of its edge, not past it.
    CHECK(v.v.trade_at(QPointF(ca.x(), ca.y() + s + 7).toPoint()) == 0);
    CHECK(v.v.trade_at(QPointF(ca.x(), ca.y() + s + 11).toPoint()) == -1);
    // A line: within 5 px, not 8.
    const QPointF mid = (ca + cb) / 2;
    CHECK(v.v.trade_at(QPointF(mid.x(), mid.y() + 4).toPoint()) == 0);
    CHECK(v.v.trade_at(QPointF(mid.x(), mid.y() + 8).toPoint()) == -1);
    // Outside the plot (the price axis): nothing.
    CHECK(v.v.trade_at(QPoint(v.v.width() - 5, int(ca.y()))) == -1);
    // The card of the trade at the right edge, near the bottom: inside the chart's plot.
    const QPointF cl = v.centre(last, false);
    v.move(cl.toPoint());
    REQUIRE(v.v.hovered_trade() == 1);
    const QRect plot(0, 0, v.v.width() - v.v.price_axis_width(), v.v.height() - v.v.time_axis_height());
    CHECK(plot.contains(v.v.trade_card_rect()));
    // Hovering keeps the cached chart: the render log isn't written again.
    const QStringList before = v.v.render_log();
    v.move(ca.toPoint());
    CHECK(v.v.hovered_trade() == 0);
    CHECK(v.v.render_log() == before);
    CHECK(plot.contains(v.v.trade_card_rect()));
    // A rebuild keeps the hovered trade (by its id) and, when only a card changed, the cached chart.
    o.trades[0].card.figures = {"changed"};
    v.v.set_trade_overlay(o);
    CHECK(v.v.hovered_trade() == 0);
    (void)v.v.grab();
    CHECK(v.v.render_log() == before);
    CHECK(v.v.trade_card_text(0).contains("changed"));
}

TEST_CASE("a hidden Trades layer draws nothing and finds no trade under the pointer", "[chart][trades]") {
    ViewRig v(Interval::M5, 8);
    v.set_bars(rth_bars(v.r, {QDate(2026, 12, 14)}));
    v.r.buy("SPY", 10, 100.2, v.r.ny(2026, 12, 14, 10, 0));
    v.v.set_trade_overlay(v.build());
    v.paint();
    const QPointF c = v.centre(bar_index(0, 10, 0), false);
    REQUIRE(v.v.trade_at(c.toPoint()) == 0);
    v.layer().visible = false;
    v.v.layers_changed();
    v.paint();
    for (const auto& l : v.last) CHECK_FALSE(l.startsWith("trade"));
    CHECK(v.v.trade_at(c.toPoint()) == -1);
    v.move(c.toPoint());
    CHECK(v.v.hovered_trade() == -1);
    CHECK(v.v.overlay_log().isEmpty());
}

TEST_CASE("a new overlay finds no trade under the pointer until it is painted", "[chart][trades]") {
    ViewRig v(Interval::M5, 8);
    v.set_bars(rth_bars(v.r, {QDate(2026, 12, 14)}));
    for (int k = 0; k < 4; ++k) {
        v.r.buy("SPY", 10, 100.2, v.r.ny(2026, 12, 14, 10 + k, 0));
        v.r.sell("SPY", 10, 100.4, v.r.ny(2026, 12, 14, 10 + k, 30));
    }
    v.v.set_trade_overlay(v.build());
    v.paint();
    const QPointF c = v.centre(bar_index(0, 10, 0), false);
    REQUIRE(v.v.trade_at(c.toPoint()) == 0);
    // Fewer marks, or none, before the next paint: the old geometry names marks that are gone.
    v.v.set_trade_overlay({});
    CHECK(v.v.trade_at(c.toPoint()) == -1);
    CHECK(v.v.trade_card_text(0).isEmpty());
    QMouseEvent e(QEvent::MouseMove, QPointF(c), v.v.mapToGlobal(c), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&v.v, &e);
    CHECK(v.v.hovered_trade() == -1);
    chart::TradeOverlay one;
    one.trades = {overlay_trade("x")};
    one.marks = {mark(0, 0, v.r.ny(2026, 12, 14, 15, 0), true, true, false, false, 100.2)};
    v.v.set_trade_overlay(one);
    CHECK(v.v.trade_at(c.toPoint()) == -1);
    v.paint();
    CHECK(v.v.trade_at(v.centre(bar_index(0, 15, 0), false).toPoint()) == 0);
}

TEST_CASE("a card taller than the chart shows the first fills and how many more", "[chart][trades]") {
    ViewRig v(Interval::M5, 8, 900);
    v.v.resize(900, 300);
    v.set_bars(rth_bars(v.r, {QDate(2026, 12, 14)}));
    chart::TradeOverlay o;
    o.trades = {overlay_trade("scaled", TradeColourRole::Win, true)};
    o.trades[0].card.fill_header = "\tTime (ET)\tSide\tQty\tPrice\tSPY at fill";
    for (int k = 0; k < 40; ++k) o.trades[0].card.fills << QString("Entry\t10:%1:00\tBUY\t1\t1.00\t—").arg(k, 2, 10, QChar('0'));
    o.trades[0].card.figures = {"Hold 1h 00m · Net +$1.00"};
    o.marks = {mark(0, 0, v.r.ny(2026, 12, 14, 12, 0), true, true, false, true)};
    v.v.set_trade_overlay(o);
    v.paint();
    v.move(v.centre(bar_index(0, 12, 0), false).toPoint());
    REQUIRE(v.v.hovered_trade() == 0);
    const QStringList log = v.v.overlay_log();
    REQUIRE(log.size() == 2);
    const int shown = log[1].section(' ', 2, 2).toInt();
    CHECK(shown >= 1);
    CHECK(shown < 40);
    CHECK(log[1] == QString("card fills %1 of 40").arg(shown));
    const QRect plot(0, 0, v.v.width() - v.v.price_axis_width(), v.v.height() - v.v.time_axis_height());
    CHECK(plot.contains(v.v.trade_card_rect()));
    // The text still has every fill.
    CHECK(v.v.trade_card_text(0).size() == 2 + 1 + 40 + 1);
}

TEST_CASE("Renko and Kagi draw no trades and the menu says why", "[chart][trades]") {
    ViewRig v(Interval::M5, 8);
    v.set_bars(rth_bars(v.r, {QDate(2026, 12, 14)}));
    v.r.buy("SPY", 10, 100.2, v.r.ny(2026, 12, 14, 10, 0));
    v.v.set_trade_overlay(v.build());
    for (auto type : {chart::ChartType::Renko, chart::ChartType::Kagi}) {
        auto cfg = v.v.config();
        cfg.type = type;
        cfg.renko_box = 0.1;
        cfg.kagi_amount = 0.1;
        v.v.set_config(cfg);
        v.paint();
        CHECK(v.last.contains("trades off: not time-based"));
        CHECK(v.paint("trade mark").isEmpty());
        CHECK(v.v.trade_at(v.centre(0, false).toPoint()) == -1);
    }
    WindowRig r;
    auto* w = r.start(r.spy);
    w->set_chart_type(chart::ChartType::Renko);
    QMenu m;
    w->fill_trades_menu(&m);
    REQUIRE(action(m, "Not shown on Renko or Kagi charts"));
    CHECK_FALSE(action(m, "Not shown on Renko or Kagi charts")->isEnabled());
    for (const char* mode : {"Off", "Today", "All"}) CHECK_FALSE(action(m, mode)->isEnabled());
    w->set_chart_type(chart::ChartType::Candles);
    QMenu m2;
    w->fill_trades_menu(&m2);
    CHECK_FALSE(action(m2, "Not shown on Renko"));
    CHECK(action(m2, "All")->isEnabled());
}

TEST_CASE("the account is shared by every chart", "[chart][trades]") {
    WindowRig r;
    auto* w = r.start(r.spy);
    auto* other = r.win->new_chart_window("CHA");
    REQUIRE(other);
    spin(30);
    CHECK(w->trades_account() == "ib/DU1");
    CHECK(other->trades_account() == "ib/DU1");
    QMenu m;
    w->fill_trades_menu(&m);
    auto* live = action(m, QString::fromUtf8("LIVE · •••2"));
    REQUIRE(live);
    live->trigger();
    CHECK(w->trades_account() == "ib/U2");
    CHECK(other->trades_account() == "ib/U2");
    CHECK(r.ctx.user->setting("chart_trades_account").toString() == "ib/U2");
    CHECK(w->view()->trade_overlay().trades.isEmpty());  // no SPY trades on U2
    // A chart opened later starts on it, and it isn't saved in the layer.
    auto* later = r.win->new_chart_window("SPY");
    REQUIRE(later);
    CHECK(later->trades_account() == "ib/U2");
    CHECK_FALSE(QJsonDocument(trades_json(w->state()["layers"].toArray())).toJson().contains("U2"));
}

TEST_CASE("a new fill is drawn on the next turn", "[chart][trades]") {
    WindowRig r;
    auto* w = r.start(r.spy);
    r.show_bars(w, {QDate(2026, 12, 11), QDate(2026, 12, 14)});
    auto drawn = [&] {
        (void)w->view()->grab();
        for (const auto& l : w->view()->render_log())
            if (l.startsWith("trades marks ")) return l.section(' ', 2, 2).toInt();
        return -1;
    };
    const int marks = w->view()->trade_overlay().marks.size();
    const int before = drawn();
    REQUIRE(before > 0);
    // The open position is sold: the journal's executions_changed reaches the service, which reads on the next turn, and
    // the chart rebuilds on its changed().
    r.fill("SPY", market::Side::Sell, 50, 101.00, r.ny(2026, 12, 14, 14, 0));
    r.svc->on_executions_changed();
    CHECK(w->view()->trade_overlay().marks.size() == marks);
    REQUIRE(wait_until([&] { return w->view()->trade_overlay().marks.size() == marks + 1; }, 3000));
    const auto& o = w->view()->trade_overlay();
    CHECK(o.open_lines.isEmpty());  // closed now: its badge instead
    CHECK(o.badges.size() == 3);
    CHECK(drawn() == before + 1);
}

TEST_CASE("a fill redraws the charts of its underlying only, and Refresh and a settings change redraw every chart",
          "[chart][trades]") {
    WindowRig r;
    r.fill("CHA", market::Side::Buy, 10, 50.0, r.ny(2026, 12, 14, 10, 0));
    r.master.insert("CHA", {InstrumentKind::Stock, 1, {}});
    auto* spy = r.start(r.spy);
    auto* cha = r.win->new_chart_window("CHA");
    REQUIRE(cha);
    REQUIRE(wait_until([&] { return cha->trades_on_symbol() == 1; }, 3000));
    spin(50);
    struct Builds {
        int spy, cha;
        bool operator==(const Builds&) const = default;
    };
    auto builds = [&] { return Builds{spy->trades_builds(), cha->trades_builds()}; };
    int changes = 0;
    QObject::connect(r.svc.get(), &trades::TradeHistoryService::changed, spy, [&] { ++changes; });
    // Runs `f` and waits for the rebuild it asks for.
    auto after = [&](const std::function<void()>& f) {
        const int c = changes;
        f();
        REQUIRE(wait_until([&] { return changes > c; }, 3000));
        spin(10);
        return builds();
    };
    auto fill = [&](const QString& symbol, int minute) {
        return after([&] {
            r.fill(symbol, market::Side::Buy, 1, 100.0, r.ny(2026, 12, 14, 14, minute));
            r.svc->on_executions_changed();
        });
    };
    Builds now = builds();
    CHECK(fill("AAPL", 0) == now);  // on neither chart
    now = builds();
    CHECK(fill(kCall, 1) == Builds{now.spy + 1, now.cha});  // a SPY option is on SPY's chart
    CHECK(spy->trades_on_symbol() == 4);
    now = builds();
    CHECK(fill("CHA", 2) == Builds{now.spy, now.cha + 1});
    now = builds();
    CHECK(after([&] { r.svc->reload_settings(); }) == Builds{now.spy + 1, now.cha + 1});
    now = builds();
    const Builds refreshed = after([&] { r.svc->refresh(); });
    CHECK(refreshed.spy > now.spy);
    CHECK(refreshed.cha > now.cha);
}

TEST_CASE("a rebuild on a worker reaches the chart when it lands", "[chart][trades]") {
    WindowRig r;
    // An Alpaca trade: its fees are the rate's estimate, so a rate change rebuilds the service.
    r.exec("alpaca", "PA1", "SPY", market::Side::Buy, 10, 100.0, r.ny(2026, 12, 14, 10, 0), std::nullopt, market::PaperFlag::Paper);
    r.exec("alpaca", "PA1", "SPY", market::Side::Sell, 10, 101.0, r.ny(2026, 12, 14, 11, 0), std::nullopt, market::PaperFlag::Paper);
    auto* w = r.start(r.spy);
    w->set_trades_account("alpaca/PA1");
    auto badge = [&] {
        const auto& o = w->view()->trade_overlay();
        return o.badges.isEmpty() ? QString() : o.badges[0].text;
    };
    REQUIRE(badge() == QString::fromUtf8("+$10.00 · 1h 00m"));
    // Every lease released; the rate changes meanwhile, so the service is stale. Every rebuild now runs on a worker.
    r.svc->set_worker_rows(0);
    const QString id = WindowRig::trades_layer(w).id;
    w->change([&] { w->layer(id)->visible = false; });
    REQUIRE(r.svc->leases() == 0);
    r.rates["alpaca"] = trades::FeeRate{std::nullopt, 0.01};
    r.svc->reload_settings();
    // Shown again: the lease starts the worker, and the chart is built at once from what the service holds. When the
    // worker lands, its changed() rebuilds the chart.
    w->change([&] { w->layer(id)->visible = true; });
    REQUIRE(wait_until([&] { return !r.svc->rebuilding() && r.svc->applied_generation() == r.svc->generation(); }, 3000));
    spin(10);
    CHECK(badge() == QString::fromUtf8("≈+$9.80 · 1h 00m"));
}

TEST_CASE("a chart holds the lease while shown in the workspace: not in a background tab or closed, but behind the Trade "
          "history view",
          "[chart][trades]") {
    WindowRig r;
    auto* front = r.start(r.spy);
    REQUIRE(front->holds_trades_lease());
    auto* area = r.win->chart_dock(front)->dockAreaWidget();
    REQUIRE(area);
    auto* back = r.win->new_chart_window("CHA", {}, area, false);  // a tab in the same area: now in front
    REQUIRE(back);
    spin(30);
    CHECK(back->holds_trades_lease());
    CHECK_FALSE(front->holds_trades_lease());
    CHECK(r.svc->leases() == 1);
    area->setCurrentDockWidget(r.win->chart_dock(front));
    spin(30);
    CHECK(front->holds_trades_lease());
    CHECK_FALSE(back->holds_trades_lease());
    // Behind the Trade history view: kept (the page adds its own).
    r.win->show_view(View::TradeHistory);
    spin(30);
    CHECK(front->holds_trades_lease());
    CHECK(r.svc->leases() == 2);
    r.win->show_view(View::Charts);
    spin(30);
    CHECK(r.svc->leases() == 1);
    // Closed: released.
    r.win->chart_dock(front)->toggleView(false);
    spin(30);
    CHECK_FALSE(front->holds_trades_lease());
}

TEST_CASE("choosing what is already chosen in the Trades menu changes nothing", "[chart][trades]") {
    WindowRig r;
    auto* w = r.start(r.spy);
    REQUIRE_FALSE(w->dirty());
    const int builds = w->trades_builds();
    QMenu m;
    w->fill_trades_menu(&m);
    action(m, "All")->trigger();
    action(m, "Always")->trigger();
    CHECK_FALSE(w->dirty());
    CHECK(w->trades_builds() == builds);
    CHECK(w->toolbar_button("trades")->text() == QString::fromUtf8("⇅ Trades · All"));
    // Filled again (as the button's menu on each show): one set of action groups, not one more each time.
    w->fill_trades_menu(&m);
    w->fill_trades_menu(&m);
    CHECK(m.findChildren<QActionGroup*>(QString(), Qt::FindDirectChildrenOnly).size() == 3);
    // A real choice: an undo point, and the button says so.
    QMenu m2;
    w->fill_trades_menu(&m2);
    action(m2, "Today")->trigger();
    CHECK(w->dirty());
    CHECK(w->toolbar_button("trades")->text() == QString::fromUtf8("⇅ Trades · Today"));
    QMenu m3;
    w->fill_trades_menu(&m3);
    action(m3, "Off")->trigger();
    CHECK(w->toolbar_button("trades")->text() == QString::fromUtf8("⇅ Trades · Off"));
}

TEST_CASE("an open trade's card counts its time held as the clock moves", "[chart][trades]") {
    WindowRig r;
    auto* w = r.start(r.spy);
    auto open_card = [&] {
        for (const auto& t : w->view()->trade_overlay().trades)
            if (t.open) return t.card.figures.value(0);
        return QString();
    };
    // 50 SPY bought at 11:00; the rig's clock says 15:00.
    CHECK(open_card().endsWith(QString::fromUtf8("held 4h 00m")));
    // The window builds the card again each minute, while an open trade is shown.
    QTimer* clock = w->trades_clock();
    CHECK(clock->isActive());
    CHECK(clock->interval() == 60000);
    r.now += 5 * 60000;
    clock->start(20);  // the next minute, sooner
    REQUIRE(wait_until([&] { return open_card().endsWith(QString::fromUtf8("held 4h 05m")); }, 2000));
    // No open trade shown: the clock stops.
    QMenu m;
    w->fill_trades_menu(&m);
    action(m, "Off")->trigger();
    CHECK_FALSE(clock->isActive());
}

TEST_CASE("a theme change recolours the overlay without a rebuild", "[chart][trades]") {
    WindowRig r;
    auto* w = r.start(r.spy);
    r.show_bars(w, {QDate(2026, 12, 11), QDate(2026, 12, 14)});
    (void)w->view()->grab();
    auto colours = [&] {
        QSet<QString> out;
        for (const auto& l : w->view()->render_log())
            if (l.startsWith("trade mark")) out.insert(l.section(" colour ", 1).section(' ', 0, 0));
        return out;
    };
    CHECK(colours() == QSet<QString>{"#4285f4", "#e040fb"});  // the dark theme's buy blue and sell magenta
    const int builds = w->trades_builds();
    r.win->set_theme("light");
    (void)w->view()->grab();
    CHECK(colours() == QSet<QString>{"#1565c0", "#aa00aa"});
    CHECK(w->trades_builds() == builds);
    CHECK(w->view()->trade_colour(TradeColourRole::Open) == QColor(230, 126, 0));
}

TEST_CASE("an option whose root ends in a digit charts the stock the shared rule names", "[chart][trades]") {
    WindowRig r;
    auto* w = r.start(r.spy);
    const Instrument demo1 = add_stock(r.im, "DEMO1");
    // An option the master holds without an underlying (an outside order's contract): DEMO1, not a stock "DEMO".
    Instrument opt;
    opt.code = "DEMO1261218C00100000";
    opt.kind = InstrumentKind::Option;
    opt.option_root = "DEMO1";
    REQUIRE(opt.is_option());
    REQUIRE(w->set_instrument(opt));
    CHECK(w->instrument().id == demo1.id);
}

TEST_CASE("one new fill with 1, 4 and 9 charts over 5,000 and 50,000 fill rows (measurement)", "[.][perf][trades]") {
    // DE8's measurement (decisions 0015 and 0021): the GUI thread's time from one execution to the last chart's layer, over
    // round trips on nine underlyings in one account, divided between its parts.
    const QStringList roots{"SPY", "QQQ", "AAPL", "TSLA", "NVDA", "MSFT", "AMZN", "META", "GOOG"};
    for (const int size : {4988, 50000}) {  // the first stays below the worker's 5,000 with the nine fills added
        for (const int charts : {1, 4, 9}) {
            WindowRig r;
            r.rows.clear();
            r.next_id = 1;
            for (const auto& s : roots) {
                r.master.insert(s, {InstrumentKind::Stock, 1, {}});
                add_stock(r.im, s);
            }
            for (int i = 0; r.rows.size() + 4 <= size; ++i) {
                const QDate day = QDate(2024, 1, 2).addDays(i / 20);
                if (day.dayOfWeek() > 5) continue;
                const QString sym =
                    market::symbology::occ_compact({roots[i % 9], day, i % 3 ? QChar('C') : QChar('P'), 100.0 + i % 40});
                const Millis t = r.ny_time(day, 9 * 60 + 35 + (i % 20) * 15);
                r.fill(sym, market::Side::Buy, 5, 2.00, t);
                r.fill(sym, market::Side::Sell, 5, 2.10 + (i % 7) * 0.05 - 0.15, t + 600000);
            }
            auto* w = r.start(r.spy);
            QVector<ui::ChartWindow*> all{w};
            for (int i = 1; i < charts; ++i) all.push_back(r.win->new_chart_window(roots[i]));
            spin(100);
            for (auto* c : all) REQUIRE(c->trades_on_symbol() > 0);
            // The median of nine single fills, all on SPY.
            QVector<trades::TradeHistoryService::Cost> costs;
            for (int i = 0; i < 9; ++i) {
                const auto gen = r.svc->applied_generation();
                r.exec("ib", "DU1", "SPY", i % 2 ? market::Side::Sell : market::Side::Buy, 10, 100.0 + i, r.ny(2026, 12, 14, 11, i));
                r.svc->on_executions_changed();
                REQUIRE(wait_until([&] { return r.svc->applied_generation() > gen && !r.svc->rebuilding(); }, 10000));
                costs.push_back(r.svc->last_cost());
            }
            std::sort(costs.begin(), costs.end(), [](const auto& a, const auto& b) { return a.gui() < b.gui(); });
            const auto& c = costs[4];
            std::printf("%6d rows, %d chart(s), %s, %d rows normalised: GUI %.2f ms (read %.2f, env %.2f, apply %.2f, charts %.2f); "
                        "rebuild %.2f ms (normalise %.2f, accounts %.2f, trades %.2f, merge %.2f)\n",
                        int(r.rows.size()), charts, c.worker ? "worker" : "GUI thread", c.rows, c.gui() / 1000.0, c.read / 1000.0,
                        c.env / 1000.0, c.apply / 1000.0, c.listeners / 1000.0, c.total / 1000.0, c.normalise / 1000.0,
                        c.accounts / 1000.0, c.trades / 1000.0, c.merge / 1000.0);
            std::fflush(stdout);
        }
    }
}
