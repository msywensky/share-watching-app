// SPDX-License-Identifier: Apache-2.0
// The Charts / Trade history view switch and the Trade history page (docs/trade-history-plan.md, H4 onward). Offscreen
// widgets over synthetic fills.
#include "trades_rig.hpp"

#include <DockAreaWidget.h>
#include <DockManager.h>
#include <DockWidget.h>

#include <QActionGroup>
#include <QElapsedTimer>
#include <QApplication>
#include <QButtonGroup>
#include <QMenuBar>
#include <QScrollArea>
#include <QSplitter>
#include <QStackedWidget>
#include <QGridLayout>
#include <QGroupBox>
#include <QLineEdit>
#include <QStatusBar>
#include <QTableView>
#include <QTextDocument>
#include <QToolBar>

#include <cmath>

#include "alpaca/alpaca.hpp"
#include "demo/demo.hpp"
#include "ib/ib.hpp"
#include "market/registry.hpp"
#include "options/options.hpp"
#include "trades/trade_history.hpp"
#include "ui/chart_window.hpp"
#include "ui/dialogs.hpp"
#include "ui/main_window.hpp"
#include "ui/pnl_calendar.hpp"
#include "ui/pnl_charts.hpp"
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
    // A shown window with one chart of AAPL in front. `chart_trades` false hides the chart's Trades layer first, so only
    // the page leases the service (0016: a chart holds a lease while its Trades layer is shown).
    ui::ChartWindow* start(bool chart_trades = true) {
        win->resize(1400, 900);
        win->restore_workspace("none");
        REQUIRE(win->chart_windows().size() == 1);
        auto* w = win->chart_windows()[0];
        w->set_instrument(aapl);
        if (!chart_trades)
            w->change([w] {
                for (const auto& l : w->layers())
                    if (l.kind == chart::LayerKind::Trades) w->layer(l.id)->visible = false;
            });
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
    // A panel's "Open in new window" (a floating Watchlist or Portfolio) shows the new chart.
    r.win->show_view(View::TradeHistory);
    r.win->send_to_charts(0, r.msft, true);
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
#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)
    // On Linux, ADS keeps floating windows above the main window by setting WindowStaysOnTopHint when the main window's
    // activation changes, which hides them on any platform but X11 (the app's, through XWayland). The offscreen CI
    // platform isn't X11, so the windows vanish whatever the view.
    if (QGuiApplication::platformName() != "xcb") SKIP("floating windows need X11 on Linux");
#endif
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
    r.start(false);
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
    r.start(false);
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
}

// ================================================================ H5: filters, KPI cards and the day table

namespace {

// The page on its own over a service, with the broker registry's entries, and fee rates read from the user store as the
// app reads them.
struct PageRig : TradesRig {
    hub::DataHub hub;
    market::BrokerRegistry brokers;
    std::unique_ptr<TradeHistoryService> svc;
    ui::AppContext ctx;
    std::unique_ptr<ui::TradeHistoryPanel> page;

    PageRig() {
        brokers.add(swa::demo::registry_entry());
        brokers.add(swa::alpaca::registry_entry());
        brokers.add(swa::ib::registry_entry());
        ctx.hub = &hub;
        ctx.user = stores.user.get();
        ctx.calendar = &cal;
        ctx.brokers = &brokers;
    }
    trades::Env page_env() const {
        auto e = env();
        e.fee_rate = [this](const QString& b) {
            return trades::FeeRate{trades::parse_fee_rate(stores.user->setting(trades::fee_setting_key(b, false)).toString()),
                                   trades::parse_fee_rate(stores.user->setting(trades::fee_setting_key(b, true)).toString())};
        };
        return e;
    }
    // Builds the service and shows the page, then waits for the first read.
    ui::TradeHistoryPanel* show(int width = 1400) {
        svc = std::make_unique<TradeHistoryService>(std::make_unique<RowsSource>(&rows), page_env(), &hub);
        ctx.trade_history = svc.get();
        page = std::make_unique<ui::TradeHistoryPanel>(ctx);
        page->resize(width, 900);
        page->show();
        REQUIRE(wait_until([&] { return svc->loaded(); }, 3000));
        spin(10);
        return page.get();
    }
    QString text(const QString& kpi) const {
        auto* l = page->kpi(kpi);
        REQUIRE(l);
        QTextDocument d;
        d.setHtml(l->text());
        return d.toPlainText();
    }
    void choose_account(const QString& key) {
        const int i = page->account_box()->findData(key);
        REQUIRE(i >= 0);
        page->account_box()->setCurrentIndex(i);
    }
    QStringList day_column(int col) const {
        QStringList out;
        for (int i = 0; i < page->day_model()->rowCount(); ++i) out << page->day_model()->cell_text(i, col);
        return out;
    }
};

}  // namespace

TEST_CASE("the KPI cards show a selection's statistics", "[trades][ui]") {
    PageRig r;
    add_v10(r);
    r.show();
    CHECK(r.page->selection().account == "DU1");
    CHECK(r.text("net_value") == "+$852.45");
    CHECK(r.text("net_won_lost") == QString::fromUtf8("Won +$1,104.40 · Lost -$251.95"));
    CHECK(r.text("net_win_rate") == QString::fromUtf8("Win rate 60.0% (3W / 2L) · 1 scratch"));
    CHECK(r.text("net_profit_factor") == "Profit factor 4.38");
    CHECK(r.text("net_trades") == "Trades 6");
    CHECK(r.text("drawdown_value") == "-$151.95");
    CHECK(r.text("drawdown_win") == "Largest win +$587.00");
    CHECK(r.page->kpi("drawdown_win")->toolTip() == "SPY 582C 16 Oct 26, closed Thu 15 Oct 2026");
    CHECK(r.text("drawdown_loss") == "Largest loss -$151.95");
    CHECK(r.page->kpi("drawdown_loss")->toolTip().endsWith("closed Fri 16 Oct 2026"));
    // Three days with trades: +200.00, +804.40, -151.95.
    CHECK(r.text("avg_value") == "+$284.15 / day");
    CHECK(r.text("med_value") == "+$200.00 / day");
    CHECK(r.text("options_value") == "15 contracts");  // V1 10, V2 2, V6 3
    // By contracts: V2's 2 and V6's 3 were traded on their expiry day; V1's 10 closed the day before theirs.
    CHECK(r.page->kpi("options_zero_dte")->toolTip() == "By contracts: 33% (5 of 15 contracts)");
    // The values use digits of one width, larger than the page's font, and follow a change of it.
    CHECK(r.page->kpi("net_value")->font().pointSizeF() > r.page->font().pointSizeF());
    QFont f = r.page->font();
    f.setPointSizeF(f.pointSizeF() + 4);
    r.page->setFont(f);
    CHECK(r.page->kpi("net_value")->font().pointSizeF() == Catch::Approx(f.pointSizeF() * 1.7));
    CHECK(r.page->kpi("net_trades")->font().pointSizeF() == Catch::Approx(f.pointSizeF()));
}

