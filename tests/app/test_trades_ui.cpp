// SPDX-License-Identifier: Apache-2.0
// The Charts / Trade history view switch and the Trade history page (docs/trade-history-plan.md, H4 onward). Offscreen
// widgets over synthetic fills.
#include "trades_rig.hpp"

#include <DockAreaWidget.h>
#include <DockManager.h>
#include <DockWidget.h>

#include <QActionGroup>
#include <QButtonGroup>
#include <QMenuBar>
#include <QScrollArea>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QToolBar>

#include "options/options.hpp"
#include "trades/trade_history.hpp"
#include "ui/chart_window.hpp"
#include "ui/main_window.hpp"
#include "ui/trade_history_panel.hpp"

using namespace swa_test;
using trades::TradeHistoryService;
using View = ui::MainWindow::View;

namespace {

// Fill rows the test writes, served as the journal would serve them.
struct RowsSource final : trades::FillSource {
    const QVector<FillRow>* rows;
    explicit RowsSource(const QVector<FillRow>* r) : rows(r) {}
    QVector<FillRow> read(qint64 after_id, int limit) override {
        QVector<FillRow> out;
        for (const auto& r : *rows)
            if (r.id > after_id && out.size() < limit) out.push_back(r);
        return out;
    }
};

Instrument add_stock(market::InstrumentMaster& m, const QString& code) {
    Instrument in;
    in.code = code;
    in.name = code + " Synthetic Inc";
    in.synthetic = true;
    in.id = m.ensure(in);
    return in;
}

// A main window with the app's services over temporary stores, and a trade history service over the rig's rows.
struct UiRig : TradesRig {
    hub::DataHub hub;
    market::InstrumentMaster im{*stores.market};
    history::HistoryService hist{*stores.market, cal, im, hub};
    history::QuoteService quotes{hub, cal};
    indicators::IndicatorHost host{hist, im, cal, SWA_TEST_TZDATA};
    QTemporaryDir tmp;
    scripting::BuildService builds{tmp.path() + "/sdk", tmp.path() + "/builds"};
    options::OptionChainService chain{hub, im, cal, nullptr, [] { return now_ms(); }};
    std::unique_ptr<TradeHistoryService> svc;
    ui::AppContext ctx;
    std::unique_ptr<ui::MainWindow> win;
    Instrument aapl, msft;  // charted symbols the default watchlist (AAPL, MSFT, SPY, QQQ) doesn't hold
    QHash<QString, int> demand_notices;  // "kind key" -> demand changes the hub reported