TEST_CASE("below 1100 px the chart column moves under the calendar and the cards wrap to three columns", "[trades][ui]") {
    PageRig r;
    add_v10(r);
    auto* page = r.show(1000);
    INFO("page width " << page->width());
    REQUIRE(page->width() < ui::TradeHistoryPanel::kNarrowWidth);
    auto* grid = qobject_cast<QGridLayout*>(page->kpi_row()->layout());
    REQUIRE(grid);
    auto row_of = [&](int card) {
        int row = -1, col = -1, rs = 0, cs = 0;
        grid->getItemPosition(card, &row, &col, &rs, &cs);
        return row;
    };
    CHECK(page->splitter()->orientation() == Qt::Vertical);
    CHECK(row_of(3) == 1);  // the fourth card starts the second row
    // The filters wrap rather than hold the page wide (and, through the main window's stack, the Charts view: a stack's
    // minimum size is its largest page's, shown or not).
    INFO("minimum width " << page->minimumSizeHint().width());
    CHECK(page->minimumSizeHint().width() < 600);
    const int one_row = page->filter_bar()->height();
    page->resize(600, 900);
    CHECK(wait_until([&] { return page->filter_bar()->height() > one_row; }, 2000));
    page->resize(1500, 900);
    CHECK(wait_until([&] { return page->splitter()->orientation() == Qt::Horizontal; }, 2000));
    CHECK(row_of(4) == 0);
}

TEST_CASE("the Fees card says pending while IB's commissions haven't arrived, and one contract is singular", "[trades][ui]") {
    PageRig r;
    r.exec("ib", "DU1", kV2, market::Side::Sell, 1, 1.50, r.ny(2026, 10, 15, 10, 18), std::nullopt, market::PaperFlag::Paper);
    r.exec("ib", "DU1", kV2, market::Side::Buy, 1, 0.40, r.ny(2026, 10, 15, 10, 30), std::nullopt, market::PaperFlag::Paper);
    r.show();
    r.choose_account("ib/DU1");
    CHECK(r.text("net_fees") == "Fees pending");
    CHECK(r.text("options_value") == "1 contract");
}

TEST_CASE("the account box lists each account with its PAPER or LIVE badge, and has no All entry", "[trades][ui]") {
    PageRig r;
    r.buy("AAPL", 1, 100, r.ny(2026, 10, 14, 10));
    r.sell("AAPL", 1, 101, r.ny(2026, 10, 14, 11));
    r.exec("ib", "U2", "TSLA", market::Side::Buy, 1, 100, r.ny(2026, 10, 14, 10), 1.0, market::PaperFlag::Live);
    r.exec("alpaca", "PA1", "MSFT", market::Side::Buy, 1, 100, r.ny(2026, 10, 14, 10), std::nullopt, market::PaperFlag::Paper);
    r.show();
    auto* box = r.page->account_box();
    REQUIRE(box->count() == 3);
    QStringList texts;
    for (int i = 0; i < box->count(); ++i) {
        texts << box->itemText(i);
        CHECK_FALSE(box->itemText(i).startsWith("All"));
        CHECK_FALSE(box->itemText(i).contains("DU1"));  // masked
        CHECK_FALSE(box->itemText(i).contains("PA1"));
    }
    CHECK(texts.filter("PAPER").size() == 2);
    CHECK(texts.filter("LIVE").size() == 1);
    // More than one broker: each entry names its broker.
    CHECK(texts.filter("Alpaca").size() == 1);
    CHECK(texts.filter("Interactive Brokers").size() == 2);
}

TEST_CASE("the year buttons read YTD, 2025, 2024 in 2026", "[trades][ui]") {
    PageRig r;
    r.show();
    const auto buttons = r.page->timeframe_group()->buttons();
    QStringList labels;
    for (int i = 0; i < 3; ++i) labels << r.page->timeframe_group()->button(i)->text();
    CHECK(labels == QStringList{"YTD", "2025", "2024"});
    CHECK(buttons.size() == 3);
    CHECK(r.page->timeframe_group()->checkedId() == 0);
    CHECK(r.page->selection().from == QDate(2026, 1, 1));
    // After New Year's Day the buttons move on.
    r.now = r.ny(2027, 1, 4, 12);
    r.svc->on_clock();
    spin(10);
    CHECK(r.page->timeframe_group()->button(0)->text() == "YTD");
    CHECK(r.page->timeframe_group()->button(1)->text() == "2026");
    CHECK(r.page->timeframe_group()->button(2)->text() == "2025");
}

TEST_CASE("changing the timeframe, month, account, ticker or kind changes the cards", "[trades][ui]") {
    PageRig r;
    add_v10(r);
    r.buy("NVDA", 10, 100.00, r.ny(2026, 9, 30, 10, 0));
    r.sell("NVDA", 10, 105.00, r.ny(2026, 9, 30, 11, 0));  // +50.00 in September
    r.buy("AAPL", 10, 100.00, r.ny(2025, 6, 2, 10, 0));
    r.sell("AAPL", 10, 90.00, r.ny(2025, 6, 2, 11, 0));  // -100.00 in 2025
    r.exec("ib", "U2", "TSLA", market::Side::Buy, 1, 100, r.ny(2026, 10, 14, 10), 0.0, market::PaperFlag::Live);
    r.exec("ib", "U2", "TSLA", market::Side::Sell, 1, 120, r.ny(2026, 10, 14, 11), 0.0, market::PaperFlag::Live);
    r.show();
    CHECK(r.page->selection().account == "U2");  // live first (D2)
    CHECK(r.text("net_value") == "+$20.00");
    r.choose_account("ib/DU1");
    int changes = 0;
    QObject::connect(r.page.get(), &ui::TradeHistoryPanel::selection_changed, [&] { ++changes; });
    CHECK(r.text("net_value") == "+$902.45");
    r.page->month_box()->setCurrentIndex(r.page->month_box()->findData(10));
    CHECK(r.text("net_value") == "+$852.45");
    r.page->month_box()->setCurrentIndex(r.page->month_box()->findData(9));
    CHECK(r.text("net_value") == "+$50.00");
    r.page->month_box()->setCurrentIndex(0);
    r.page->ticker_box()->setCurrentIndex(r.page->ticker_box()->findData("SPY"));
    CHECK(r.text("net_value") == "+$587.00");
    CHECK(r.text("net_trades") == "Trades 1");
    r.page->ticker_box()->setCurrentIndex(0);
    r.page->kind_group()->button(int(trades::KindFilter::Stocks))->click();
    CHECK(r.text("net_value") == "+$250.00");  // AAPL +300, TSLA -100, QQQ 0, NVDA +50
    r.page->kind_group()->button(int(trades::KindFilter::All))->click();
    r.page->timeframe_group()->button(1)->click();  // 2025
    CHECK(r.text("net_value") == "-$100.00");
    r.page->timeframe_group()->button(0)->click();
    r.choose_account("ib/U2");
    CHECK(r.text("net_value") == "+$20.00");
    CHECK(changes == 10);
}

TEST_CASE("the month box starts on Whole year, and changing the timeframe sets it back", "[trades][ui]") {
    PageRig r;
    add_v10(r);
    r.show();
    auto* m = r.page->month_box();
    CHECK(m->currentData().toInt() == 0);
    CHECK(m->currentText() == "Whole year");
    // YTD on 19 Oct 2026: January to October only.
    CHECK(m->count() == 11);
    CHECK(m->itemText(m->count() - 1).startsWith("Oct"));
    m->setCurrentIndex(m->findData(10));
    CHECK(r.page->selection().month == 10);
    r.page->timeframe_group()->button(1)->click();
    CHECK(m->currentData().toInt() == 0);
    CHECK(m->count() == 13);  // 2025: every month
    // The calendar's month: the chosen month, else the latest with trades.
    r.page->timeframe_group()->button(0)->click();
    CHECK(r.page->calendar_month() == QPair<int, int>(2026, 10));
    m->setCurrentIndex(m->findData(3));
    CHECK(r.page->calendar_month() == QPair<int, int>(2026, 3));
}