    explicit UiRig(bool with_history = true) {
        now = ny(2026, 10, 19, 12, 0);
        // Two closed trades on IB paper DU1, one on IB live U2.
        buy("AAPL", 100, 200.00, ny(2026, 10, 15, 10, 0));
        sell("AAPL", 100, 202.00, ny(2026, 10, 15, 11, 0));
        buy("SPY261016C00582000", 2, 3.10, ny(2026, 10, 14, 9, 42));
        sell("SPY261016C00582000", 2, 5.40, ny(2026, 10, 14, 10, 0));
        exec("ib", "U2", "TSLA", market::Side::Buy, 10, 250, ny(2026, 9, 1, 10), 1.0, market::PaperFlag::Live);
        exec("ib", "U2", "TSLA", market::Side::Sell, 10, 255, ny(2026, 9, 1, 11), 1.0, market::PaperFlag::Live);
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
        for (const char* code : {"AAPL", "MSFT", "SPY", "QQQ"}) add_stock(im, code);
        aapl = add_stock(im, "CHA");
        msft = add_stock(im, "CHB");
        if (with_history) {
            svc = std::make_unique<TradeHistoryService>(std::make_unique<RowsSource>(&rows), env(), &hub);
            ctx.trade_history = svc.get();
        }
        hub.set_demand_listener([this](const QString& kind, const QString& key, int) { ++demand_notices[kind + " " + key]; });
        win = std::make_unique<ui::MainWindow>(ctx);
    }
    ~UiRig() {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        win.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    FillRow& buy(const QString& sym, double qty, double price, Millis t) {
        return exec("ib", "DU1", sym, market::Side::Buy, qty, price, t, 1.0, market::PaperFlag::Paper);
    }
    FillRow& sell(const QString& sym, double qty, double price, Millis t) {
        return exec("ib", "DU1", sym, market::Side::Sell, qty, price, t, 1.0, market::PaperFlag::Paper);
    }
    // A shown window with one chart of AAPL in front.
    ui::ChartWindow* start() {
        win->resize(1400, 900);
        win->restore_workspace("none");
        REQUIRE(win->chart_windows().size() == 1);
        auto* w = win->chart_windows()[0];
        w->set_instrument(aapl);
        win->show();
        spin(50);
        return w;
    }
    int chart_demand(const Instrument& in) const { return hub.demand_priority("trade", QString::number(in.id)); }
    QStackedWidget* stack() const { return win->findChild<QStackedWidget*>("views"); }
};

}  // namespace

TEST_CASE("the Charts and Trade history switch shows one view at a time, from the toolbar, the View menu and the shortcuts",
          "[trades][ui]") {
    UiRig r;
    r.start();
    auto* charts = r.win->charts_action();
    auto* history = r.win->history_action();
    REQUIRE(charts);
    REQUIRE(history);
    CHECK(charts->shortcut() == QKeySequence("Ctrl+1"));
    CHECK(history->shortcut() == QKeySequence("Ctrl+2"));
    CHECK(charts->isCheckable());
    CHECK(charts->actionGroup() == history->actionGroup());
    CHECK(charts->actionGroup()->isExclusive());
    // At the start of the Workspace toolbar.
    auto* tb = r.win->findChild<QToolBar*>("workspace-toolbar");
    REQUIRE(tb);
    REQUIRE(tb->actions().size() >= 2);
    CHECK(tb->actions()[0] == charts);
    CHECK(tb->actions()[1] == history);
    // At the top of the View menu.
    QMenu* view_menu = nullptr;
    for (auto* a : r.win->menuBar()->actions())
        if (a->text() == "&View") view_menu = a->menu();
    REQUIRE(view_menu);
    CHECK(view_menu->actions()[0] == charts);
    CHECK(view_menu->actions()[1] == history);
    // One view at a time.
    CHECK(r.win->view() == View::Charts);
    CHECK(r.stack()->currentWidget() == r.win->workspace());
    CHECK(r.win->workspace()->isVisible());
    CHECK_FALSE(r.win->trade_history()->isVisible());
    history->trigger();
    CHECK(r.win->view() == View::TradeHistory);
    CHECK(history->isChecked());
    CHECK_FALSE(charts->isChecked());
    CHECK(r.win->trade_history()->isVisible());
    CHECK_FALSE(r.win->workspace()->isVisible());
    // The status bar and the menus stay.
    CHECK(r.win->statusBar()->isVisible());
    CHECK(r.win->menuBar()->isVisible());
    charts->trigger();
    CHECK(r.win->view() == View::Charts);
    CHECK(r.win->workspace()->isVisible());
    CHECK_FALSE(r.win->trade_history()->isVisible());
    // Opening something in the dock workspace goes back to it.
    r.win->show_view(View::TradeHistory);
    r.win->apply_layout_preset("2 side by side");
    CHECK(r.win->view() == View::Charts);
}

TEST_CASE("a chart keeps its live demand while the Trade history view is shown", "[trades][ui]") {
    UiRig r;
    auto* w = r.start();
    REQUIRE(r.chart_demand(r.aapl) == hub::ChartDemand);
    const QString key = "trade " + QString::number(r.aapl.id);
    const int notices = r.demand_notices.value(key);
    r.win->show_view(View::TradeHistory);
    spin(30);
    CHECK_FALSE(w->isVisible());
    CHECK(w->shown_in_workspace());
    CHECK(r.chart_demand(r.aapl) == hub::ChartDemand);
    r.win->show_view(View::Charts);
    spin(30);
    CHECK(r.chart_demand(r.aapl) == hub::ChartDemand);
    // The subscription was kept, not dropped and taken again.
    CHECK(r.demand_notices.value(key) == notices);
    // Closing the chart's window releases it, as before.
    r.win->chart_dock(w)->toggleView(false);
    spin(30);
    CHECK(r.chart_demand(r.aapl) == hub::NoDemand);
}

TEST_CASE("a chart in a background tab still releases its live demand", "[trades][ui]") {
    UiRig r;
    auto* front = r.start();
    auto* area = r.win->chart_dock(front)->dockAreaWidget();
    REQUIRE(area);
    auto* back = r.win->new_chart_window("CHB", {}, area, false);  // a tab in the same area: now in front
    REQUIRE(back);
    back->set_instrument(r.msft);
    spin(30);
    // Show the first again: MSFT goes to the background.
    area->setCurrentDockWidget(r.win->chart_dock(front));
    spin(30);
    CHECK(r.chart_demand(r.aapl) == hub::ChartDemand);
    CHECK(r.chart_demand(r.msft) == hub::NoDemand);
    CHECK_FALSE(back->holds_live_demand());
    CHECK(front->holds_live_demand());
    r.win->show_view(View::TradeHistory);
    spin(30);
    CHECK(r.chart_demand(r.aapl) == hub::ChartDemand);
    CHECK(r.chart_demand(r.msft) == hub::NoDemand);
}

TEST_CASE("a floating chart stays on screen and keeps its demand while the Trade history view is shown", "[trades][ui]") {
    ui::MainWindow::set_floating_supported(true);
    struct Reset {
        ~Reset() { ui::MainWindow::set_floating_supported(std::nullopt); }
    } reset;
    UiRig r;
    r.start();
    auto* floating = r.win->new_chart_window("CHB");
    REQUIRE(floating);
    floating->set_instrument(r.msft);
    r.win->chart_dock(floating)->setFloating();
    spin(50);
    REQUIRE(floating->window() != r.win.get());
    REQUIRE(floating->isVisible());
    CHECK(r.chart_demand(r.msft) == hub::ChartDemand);
    r.win->show_view(View::TradeHistory);
    spin(30);
    CHECK(floating->isVisible());
    CHECK(r.chart_demand(r.msft) == hub::ChartDemand);
    CHECK(r.chart_demand(r.aapl) == hub::ChartDemand);
    r.win->show_view(View::Charts);
    spin(30);
    CHECK(floating->isVisible());
    CHECK(r.chart_demand(r.msft) == hub::ChartDemand);
}

TEST_CASE("switching views keeps the chart layout and doesn't reload a chart's series", "[trades][ui]") {
    UiRig r;
    auto* w = r.start();
    r.win->apply_layout_preset("2x2");
    spin(50);
    const auto charts = r.win->chart_windows();
    REQUIRE(charts.size() == 4);
    auto* dm = qobject_cast<ads::CDockManager*>(r.win->workspace());
    REQUIRE(dm);
    const QByteArray before = dm->saveState();
    QVector<bool> pending;
    for (auto* c : charts) pending << c->load_pending();
    r.win->show_view(View::TradeHistory);
    spin(30);
    r.win->show_view(View::Charts);
    spin(30);
    CHECK(r.win->chart_windows() == charts);
    CHECK(dm->saveState() == before);
    QVector<bool> after;
    for (auto* c : charts) after << c->load_pending();
    CHECK(after == pending);
    CHECK(w->instrument().id == r.aapl.id);
    CHECK_FALSE(w->load_pending());
}

TEST_CASE("the watchlist releases its demand while the Trade history view is shown and takes it back on return", "[trades][ui]") {
    UiRig r;
    r.start();
    auto* wl = r.win->watchlist();
    REQUIRE(wl);
    REQUIRE(wait_until([&] { return !wl->demanded().isEmpty(); }, 2000));
    const auto first = wl->model()->rows()[0]->in;
    CHECK(r.hub.demand_priority("trade", QString::number(first.id)) == hub::WatchlistDemand);
    r.win->show_view(View::TradeHistory);
    REQUIRE(wait_until([&] { return wl->demanded().isEmpty(); }, 2000));
    CHECK(r.hub.demand_priority("trade", QString::number(first.id)) == hub::NoDemand);
    r.win->show_view(View::Charts);
    REQUIRE(wait_until([&] { return !wl->demanded().isEmpty(); }, 2000));
    CHECK(r.hub.demand_priority("trade", QString::number(first.id)) == hub::WatchlistDemand);
}

TEST_CASE("the app starts on Charts, and on Trade history with --trade-history", "[trades][ui]") {
    {
        UiRig r;
        r.start();
        CHECK(r.win->view() == View::Charts);
        CHECK(r.win->charts_action()->isChecked());
        // The view isn't saved: a restore comes back on Charts.
        r.win->show_view(View::TradeHistory);
        r.win->save_workspace("views");
        r.win->restore_workspace("views");
        CHECK(r.win->view() == View::Charts);
    }
    {
        // What main.cpp does for --trade-history: restore, then switch before the window is shown.
        UiRig r;
        r.win->resize(1400, 900);
        r.win->restore_workspace("none");
        r.win->show_view(View::TradeHistory);
        r.win->show();
        spin(50);
        CHECK(r.win->view() == View::TradeHistory);
        CHECK(r.win->trade_history()->isVisible());
        CHECK(r.win->history_action()->isChecked());
    }
    {
        // Without a trade history service there is no Trade history view.
        UiRig r(false);
        r.start();
        CHECK_FALSE(r.win->history_action());
        CHECK_FALSE(r.win->trade_history());
        r.win->show_view(View::TradeHistory);
        CHECK(r.win->view() == View::Charts);
    }
}

TEST_CASE("the page holds a service lease only while its view is shown", "[trades][ui]") {
    UiRig r;
    r.start();
    CHECK(r.svc->leases() == 0);
    CHECK(r.svc->reads() == 0);  // nothing is read before the page is first shown
    r.win->show_view(View::TradeHistory);
    CHECK(r.svc->leases() == 1);
    REQUIRE(wait_until([&] { return r.svc->loaded(); }, 2000));
    CHECK(r.svc->reads() == 1);
    r.win->show_view(View::TradeHistory);  // shown again: still one lease
    CHECK(r.svc->leases() == 1);
    r.win->show_view(View::Charts);
    CHECK(r.svc->leases() == 0);
    CHECK_FALSE(r.svc->active());
    // An execution while hidden waits for the next show.
    r.buy("AAPL", 10, 200, r.ny(2026, 10, 16, 10));
    r.svc->on_executions_changed();
    spin(30);
    CHECK(r.svc->reads() == 1);
    r.win->show_view(View::TradeHistory);
    REQUIRE(wait_until([&] { return r.svc->reads() == 2; }, 2000));
    CHECK(r.svc->trades().open.size() == 1);
    // The page shows the accounts once read: live first (D2).
    auto* page = r.win->trade_history();
    REQUIRE(page->account_box()->count() == 2);
    CHECK(page->account_box()->currentData().toString() == "ib/U2");
    CHECK(page->account_box()->itemText(1).contains("PAPER"));
}

TEST_CASE("the page's state survives a save and restore", "[trades][ui]") {
    UiRig r;
    r.start();
    r.win->show_view(View::TradeHistory);
    auto* page = r.win->trade_history();
    REQUIRE(wait_until([&] { return r.svc->loaded(); }, 2000));
    // Choose: the paper account, October, SPY, options, a collapsed day table, wider calendar column.
    page->account_box()->setCurrentIndex(page->account_box()->findData("ib/DU1"));
    page->month_box()->setCurrentIndex(page->month_box()->findData(10));
    REQUIRE(page->ticker_box()->findData("SPY") >= 0);
    page->ticker_box()->setCurrentIndex(page->ticker_box()->findData("SPY"));
    page->kind_group()->button(int(trades::KindFilter::Options))->click();
    page->set_day_collapsed(true);
    auto sel = page->selection();
    CHECK(sel.broker == "ib");
    CHECK(sel.account == "DU1");
    CHECK(sel.month == 10);
    CHECK(sel.from == QDate(2026, 1, 1));
    CHECK(sel.underlying == "SPY");
    CHECK(sel.kind == trades::KindFilter::Options);
    const QJsonObject saved = page->state();
    r.win->save_workspace("th");
    // Change everything, then restore.
    page->account_box()->setCurrentIndex(page->account_box()->findData("ib/U2"));
    page->timeframe_group()->button(1)->click();
    page->kind_group()->button(int(trades::KindFilter::All))->click();
    page->set_day_collapsed(false);
    CHECK(page->month_box()->currentData().toInt() == 0);  // a new timeframe starts on Whole year
    r.win->restore_workspace("th");
    r.win->show_view(View::TradeHistory);
    spin(30);
    CHECK(page->selection() == sel);
    CHECK(page->day_collapsed());
    CHECK(page->state() == saved);
    // A saved month outside the restored timeframe restores as Whole year (today is 19 Oct 2026: no December yet).
    QJsonObject o = saved;
    o["month"] = 12;
    page->restore(o);
    CHECK(page->selection().month == 0);
    // A saved timeframe no longer offered restores as YTD.
    o["timeframe"] = "2019";
    page->restore(o);
    CHECK(page->selection().from == QDate(2026, 1, 1));
}

TEST_CASE("the page says what it is doing and when there is nothing to show", "[trades][ui]") {
    UiRig r;
    r.rows.clear();
    r.start();
    auto* page = r.win->trade_history();
    CHECK(page->message()->text() == QString::fromUtf8("Reading fills…"));
    r.win->show_view(View::TradeHistory);
    REQUIRE(wait_until([&] { return r.svc->loaded(); }, 2000));
    spin(10);
    CHECK(page->message()->text().startsWith("No fills recorded yet."));
    CHECK(page->message()->isVisible());
    // A trade in 2025 only: YTD says so.
    r.buy("AAPL", 1, 100, r.ny(2025, 3, 3, 10));
    r.sell("AAPL", 1, 101, r.ny(2025, 3, 3, 11));
    r.svc->on_executions_changed();
    REQUIRE(wait_until([&] { return !r.svc->trades().closed.isEmpty(); }, 2000));
    spin(10);
    CHECK(page->message()->text().startsWith("No closed trades in 2026 so far."));
    page->timeframe_group()->button(1)->click();  // 2025
    CHECK(page->message()->text().isEmpty());
    CHECK_FALSE(page->message()->isVisible());
    // Narrow: the chart column moves under the calendar.
    r.win->resize(900, 700);
    spin(30);
    CHECK(page->splitter()->orientation() == Qt::Vertical);
    r.win->resize(1500, 900);
    spin(30);
    CHECK(page->splitter()->orientation() == Qt::Horizontal);
}