TEST_CASE("with the kind filter on Stocks the option figures say No option trades, and Trades and Fees follow the filter",
          "[trades][ui]") {
    PageRig r;
    add_v10(r);
    r.show();
    CHECK(r.text("net_trades") == "Trades 6");
    CHECK(r.text("net_fees") == "Fees $17.55");  // V1 13.00 + V2 2.60 + V6 1.95
    r.page->kind_group()->button(int(trades::KindFilter::Stocks))->click();
    CHECK(r.text("options_value") == "No option trades");
    CHECK(r.text("options_zero_dte").isEmpty());
    CHECK(r.text("net_trades") == "Trades 3");
    CHECK(r.text("net_fees") == "Fees $0.00");
    r.page->kind_group()->button(int(trades::KindFilter::Options))->click();
    CHECK(r.text("net_trades") == "Trades 3");
    CHECK(r.text("options_value") != "No option trades");
}

TEST_CASE("the day table lists a day's trades under its title, with the open date of a trade opened on an earlier day",
          "[trades][ui]") {
    PageRig r;
    add_v10(r);
    r.buy("MSFT", 10, 400.00, r.ny(2026, 10, 13, 15, 0));
    r.sell("MSFT", 10, 401.00, r.ny(2026, 10, 15, 10, 0));  // opened on Tuesday, closed on Thursday: +10.00
    r.show();
    // The default day: the latest with trades in the calendar's month (Friday 16 Oct: V6 expired).
    CHECK(r.page->day() == QDate(2026, 10, 16));
    CHECK(r.page->day_header()->text() == QString::fromUtf8("Trades for Friday, Oct 16, 2026 (1 trade · -$151.95)"));
    CHECK(r.day_column(ui::DayTradesModel::Contract).value(0).contains("Expired"));
    r.page->show_day(QDate(2026, 10, 15));
    CHECK(r.page->day_header()->text() == QString::fromUtf8("Trades for Thursday, Oct 15, 2026 (4 trades · +$814.40)"));
    CHECK(r.page->day_model()->rowCount() == 4);
    QStringList headers;
    for (int c = 0; c < r.page->day_model()->columnCount(); ++c)
        headers << r.page->day_model()->headerData(c, Qt::Horizontal, Qt::DisplayRole).toString();
    CHECK(headers == QStringList{"Time", "Contract", "Side", "Qty", "Entry / Exit", "Hold", "Fees", "Net P&L"});
    const auto times = r.day_column(ui::DayTradesModel::Time);
    CHECK(times.contains("13 Oct 15:00"));  // opened on an earlier day: its date shows
    CHECK(times.contains("09:30"));
    const auto nets = r.day_column(ui::DayTradesModel::Net);
    CHECK(nets.contains("+$587.00"));
    CHECK(nets.contains("$0.00"));
    // A day without trades says so; a chosen day is kept while the data changes.
    r.page->show_day(QDate(2026, 10, 12));
    CHECK(r.page->day_header()->text() == "Trades for Monday, Oct 12, 2026 (no trades)");
    CHECK(r.page->day_model()->rowCount() == 0);
    r.buy("AAPL", 1, 1, r.ny(2026, 10, 19, 10));
    r.svc->on_executions_changed();
    REQUIRE(wait_until([&] { return r.svc->row_count() == int(r.rows.size()); }, 2000));
    spin(10);
    CHECK(r.page->day() == QDate(2026, 10, 12));
    // The week: Monday to Friday.
    r.page->show_week(QDate(2026, 10, 12));
    CHECK(r.page->showing_week());
    CHECK(r.page->day_header()->text() == QString::fromUtf8("Trades for the week of Oct 12, 2026 (7 trades · +$862.45)"));
    // Collapsing hides the table and keeps the title.
    r.page->set_day_collapsed(true);
    CHECK_FALSE(r.page->day_view()->isVisibleTo(r.page.get()));
    CHECK(r.page->day_header()->isVisibleTo(r.page.get()));
}

TEST_CASE("with no fills the page explains what it shows", "[trades][ui]") {
    PageRig r;
    r.show();
    CHECK(r.page->message()->isVisible());
    CHECK(r.page->message()->text().startsWith("No fills recorded yet."));
    CHECK(r.page->message()->text().contains("fills this app recorded"));
    CHECK_FALSE(r.page->completeness_badge()->isVisible());
}

TEST_CASE("the fee estimate fields save their rates, and the page re-prices Alpaca trades", "[trades][ui]") {
    PageRig r;
    r.exec("alpaca", "PA1", kV2, market::Side::Sell, 2, 1.50, r.ny(2026, 10, 15, 10, 18), std::nullopt, market::PaperFlag::Paper);
    r.exec("alpaca", "PA1", kV2, market::Side::Buy, 2, 0.40, r.ny(2026, 10, 15, 10, 30), std::nullopt, market::PaperFlag::Paper);
    r.show();
    CHECK(r.text("net_value") == "+$220.00");
    CHECK(r.text("net_fees") == QString::fromUtf8("Fees — (not reported)"));
    {
        ui::TradingPage settings(r.ctx);  // no order service: the fee estimates still show and save
        // Alpaca doesn't report commissions; IB and the demo do.
        REQUIRE(settings.fee_per_contract("alpaca"));
        CHECK_FALSE(settings.fee_per_contract("ib"));
        CHECK_FALSE(settings.fee_per_contract("demo"));
        CHECK(settings.findChild<QGroupBox*>("fee_estimates")->title() ==
              "Fee estimates (trade history only; orders don't use them)");
        settings.fee_per_contract("alpaca")->setText("0.65");
        settings.fee_per_share("alpaca")->setText("-1");  // refused: the field goes back to what is stored
        settings.save();
        CHECK(r.stores.user->setting("trade_history_fee_per_contract.alpaca").toString() == "0.65");
        CHECK(r.stores.user->setting("trade_history_fee_per_share.alpaca").toString().isEmpty());
        CHECK(settings.fee_per_share("alpaca")->text().isEmpty());
    }
    r.svc->reload_settings();  // what closing Settings does
    spin(10);
    CHECK(r.text("net_value") == "+$217.40");
    CHECK(r.text("net_fees") == QString::fromUtf8("Fees ≈$2.60 (estimated)"));
    r.page->show_day(QDate(2026, 10, 15));
    CHECK(r.day_column(ui::DayTradesModel::Fees) == QStringList{QString::fromUtf8("≈2.60")});
    // Emptying the field removes the rate.
    {
        ui::TradingPage settings(r.ctx);
        CHECK(settings.fee_per_contract("alpaca")->text() == "0.65");
        settings.fee_per_contract("alpaca")->clear();
        settings.save();
    }
    r.svc->reload_settings();
    spin(10);
    CHECK(r.text("net_value") == "+$220.00");
}

TEST_CASE("the Fees column shows ≈ for an estimate, pending for a missing IB commission, and — with no rate", "[trades][ui]") {
    PageRig r;
    add_v2(r, "DU1", "ib", 1.30, std::nullopt);  // the closing fill's commission hasn't arrived
    r.exec("alpaca", "PA1", "AAPL", market::Side::Buy, 10, 100, r.ny(2026, 10, 15, 11), std::nullopt, market::PaperFlag::Paper);
    r.exec("alpaca", "PA1", "AAPL", market::Side::Sell, 10, 101, r.ny(2026, 10, 15, 12), std::nullopt, market::PaperFlag::Paper);
    r.show();
    r.choose_account("ib/DU1");
    r.page->show_day(QDate(2026, 10, 15));
    CHECK(r.day_column(ui::DayTradesModel::Fees) == QStringList{"pending"});
    CHECK(r.page->day_model()->tool_tip(0, ui::DayTradesModel::Fees).contains("hasn't reported"));
    CHECK(r.text("net_fees").contains("some not reported or pending"));
    r.choose_account("alpaca/PA1");
    r.page->show_day(QDate(2026, 10, 15));
    CHECK(r.day_column(ui::DayTradesModel::Fees) == QStringList{QString::fromUtf8("—")});
    CHECK(r.page->day_model()->tool_tip(0, ui::DayTradesModel::Fees).contains("no fee rate"));
    r.stores.user->set_setting(trades::fee_setting_key("alpaca", true), "0.005");
    r.svc->reload_settings();
    spin(10);
    r.page->show_day(QDate(2026, 10, 15));
    CHECK(r.day_column(ui::DayTradesModel::Fees) == QStringList{QString::fromUtf8("≈0.10")});
    CHECK(r.day_column(ui::DayTradesModel::Net) == QStringList{"+$9.90"});
    // The muted colour marks the fees that aren't the broker's own.
    const auto fg = r.page->day_model()->data(r.page->day_model()->index(0, ui::DayTradesModel::Fees), Qt::ForegroundRole);
    CHECK(fg.isValid());
}

// ================================================================ H6: the P&L calendar

namespace {

// The calendar's cell for a day, and its fields.
struct CalCell {
    QModelIndex idx;
    QDate date() const { return idx.data(ui::PnlCalendarModel::DateRole).toDate(); }
    bool in_month() const { return idx.data(ui::PnlCalendarModel::InMonthRole).toBool(); }
    double net() const { return idx.data(ui::PnlCalendarModel::NetRole).toDouble(); }
    int trades() const { return idx.data(ui::PnlCalendarModel::TradesRole).toInt(); }
    QString text() const { return idx.data(Qt::DisplayRole).toString(); }
};

CalCell cell(ui::PnlCalendar* c, int row, int col) { return {c->model()->index(row, col)}; }

ui::PnlCalendar* calendar(PageRig& r) {
    auto* c = r.page->calendar();
    REQUIRE(c);
    return c;
}

}  // namespace

TEST_CASE("the calendar has MON to FRI and WEEKLY TOTAL, and no weekend", "[trades][ui]") {
    PageRig r;
    add_v10(r);
    r.show();
    auto* c = calendar(r);
    QStringList headers;
    for (int i = 0; i < c->model()->columnCount(); ++i) headers << c->model()->headerData(i, Qt::Horizontal, Qt::DisplayRole).toString();
    CHECK(headers == QStringList{"MON", "TUE", "WED", "THU", "FRI", "WEEKLY TOTAL"});
    for (int row = 0; row < c->model()->rowCount(); ++row)
        for (int col = 0; col < 5; ++col) {
            const QDate d = cell(c, row, col).date();
            CHECK(d.dayOfWeek() == col + 1);
        }
}

TEST_CASE("October 2026 starts in Thursday's column and ends on Friday the 30th", "[trades][ui]") {
    PageRig r;
    add_v10(r);
    r.show();
    auto* c = calendar(r);
    REQUIRE(r.page->calendar_month() == QPair<int, int>(2026, 10));
    CHECK(c->title()->text() == QString::fromUtf8("P&L calendar — October 2026"));
    REQUIRE(c->model()->rowCount() == 5);
    CHECK(cell(c, 0, 0).date() == QDate(2026, 9, 28));
    CHECK_FALSE(cell(c, 0, 2).in_month());
    CHECK(cell(c, 0, 2).text().isEmpty());
    CHECK(cell(c, 0, 3).date() == QDate(2026, 10, 1));
    CHECK(cell(c, 0, 3).in_month());
    CHECK(cell(c, 4, 4).date() == QDate(2026, 10, 30));
    for (int row = 0; row < 5; ++row) CHECK(cell(c, row, 0).date() == QDate(2026, 9, 28).addDays(7 * row));
    // The other layouts in the appendix, straight from the engine's grid.
    const auto aug = r.svc->month_grid(r.page->selection(), 2026, 8);
    REQUIRE(aug.rows.size() == 5);
    CHECK(aug.rows[0].monday == QDate(2026, 8, 3));
    CHECK(r.svc->month_grid(r.page->selection(), 2027, 2).rows.size() == 4);
}

TEST_CASE("a day cell shows its net and trade count, tinted by sign", "[trades][ui]") {
    PageRig r;
    add_v10(r);
    r.show();
    auto* c = calendar(r);
    const auto win = CalCell{c->model()->index_of(QDate(2026, 10, 14))};
    const auto loss = CalCell{c->model()->index_of(QDate(2026, 10, 16))};
    const auto none = CalCell{c->model()->index_of(QDate(2026, 10, 13))};
    CHECK(win.text() == "14\n+$200.00\n2 trades");
    CHECK(loss.text() == "16\n-$151.95\n1 trade");
    CHECK(none.text() == "13");
    const auto& st = c->model()->style();
    CHECK(win.idx.data(Qt::BackgroundRole).value<QColor>() == st.tint(200.00));
    CHECK(loss.idx.data(Qt::BackgroundRole).value<QColor>() == st.tint(-151.95));
    CHECK_FALSE(none.idx.data(Qt::BackgroundRole).isValid());
    // The weekly total: the week's in-month days.
    CHECK(cell(c, 2, ui::PnlCalendarModel::kWeekColumn).text() == "+$852.45");  // 200.00 + 804.40 - 151.95
    CHECK(cell(c, 2, ui::PnlCalendarModel::kWeekColumn).trades() == 6);
    CHECK(win.idx.data(Qt::AccessibleTextRole).toString() == "Wednesday, October 14: +$200.00, 2 trades");
}

TEST_CASE("the summary line counts green and red days and their ratio", "[trades][ui]") {
    PageRig r;
    add_v10(r);
    r.show();
    auto* c = calendar(r);
    // 14 Oct +200.00 and 15 Oct +804.40 are green, 16 Oct -151.95 red.
    CHECK(ui::PnlCalendar::summary_text(c->model()->grid()) ==
          "October 2026 summary: Net P&L +$852.45 | 2 green days / 1 red day | Win ratio 66.7%");
    CHECK(c->summary()->accessibleName() == ui::PnlCalendar::summary_text(c->model()->grid()));
    // A month without trades: no ratio.
    r.page->month_box()->setCurrentIndex(r.page->month_box()->findData(3));
    CHECK(ui::PnlCalendar::summary_text(c->model()->grid()) ==
          QString::fromUtf8("March 2026 summary: Net P&L $0.00 | 0 green days / 0 red days | Win ratio —"));
}

TEST_CASE("with Whole year, Prev and Next move only the calendar; with a month chosen they change the month box", "[trades][ui]") {
    PageRig r;
    add_v10(r);
    r.show();
    auto* c = calendar(r);
    int changes = 0;
    QObject::connect(r.page.get(), &ui::TradeHistoryPanel::selection_changed, [&] { ++changes; });
    REQUIRE(r.page->month_box()->currentData().toInt() == 0);
    CHECK(r.page->calendar_month() == QPair<int, int>(2026, 10));
    c->prev_button()->click();
    CHECK(r.page->calendar_month() == QPair<int, int>(2026, 9));
    CHECK(r.page->month_box()->currentData().toInt() == 0);  // still Whole year
    CHECK(changes == 0);                                     // the cards keep the whole year
    CHECK(r.text("net_value") == "+$852.45");
    c->next_button()->click();
    CHECK(r.page->calendar_month() == QPair<int, int>(2026, 10));
    // With a month chosen, Prev changes the month box, and so the whole page.
    r.page->month_box()->setCurrentIndex(r.page->month_box()->findData(10));
    changes = 0;
    c->prev_button()->click();
    CHECK(r.page->month_box()->currentData().toInt() == 9);
    CHECK(r.page->calendar_month() == QPair<int, int>(2026, 9));
    CHECK(changes == 1);
    CHECK(r.text("net_value") == "$0.00");
    // A month without trades keeps the page, so Next is still there to go back.
    CHECK(c->isVisible());
    CHECK_FALSE(r.page->message()->isVisible());
    CHECK(r.page->day_header()->text() == "Trades");
    c->next_button()->click();
    CHECK(r.page->month_box()->currentData().toInt() == 10);
}

TEST_CASE("Prev and Next stop at January and at the timeframe's last month", "[trades][ui]") {
    PageRig r;
    add_v10(r);
    r.buy("AAPL", 10, 100, r.ny(2025, 3, 10, 10));
    r.sell("AAPL", 10, 101, r.ny(2025, 3, 10, 11));  // 2025's calendar starts on March
    r.show();
    auto* c = calendar(r);
    // YTD on 19 Oct 2026: October is the last month.
    CHECK(r.page->calendar_month() == QPair<int, int>(2026, 10));
    CHECK_FALSE(c->next_button()->isEnabled());
    CHECK(c->prev_button()->isEnabled());
    for (int i = 0; i < 12; ++i) c->prev_button()->click();
    CHECK(r.page->calendar_month() == QPair<int, int>(2026, 1));
    CHECK_FALSE(c->prev_button()->isEnabled());
    CHECK(c->next_button()->isEnabled());
    // 2025: December is its last month.
    r.page->timeframe_group()->button(1)->click();
    CHECK(r.page->calendar_month() == QPair<int, int>(2025, 3));
    for (int i = 0; i < 12; ++i) c->next_button()->click();
    CHECK(r.page->calendar_month() == QPair<int, int>(2025, 12));
    CHECK_FALSE(c->next_button()->isEnabled());
}

TEST_CASE("clicking a day selects it and lists its trades", "[trades][ui]") {
    PageRig r;
    add_v10(r);
    r.show();
    auto* c = calendar(r);
    // The latest day with trades starts selected.
    CHECK(c->model()->index_of(QDate(2026, 10, 16)).data(ui::PnlCalendarModel::SelectedRole).toBool());
    c->view()->clicked(c->model()->index_of(QDate(2026, 10, 15)));
    CHECK(r.page->day() == QDate(2026, 10, 15));
    CHECK(r.page->day_model()->rowCount() == 3);
    CHECK(c->model()->index_of(QDate(2026, 10, 15)).data(ui::PnlCalendarModel::SelectedRole).toBool());
    CHECK_FALSE(c->model()->index_of(QDate(2026, 10, 16)).data(ui::PnlCalendarModel::SelectedRole).toBool());
    // A weekly total lists its week.
    c->view()->clicked(c->model()->index(2, ui::PnlCalendarModel::kWeekColumn));
    CHECK(r.page->showing_week());
    CHECK(r.page->day() == QDate(2026, 10, 12));
    CHECK(r.page->day_model()->rowCount() == 6);
    CHECK(c->model()->index(2, ui::PnlCalendarModel::kWeekColumn).data(ui::PnlCalendarModel::SelectedRole).toBool());
    // A day outside the month does nothing; Return or Space on the current cell does what a click does.
    c->view()->clicked(cell(c, 0, 0).idx);
    CHECK(r.page->showing_week());
    auto press = [&](int key) {
        QKeyEvent ev(QEvent::KeyPress, key, Qt::NoModifier);
        QCoreApplication::sendEvent(c->view(), &ev);
    };
    c->view()->setCurrentIndex(c->model()->index_of(QDate(2026, 10, 14)));
    press(Qt::Key_Return);
    CHECK(r.page->day() == QDate(2026, 10, 14));
    CHECK_FALSE(r.page->showing_week());
    c->view()->setCurrentIndex(c->model()->index_of(QDate(2026, 10, 15)));
    press(Qt::Key_Space);
    CHECK(r.page->day() == QDate(2026, 10, 15));
}

TEST_CASE("Thanksgiving shows as a holiday", "[trades][ui]") {
    PageRig r;
    r.now = r.ny(2026, 12, 2, 12, 0);
    r.buy("AAPL", 10, 100, r.ny(2026, 11, 25, 10));
    r.sell("AAPL", 10, 101, r.ny(2026, 11, 25, 11));
    r.show();
    auto* c = calendar(r);
    r.page->month_box()->setCurrentIndex(r.page->month_box()->findData(11));
    const auto day = CalCell{c->model()->index_of(QDate(2026, 11, 26))};
    REQUIRE(day.idx.isValid());
    CHECK(day.text() == "26\nHoliday");
    CHECK(day.idx.data(ui::PnlCalendarModel::HolidayRole).toString().contains("Thanksgiving"));
    CHECK(day.idx.data(Qt::ToolTipRole).toString().contains("Thanksgiving"));
}

TEST_CASE("a weekly total that starts in the previous month lists only its days in the month", "[trades][ui]") {
    PageRig r;
    r.buy("AAPL", 10, 100, r.ny(2026, 9, 30, 10));
    r.sell("AAPL", 10, 101, r.ny(2026, 9, 30, 11));  // Wednesday 30 Sep: +10.00
    r.buy("MSFT", 10, 400, r.ny(2026, 10, 1, 10));
    r.sell("MSFT", 10, 402, r.ny(2026, 10, 1, 11));  // Thursday 1 Oct: +20.00
    r.show();
    auto* c = calendar(r);
    r.page->month_box()->setCurrentIndex(r.page->month_box()->findData(10));
    const auto week = c->model()->index(0, ui::PnlCalendarModel::kWeekColumn);
    CHECK(week.data(ui::PnlCalendarModel::DateRole).toDate() == QDate(2026, 9, 28));
    CHECK(week.data(Qt::DisplayRole).toString() == "+$20.00");
    c->view()->clicked(week);
    CHECK(r.page->showing_week());
    CHECK(r.page->day_model()->rowCount() == 1);
    CHECK(r.page->day_header()->text() == QString::fromUtf8("Trades for Oct 1 – Oct 2, 2026 (1 trade · +$20.00)"));
    CHECK(r.day_column(ui::DayTradesModel::Time) == QStringList{"Thu 10:00"});
    CHECK(week.data(ui::PnlCalendarModel::SelectedRole).toBool());
    CHECK(c->model()->index(0, 0).data(Qt::AccessibleTextRole).toString().isEmpty());  // 28 Sep: outside the month
    // May 2026 starts on a Friday: its first week is one day, titled as a day.
    r.buy("AAPL", 10, 100, r.ny(2026, 5, 1, 10));
    r.sell("AAPL", 10, 102, r.ny(2026, 5, 1, 11));
    r.svc->on_executions_changed();
    REQUIRE(wait_until([&] { return r.svc->row_count() == int(r.rows.size()); }, 2000));
    r.page->month_box()->setCurrentIndex(r.page->month_box()->findData(5));
    c->view()->clicked(c->model()->index(0, ui::PnlCalendarModel::kWeekColumn));
    CHECK(r.page->day_header()->text() == QString::fromUtf8("Trades for Friday, May 1, 2026 (1 trade · +$20.00)"));
    // A week without trades says so once.
    CHECK(c->model()->index(1, ui::PnlCalendarModel::kWeekColumn).data(Qt::AccessibleTextRole).toString() == "Week of May 4: no trades");
}

// ================================================================ H7: the charts

TEST_CASE("nice ticks cover the range and include zero", "[trades][ui]") {
    const auto a = ui::nice_axis(0, 42850);
    CHECK(a.ticks == QVector<double>{0, 10000, 20000, 30000, 40000, 50000});
    const auto b = ui::nice_axis(-3000, 8000);
    CHECK(b.ticks == QVector<double>{-5000, 0, 5000, 10000});
    for (const auto& axis : {a, b, ui::nice_axis(-151.95, 1004.40), ui::nice_axis(-80, -20), ui::nice_axis(0, 0)}) {
        REQUIRE(axis.ticks.size() >= 2);
        CHECK(axis.ticks.contains(0.0));
        CHECK(axis.ticks.front() == axis.lo);
        CHECK(axis.ticks.back() == axis.hi);
        // 1, 2 or 5 times a power of ten.
        const double mag = std::pow(10.0, std::floor(std::log10(axis.step)));
        const double n = std::round(axis.step / mag);
        CHECK((n == 1 || n == 2 || n == 5));
    }
    CHECK(ui::nice_axis(-80, -20).hi == 0);  // a range below zero still reaches it
    CHECK(ui::nice_axis(-151.95, 1004.40).lo <= -151.95);
}

TEST_CASE("money axis labels are compact", "[trades][ui]") {
    CHECK(fmt::money_short(10000) == "+$10K");
    CHECK(fmt::money_short(-2500) == "-$2.5K");
    CHECK(fmt::money_short(0) == "$0");
    CHECK(fmt::money_short(26400) == "+$26.4K");
    CHECK(fmt::money_short(264000) == "+$264K");
    CHECK(fmt::money_short(-1200000) == "-$1.2M");
    CHECK(fmt::money_short(850) == "+$850");
    CHECK(fmt::money_short(-1.65) == "-$1.65");  // cents below $10
    CHECK(fmt::money_short(2) == "+$2");
    // A range of cents: money axes step by $1 at least, so no two ticks read the same.
    for (const auto& axis : {ui::nice_axis(0, 1.4, 5, 1.0), ui::nice_axis(-1.65, 0, 5, 1.0), ui::nice_axis(0, 0.3, 5, 1.0)}) {
        QStringList labels;
        for (double t : axis.ticks) labels << fmt::money_short(t);
        CHECK(labels.removeDuplicates() == 0);
    }
    CHECK(ui::nice_axis(-1.65, 0, 5, 1.0).ticks == QVector<double>{-2, -1, 0});
}

TEST_CASE("the curve's points are the service's cumulative series", "[trades][ui]") {
    PageRig r;
    add_v10(r);
    r.show();
    auto* c = r.page->curve_chart();
    REQUIRE(c);
    const auto expected = r.svc->results(r.page->selection()).curve;
    REQUIRE(c->series().size() == 3);
    REQUIRE(expected.size() == 3);
    for (int i = 0; i < 3; ++i) {
        CHECK(c->series()[i].date == expected[i].date);
        CHECK(c->series()[i].total == Catch::Approx(expected[i].total));
    }
    CHECK(c->series().back().total == Catch::Approx(852.45));  // the selection's net
    // Geometry: left to right in date order; a higher total is higher up; the line starts at 0.
    const auto pts = c->points();
    REQUIRE(pts.size() == 3);
    CHECK(pts[0].x() < pts[1].x());
    CHECK(pts[1].x() < pts[2].x());
    CHECK(pts[1].y() < pts[2].y());  // 1,004.40 above 852.45
    CHECK(pts[2].y() < pts[0].y());  // 852.45 above 200.00
    CHECK(c->origin().y() == Catch::Approx(c->zero_y()));
    CHECK(c->origin().x() < pts[0].x());
    // A year: month ticks, January to the month of today (YTD on 19 Oct).
    CHECK(c->x_labels().front() == "Jan");
    CHECK(c->x_labels().back() == "Oct");
    CHECK(c->x_labels().size() == 10);
    // Hover: the day's net and the running total.
    const QString tip = c->tooltip_at(pts[1].toPoint());
    CHECK(tip.startsWith("Thu 15 Oct 2026"));
    CHECK(tip.contains("Day +$804.40 (3 trades)"));
    CHECK(tip.contains("Total +$1,004.40"));
    CHECK(c->accessibleDescription().contains("+$852.45"));
}

TEST_CASE("over a chosen month the curve starts at 0 and has day ticks", "[trades][ui]") {
    PageRig r;
    add_v10(r);
    r.buy("NVDA", 10, 100, r.ny(2026, 9, 10, 10));
    r.sell("NVDA", 10, 110, r.ny(2026, 9, 10, 11));  // September: +100.00
    r.show();
    auto* c = r.page->curve_chart();
    CHECK(c->series().back().total == Catch::Approx(952.45));  // the year runs on from September
    r.page->month_box()->setCurrentIndex(r.page->month_box()->findData(10));
    REQUIRE(c->series().size() == 3);
    CHECK(c->series().front().total == Catch::Approx(200.00));  // October alone, from 0 (D11)
    CHECK(c->series().back().total == Catch::Approx(852.45));
    CHECK(c->origin().y() == Catch::Approx(c->zero_y()));
    // Through today (19 Oct): the day ticks stop there.
    CHECK(c->x_labels() == QStringList{"1", "5", "10", "15"});
    r.page->timeframe_group()->button(1)->click();  // 2025: no trades
    CHECK_FALSE(c->empty_text().isEmpty());
    // A one-day range (YTD on 2 January, a month on its 1st): the point sits in the middle, not on the left edge.
    ui::CumulativeChart one;
    one.resize(400, 200);
    const QDate d(2026, 1, 2);
    one.set_data({trades::CurvePoint{d, 50, 50, 1}}, d, d, false);
    REQUIRE(one.points().size() == 1);
    CHECK(one.points()[0].x() > one.origin().x() + 50);
    CHECK(one.points()[0].x() < 400 - 50);
}

TEST_CASE("the ticker chart follows the ranking, and a loss's bar lies left of zero", "[trades][ui]") {
    PageRig r;
    add_v10(r);
    r.show();
    auto* t = r.page->ticker_chart();
    REQUIRE(t);
    // SPY +587.00, QQQ +217.40, AAPL +148.05 (+300.00 and V6's -151.95), TSLA -100.00.
    CHECK(t->labels() == QStringList{"SPY", "QQQ", "AAPL", "TSLA"});
    const auto bars = t->bars();
    REQUIRE(bars.size() == 4);
    for (int i = 0; i < 3; ++i) CHECK(bars[i].left() == Catch::Approx(t->zero_x()));
    CHECK(bars[3].right() == Catch::Approx(t->zero_x()));
    CHECK(bars[3].left() < t->zero_x());
    CHECK(bars[0].width() > bars[1].width());
    CHECK(t->detail(0) == QString::fromUtf8("100% win · 10 contracts"));
    CHECK(t->detail(3) == QString::fromUtf8("0% win · 10 shares"));
    CHECK(t->more_text().isEmpty());
    CHECK(t->selected_row() == -1);
    {  // the bars keep at least 40% of the width, even with long details (at about the page's default chart width)
        ui::TickerChart w;
        QVector<trades::TickerRow> gains;
        for (int i = 0; i < 5; ++i) {
            trades::TickerRow row;
            row.underlying = QString("T%1").arg(i);
            row.net = 17700 - i * 2500;
            row.trades = 200;
            row.wins = 140;
            row.contracts = 1200;
            row.shares = 5000;
            row.win_rate = 0.7;
            gains << row;
        }
        w.set_data(gains, {});
        w.resize(432, w.sizeHint().height());
        const auto wb = w.bars();
        REQUIRE(wb.size() == 5);
        // The bar area is at least 40% of the width; the largest bar fills 17.7K of its axis's 20K (it was 38 px).
        CHECK(wb[0].width() >= 432 * 0.4 * 17700 / 20000 - 1);
        CHECK(wb[0].left() < 432 * 0.25);  // no gutter for losses when there are none
    }
    // A chosen ticker is highlighted, not shown alone.
    r.page->ticker_box()->setCurrentIndex(r.page->ticker_box()->findData("AAPL"));
    CHECK(t->labels().size() == 4);
    CHECK(t->selected_row() == 2);
    // More than eight: "+N more", the rest in its tooltip, and a chosen one ranked below them takes the last row.
    ui::TickerChart many;
    QVector<trades::TickerRow> rows;
    for (int i = 0; i < 11; ++i) {
        trades::TickerRow row;
        row.underlying = QString("T%1").arg(i);
        row.net = 1000 - i * 150;
        row.trades = 1;
        rows << row;
    }
    many.set_data(rows, {});
    many.resize(400, many.sizeHint().height());
    CHECK(many.labels().size() == ui::TickerChart::kMaxRows);
    CHECK(many.more_text() == "+3 more");
    const auto mb = many.bars();
    const QString rest = many.tooltip_at(QPoint(10, int(mb.back().bottom() + mb.back().height())));
    CHECK(rest.contains("T8"));
    CHECK(rest.contains("T10 -$500.00"));
    many.set_data(rows, "T10");
    CHECK(many.labels().back() == "T10");
    CHECK(many.selected_row() == ui::TickerChart::kMaxRows - 1);
    CHECK(many.more_text() == "+3 more");
}

TEST_CASE("the calls vs puts chart labels each bar, and says No option trades for stocks", "[trades][ui]") {
    PageRig r;
    add_v10(r);
    r.show();
    auto* cp = r.page->calls_puts_chart();
    REQUIRE(cp);
    // Calls: V1 +587.00 and V6 -151.95; puts: V2 +217.40.
    CHECK(cp->pnl_label(0) == "+$435");
    CHECK(cp->rate_label(0) == "50% win");
    CHECK(cp->caption(0) == QString::fromUtf8("Calls · 2 trades · 13 contracts"));
    CHECK(cp->pnl_label(1) == "+$217");
    CHECK(cp->rate_label(1) == "100% win");
    CHECK(cp->caption(1) == QString::fromUtf8("Puts · 1 trade · 2 contracts"));
    // Separate scales: the bigger P&L has the longer bar; the win-rate bars run 0 to 100%.
    CHECK(cp->pnl_bar(0).width() > cp->pnl_bar(1).width());
    CHECK(cp->rate_bar(1).width() == Catch::Approx(cp->rate_bar(0).width() * 2));
    CHECK(cp->empty_text().isEmpty());
    r.page->kind_group()->button(int(trades::KindFilter::Stocks))->click();
    CHECK(cp->empty_text() == "No option trades");
    CHECK(cp->pnl_bar(0).isEmpty());
}

TEST_CASE("each chart paints at several sizes and with no data", "[trades][ui]") {
    const ui::PnlStyle st = ui::PnlStyle::from(QApplication::palette());
    ui::CumulativeChart curve;
    ui::CallsPutsChart cp;
    ui::TickerChart tickers;
    for (ui::PnlChart* c : std::initializer_list<ui::PnlChart*>{&curve, &cp, &tickers}) c->set_style(st);
    auto paint_all = [&] {
        for (QSize size : {QSize(60, 40), QSize(160, 120), QSize(360, 220), QSize(900, 420)}) {
            for (QWidget* w : std::initializer_list<QWidget*>{&curve, &cp, &tickers}) {
                w->resize(size);
                const QImage img = w->grab().toImage();
                CHECK_FALSE(img.isNull());
                CHECK(img.size() == size * img.devicePixelRatio());
            }
        }
    };
    // No data.
    curve.set_data({}, QDate(2026, 1, 1), QDate(2026, 10, 19), false);
    cp.set_data({}, true);
    tickers.set_data({}, {});
    CHECK(curve.empty_text() == "No closed trades");
    CHECK(cp.empty_text() == "No option trades");
    CHECK(tickers.empty_text() == "No closed trades");
    paint_all();
    // Data, one point and many; all losses; a range of one day.
    curve.set_data({{QDate(2026, 10, 14), -50, -50, 1}}, QDate(2026, 10, 14), QDate(2026, 10, 14), true);
    trades::CallsPuts losses;
    losses.calls.trades = losses.calls.losses = 2;
    losses.calls.net = -300;
    losses.calls.win_rate = 0;
    cp.set_data(losses, true);
    trades::TickerRow row;
    row.underlying = "AAPL";
    row.net = -42;
    row.trades = 1;
    tickers.set_data({row}, "AAPL");
    paint_all();
    QVector<trades::CurvePoint> year;
    double total = 0;
    for (QDate d(2026, 1, 2); d < QDate(2026, 10, 19); d = d.addDays(1)) {
        total += (d.day() % 3 ? 120.0 : -200.0);
        year.push_back({d, 0, total, 1});
    }
    curve.set_data(year, QDate(2026, 1, 1), QDate(2026, 10, 19), false);
    paint_all();
}

// ================================================================ H8: under load

// The plan's H8 perf run: the 5,000 messages a second load (test_perf.cpp) while the Trade history page is shown and the
// service reads and rebuilds 20,000 fills (on its worker: above 5,000 rows), with the page's filters changing. The ordered
// consumers stand for the charts' bar building: they must get every trade in order, and the GUI thread must not stall.
// Hidden: `swa_tests "[perf]"` (ctest's swa_perf runs 60 s).
TEST_CASE("the trade history page keeps the GUI thread free under the load while the service rebuilds 20,000 fills", "[.][perf]") {
    const int seconds = std::max(1, qEnvironmentVariableIntValue("SWA_PERF_SECONDS") > 0 ? qEnvironmentVariableIntValue("SWA_PERF_SECONDS") : 10);
    PageRig r;
    // 10,000 stock round trips on 20 symbols, over the year's weekdays to 16 Oct.
    const QStringList symbols = [] {
        QStringList s;
        for (int i = 0; i < 20; ++i) s << QString("S%1").arg(i, 2, 10, QChar('0'));
        return s;
    }();
    for (const auto& sym : symbols) r.master.insert(sym, {InstrumentKind::Stock, 1, {}});
    QVector<QDate> days;
    for (QDate d(2026, 1, 2); d <= QDate(2026, 10, 16); d = d.addDays(1))
        if (d.dayOfWeek() <= 5) days << d;
    for (int i = 0; i < 10000; ++i) {
        const QDate d = days[i % days.size()];
        const QString& sym = symbols[i % symbols.size()];
        // Two minutes long, five minutes apart: no two round trips of a symbol overlap (they would merge into one).
        const int minute = 9 * 60 + 35 + int((i / days.size()) % 70) * 5;
        const double px = 100 + (i % 37);
        r.buy(sym, 10, px, r.ny(d.year(), d.month(), d.day(), minute / 60, minute % 60));
        r.sell(sym, 10, px + ((i % 5) - 2) * 0.25, r.ny(d.year(), d.month(), d.day(), (minute + 2) / 60, (minute + 2) % 60));
    }
    REQUIRE(r.rows.size() == 40000);  // each fill with its commission row
    r.show();
    REQUIRE(wait_until([&] { return r.svc->trades().closed.size() == 10000; }, 10000));

    demo::LoadGenerator::Config cfg;
    cfg.first_id = 900000;
    demo::LoadGenerator gen(r.hub, cfg);
    QObject ctx;
    std::vector<hub::Subscription> subs;
    qint64 trades_seen = 0, out_of_order = 0;
    QHash<InstrumentId, Millis> last_time;
    for (int i = 0; i < cfg.symbols; ++i) {
        const InstrumentId id = cfg.first_id + i;
        subs.push_back(r.hub.subscribe(hub::TradeTopic{id}, &ctx, [&, id](const hub::TradeEvent& e) {
            ++trades_seen;
            if (e.time < last_time.value(id)) ++out_of_order;
            last_time[id] = e.time;
        }, hub::Throttle::ordered()));
    }
    // The GUI thread's longest stall: the largest gap between 10 ms timer ticks.
    QElapsedTimer since;
    qint64 max_gap = 0;
    QTimer tick;
    tick.setInterval(10);
    QObject::connect(&tick, &QTimer::timeout, [&] {
        if (since.isValid()) max_gap = std::max(max_gap, since.elapsed());
        since.restart();
    });
    gen.start();
    tick.start();
    QElapsedTimer clock;
    clock.start();
    const int reads_before = r.svc->reads();
    int refreshes = 0, step = 0;
    qint64 longest_rebuild = 0;
    while (clock.elapsed() < seconds * 1000LL) {
        spin(50);
        if (++step % 20 == 0) {  // about every second: change a filter, and every other time read every fill again
            r.page->kind_group()->button(int(step % 40 == 0 ? trades::KindFilter::Stocks : trades::KindFilter::All))->click();
            r.page->month_box()->setCurrentIndex((step / 20) % r.page->month_box()->count());
            if (step % 40 == 0) {
                r.svc->refresh();
                ++refreshes;
            }
            longest_rebuild = std::max(longest_rebuild, r.svc->last_rebuild_ms());
        }
    }
    tick.stop();
    gen.stop();
    wait_until([&] { return trades_seen == gen.trades(); }, 10000);
    REQUIRE(wait_until([&] { return !r.svc->reading() && r.svc->loaded(); }, 10000));
    WARN("trade history under load: " << seconds << " s; trades " << gen.trades() << " delivered " << trades_seen
                                      << "; GUI thread's longest gap " << max_gap << " ms; " << refreshes << " full reads in "
                                      << r.svc->reads() - reads_before << " chunks; longest rebuild " << longest_rebuild << " ms; longest read chunk " << r.svc->longest_read_ms()
                                      << " ms");
    CHECK(trades_seen == gen.trades());
    CHECK(out_of_order == 0);
    CHECK(max_gap < 500);  // as test_perf's p99 latency bound: shared CI runners are slower than a desktop
    CHECK(r.svc->trades().closed.size() == 10000);
}

TEST_CASE("Clear history is enabled for a paper account only, starts its history from now, and Restore undoes it",
          "[trades][ui]") {
    PageRig r;
    r.buy("AAPL", 100, 200.00, r.ny(2026, 10, 14, 10));
    r.sell("AAPL", 100, 202.00, r.ny(2026, 10, 14, 11));
    r.buy("NVDA", 5, 100.00, r.ny(2026, 10, 14, 12));  // still open
    r.exec("ib", "U2", "TSLA", market::Side::Buy, 10, 250, r.ny(2026, 10, 14, 10), 1.0, market::PaperFlag::Live);
    r.exec("ib", "U2", "TSLA", market::Side::Sell, 10, 255, r.ny(2026, 10, 14, 11), 1.0, market::PaperFlag::Live);
    r.show();
    auto* clear = r.page->clear_button();
    const QString du1 = trades::history_start_key("ib", "DU1"), u2 = trades::history_start_key("ib", "U2");
    int asks = 0;
    QString asked;
    r.page->ask = [&](const QString&, const QString& text) {
        ++asks;
        asked = text;
        return false;
    };

    // A live account: the button stays beside the account box, disabled and saying why, and nothing clears it, whatever
    // asks.
    r.choose_account("ib/U2");
    CHECK(clear->isVisible());
    CHECK_FALSE(clear->isEnabled());
    CHECK(clear->toolTip().contains("Only a paper account"));
    CHECK(clear->parentWidget() == r.page->account_box()->parentWidget());
    r.page->clear_history();
    CHECK(asks == 0);
    CHECK(r.stores.user->setting(u2).toString().isEmpty());

    r.choose_account("ib/DU1");
    REQUIRE(clear->isEnabled());
    CHECK_FALSE(r.page->restore_action()->isEnabled());
    CHECK(r.text("net_value") == "+$200.00");

    // Declined: nothing is written. The question names the open position.
    clear->click();
    CHECK(asks == 1);
    CHECK(asked.contains("paper account"));
    CHECK(asked.contains("NVDA"));
    CHECK_FALSE(asked.contains("DU1"));  // masked
    CHECK(r.stores.user->setting(du1).toString().isEmpty());

    // Accepted: the start is now, the page empties and says why, and the account stays chosen.
    r.page->ask = [](const QString&, const QString&) { return true; };
    clear->click();
    CHECK(r.stores.user->setting(du1).toString() == QString::number(r.now));
    spin(10);
    CHECK(r.page->account_box()->currentData().toString() == "ib/DU1");
    CHECK(r.page->message()->isVisible());
    CHECK(r.page->message()->text().contains("cleared on 19 Oct 2026 12:00"));
    CHECK(r.page->restore_action()->isEnabled());
    CHECK(r.svc->trades().open.isEmpty());
    CHECK(clear->toolTip().contains("starts on 19 Oct 2026 12:00"));

    // A fill after the start counts.
    r.now = r.ny(2026, 10, 19, 14);
    r.buy("AAPL", 10, 210.00, r.ny(2026, 10, 19, 12, 30));
    r.sell("AAPL", 10, 211.00, r.ny(2026, 10, 19, 13));
    r.svc->on_executions_changed();
    REQUIRE(wait_until([&] { return r.svc->trades().closed.size() == 2; }, 2000));  // DU1's new one and U2's
    spin(10);
    CHECK_FALSE(r.page->message()->isVisible());
    CHECK(r.text("net_value") == "+$10.00");

    // The live account is untouched throughout.
    r.choose_account("ib/U2");
    CHECK(r.text("net_value") == "+$48.00");

    // Restore: every fill again.
    r.choose_account("ib/DU1");
    r.page->restore_action()->trigger();
    spin(10);
    CHECK(r.stores.user->setting(du1).toString().isEmpty());
    CHECK(r.text("net_value") == "+$210.00");
    CHECK_FALSE(r.page->restore_action()->isEnabled());
    CHECK(r.svc->trades().open.size() == 1);
}
