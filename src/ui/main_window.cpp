// SPDX-License-Identifier: Apache-2.0
#include "ui/main_window.hpp"

#include <DockAreaTabBar.h>
#include <DockAreaTitleBar.h>
#include <DockAreaWidget.h>
#include <DockManager.h>
#include <DockSplitter.h>
#include <DockWidget.h>

#include <QApplication>
#include <QGuiApplication>
#include <QScreen>
#include <QActionGroup>
#include <QCloseEvent>
#include <QStackedWidget>
#include <QDesktopServices>
#include <QFileInfo>
#include <QFile>
#include <QFileDialog>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMenuBar>
#include <QMessageBox>
#include <QScrollArea>
#include <QSplitter>
#include <QStatusBar>
#include <QToolBar>
#include <QToolButton>
#include <QStyleFactory>
#include <QStyleHints>
#include <QVBoxLayout>

#include <algorithm>
#include <numeric>
#include <utility>

#include "base/base.hpp"
#include "market/market.hpp"
#include "market/registry.hpp"
#include "scripting/scripting.hpp"
#include "store/setting_keys.hpp"
#include "store/stores.hpp"
#include "ui/chart_window.hpp"
#include "ui/watchlist_chart.hpp"
#include "ui/dialogs.hpp"
#include "ui/link_button.hpp"
#include "ui/option_chain.hpp"
#include "ui/order_ticket.hpp"
#include "ui/orders_panel.hpp"
#include "trades/trade_history.hpp"
#include "trading/order_service.hpp"
#include "ui/chart_prefs.hpp"
#include "ui/ui_font.hpp"
#include "ui/script_editor.hpp"
#include "ui/trade_history_panel.hpp"

namespace swa::ui {

namespace {
std::optional<bool> g_floating_override;

// No floating on native Wayland: the window could not be placed and could freeze the desktop.
void keep_docked_if_needed(ads::CDockWidget* d) {
    if (!MainWindow::floating_supported()) d->setFeature(ads::CDockWidget::DockWidgetFloatable, false);
}
}  // namespace

bool MainWindow::floating_supported() {
    if (g_floating_override) return *g_floating_override;
    return !QGuiApplication::platformName().startsWith("wayland");
}

void MainWindow::set_floating_supported(std::optional<bool> v) { g_floating_override = v; }

MainWindow::MainWindow(AppContext& ctx, QWidget* parent) : QMainWindow(parent), ctx_(ctx) {
    setWindowTitle(QString("Share Watching App%1").arg(ctx_.demo ? " — DEMO MODE (synthetic data)" : ""));
    resize(1600, 960);
    ads::CDockManager::setConfigFlag(ads::CDockManager::OpaqueSplitterResize, true);
    ads::CDockManager::setConfigFlag(ads::CDockManager::XmlCompressionEnabled, false);
    ads::CDockManager::setConfigFlag(ads::CDockManager::FocusHighlighting, true);
    auto* tb = addToolBar("Workspace");
    tb->setObjectName("workspace-toolbar");
    tb->setMovable(false);
    tb->setToolButtonStyle(Qt::ToolButtonTextOnly);
    // The view switch: the dock workspace, or the Trade history page in the whole window. The stack is the central widget;
    // the dock manager, built with the stack as its parent, doesn't make itself central (ADS does that only for a
    // QMainWindow parent), and still filters this window's events through window().
    stack_ = new QStackedWidget(this);
    stack_->setObjectName("views");
    setCentralWidget(stack_);
    if (ctx_.trade_history) {
        auto* views = new QActionGroup(this);
        views->setExclusive(true);
        charts_action_ = new QAction("Charts", views);
        charts_action_->setObjectName("view_charts");
        charts_action_->setCheckable(true);
        charts_action_->setChecked(true);
        charts_action_->setShortcut(QKeySequence("Ctrl+1"));  // ⌘1 on macOS
        charts_action_->setToolTip("The chart windows and panels (Ctrl+1)");
        history_action_ = new QAction("Trade history", views);
        history_action_->setObjectName("view_trade_history");
        history_action_->setCheckable(true);
        history_action_->setShortcut(QKeySequence("Ctrl+2"));
        history_action_->setToolTip("Closed trades and P&L for one account (Ctrl+2)");
        connect(charts_action_, &QAction::triggered, this, [this] { show_view(View::Charts); });
        connect(history_action_, &QAction::triggered, this, [this] { show_view(View::TradeHistory); });
        tb->addAction(charts_action_);
        tb->addAction(history_action_);
        tb->addSeparator();
    }
    auto* save_as = tb->addAction("Save as…", this, [this] { save_workspace_as(); });
    save_as->setToolTip("Save every chart window and its layers (drawings included) as a named workspace");
    auto* load = tb->addAction("Load…", this, [this] { load_workspace_interactive(); });
    load->setToolTip("Restore every chart window and its layers from a saved workspace");
    docks_ = new ads::CDockManager(stack_);
    docks_->setObjectName("workspace");
    stack_->addWidget(docks_);
    if (ctx_.trade_history) {
        history_ = new TradeHistoryPanel(ctx_, stack_);
        stack_->addWidget(history_);
        connect(history_, &TradeHistoryPanel::state_changed, this, &MainWindow::schedule_save);
    }
    stack_->setCurrentWidget(docks_);
    connect(docks_, &ads::CDockManager::dockAreaCreated, this, &MainWindow::add_new_chart_button);
    ads_sheet_ = docks_->styleSheet();  // the library's sheet; set_theme appends the tab colours
    if (ctx_.orders && ctx_.orders->has_router()) {
        ctx_.open_ticket = [this](const TicketRequest& r) { open_ticket(r); };
        ctx_.open_settings = [this](const QString& page) { open_settings(page); };
    }
    build_panels();
    build_menus();
    feed_label_ = new QLabel(this);
    QString source = ctx_.demo ? QString("Demo data (synthetic, offline)") : "History: " + ctx_.data_source;
    if (ctx_.brokers && !ctx_.live_provider.isEmpty() && ctx_.live_provider != ctx_.history_provider)
        if (const auto* e = ctx_.brokers->entry(ctx_.live_provider)) source += " · Live: " + e->name;
    source_label_ = new QLabel(source, this);
    broker_label_ = new QLabel(this);
    broker_label_->setObjectName("broker_status");
    build_label_ = new QLabel(this);
    statusBar()->addWidget(feed_label_);
    statusBar()->addPermanentWidget(build_label_);
    if (orders_) {
        unknown_label_ = new QLabel(this);
        unknown_label_->setObjectName("unknown_orders");
        unknown_label_->setTextFormat(Qt::RichText);
        unknown_label_->setStyleSheet("background: #f9ab00; color: black; padding: 0 6px;");
        unknown_label_->setToolTip("Orders the app can't prove filled, cancelled or rejected. Click to open the Orders window.");
        connect(unknown_label_, &QLabel::linkActivated, this, [this] { open_orders(OrdersModel::Unknown); });
        auto show_unknown = [this](int n) {
            unknown_label_->setVisible(n > 0);
            unknown_label_->setText(QString("<a href=\"unknown\" style=\"color: black; text-decoration: none;\">%1 order%2 Unknown</a>")
                                        .arg(n).arg(n == 1 ? "" : "s"));
        };
        connect(ctx_.orders, &orders::OrderService::unknown_changed, unknown_label_, show_unknown);
        show_unknown(ctx_.orders->unknown_count());
        statusBar()->addPermanentWidget(unknown_label_);
    }
    statusBar()->addPermanentWidget(broker_label_);
    statusBar()->addPermanentWidget(source_label_);
    // One segment per broker or data provider (BrokerStatusTopic), account numbers masked.
    if (ctx_.brokers)
        for (const auto& e : ctx_.brokers->entries()) {
            const QString id = e.id, name = e.name;
            broker_subs_.push_back(ctx_.hub->subscribe(hub::BrokerStatusTopic{id}, this, [this, id, name](const hub::BrokerStatus& st) {
                broker_text_[id] = broker_status_text(name, st);
                QStringList parts;
                for (auto it = broker_text_.begin(); it != broker_text_.end(); ++it) parts << it.value();
                broker_label_->setText(parts.join("  |  "));
                broker_label_->setToolTip(st.message);
            }, hub::Throttle::latest(250)));
        }
    feed_sub_ = ctx_.hub->subscribe(hub::FeedStatusTopic{0}, this, [this](const hub::FeedStatus& f) {
        feed_label_->setText("Feed: " + f.state + (f.message.isEmpty() ? QString() : " (" + f.message + ")"));
    });
    if (ctx_.demo) feed_label_->setText("Feed: demo (synthetic live ticks)");
    save_timer_.setSingleShot(true);
    save_timer_.setInterval(2000);  // workspaces auto-save with a 2 s debounce (design §18)
    connect(&save_timer_, &QTimer::timeout, this, [this] { save_workspace(); });
    apply_display_settings();
}

MainWindow::~MainWindow() {
    ctx_.open_ticket = nullptr;
    ctx_.open_settings = nullptr;
}

void MainWindow::show_view(View v) {
    if (v == View::TradeHistory && !history_) return;
    QWidget* page = v == View::TradeHistory ? static_cast<QWidget*>(history_) : docks_;
    if (charts_action_) (v == View::TradeHistory ? history_action_ : charts_action_)->setChecked(true);
    if (stack_->currentWidget() == page) return;
    stack_->setCurrentWidget(page);
}

MainWindow::View MainWindow::view() const { return history_ && stack_->currentWidget() == history_ ? View::TradeHistory : View::Charts; }

QWidget* MainWindow::workspace() const { return docks_; }

void MainWindow::open_ticket(const TicketRequest& r) {
    if (!ctx_.orders) return;
    if (!ticket_) ticket_ = new OrderTicket(ctx_, this);
    if (!r.amend_ref.isEmpty()) ticket_->open_amend(r.amend_ref);
    else ticket_->open(r);
}

void MainWindow::open_orders(int tab) {
    if (!orders_dock_) return;
    if (!orders_dock_->isInFloatingContainer()) show_view(View::Charts);
    if (orders_dock_->isClosed()) orders_dock_->toggleView(true);
    orders_dock_->raise();
    orders_->show_tab(OrdersModel::Tab(tab));
}

void MainWindow::open_settings(const QString& page) {
    SettingsDialog d(ctx_, this);
    if (!page.isEmpty()) d.show_page(page);
    if (d.exec() == QDialog::Accepted) {
        apply_display_settings();
        if (ticket_) ticket_->reload_settings();  // the quantity buttons
        if (ctx_.trade_history) ctx_.trade_history->reload_settings();  // the fee estimates (D6)
    }
}

void MainWindow::apply_display_settings() {
    // The theme first: changing the colour scheme makes Qt reset the platform's per-class fonts
    // (menus, item views, the status bar), which would undo the interface font.
    set_theme(store::get_setting(*ctx_.user, store::keys::theme));
    apply_ui_font(load_ui_font(*ctx_.user));
    const ChartPrefs prefs = load_chart_prefs(*ctx_.user);  // Settings -> Charts
    for (auto* w : charts_) w->apply_chart_prefs(prefs);
    if (watchlist_) watchlist_->chart()->set_show_outside_hours(prefs.show_outside_hours);
    update_new_chart_buttons();
}

QString MainWindow::broker_status_text(const QString& name, const hub::BrokerStatus& st) {
    QString t = name + ": " + (st.state.isEmpty() ? QString("off") : st.state);
    if (!st.feed.isEmpty()) t += " · " + st.feed;
    if (st.lines_capacity > 0) t += QString(" · %1/%2").arg(st.lines_used).arg(st.lines_capacity);
    else if (st.lines_used > 0) t += QString(" · %1 streaming").arg(st.lines_used);
    for (const auto& a : st.accounts) {
        const char* kind = a.paper == hub::BrokerPaper::Paper ? "paper " : a.paper == hub::BrokerPaper::Live ? "live " : "";
        t += QString(" · ") + kind + base::mask_account(a.account);
    }
    return t;
}

void MainWindow::set_theme(const QString& theme) {
    // Follow the app's theme, not Windows' colour scheme (otherwise the light theme's standard
    // palette comes out dark when Windows is in dark mode).
    QGuiApplication::styleHints()->setColorScheme(theme == "dark" ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light);
    qApp->setStyle(QStyleFactory::create("Fusion"));
    QPalette p;
    if (theme == "dark") {
        p.setColor(QPalette::Window, QColor(30, 34, 45));
        p.setColor(QPalette::WindowText, QColor(209, 212, 220));
        p.setColor(QPalette::Base, QColor(24, 27, 36));
        p.setColor(QPalette::AlternateBase, QColor(34, 38, 50));
        p.setColor(QPalette::Text, QColor(209, 212, 220));
        p.setColor(QPalette::Button, QColor(42, 46, 57));
        p.setColor(QPalette::ButtonText, QColor(209, 212, 220));
        p.setColor(QPalette::Highlight, QColor(41, 98, 255));
        p.setColor(QPalette::HighlightedText, Qt::white);
        p.setColor(QPalette::ToolTipBase, QColor(42, 46, 57));
        p.setColor(QPalette::ToolTipText, QColor(209, 212, 220));
        p.setColor(QPalette::PlaceholderText, QColor(120, 123, 134));
        p.setColor(QPalette::Link, QColor(91, 141, 255));  // else the light theme's dark blue, unreadable here
        p.setColor(QPalette::Disabled, QPalette::Text, QColor(100, 100, 110));
        p.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(100, 100, 110));
    } else {
        p = qApp->style()->standardPalette();
    }
    qApp->setPalette(p);
    // Dock tabs and title bars. The docking library's own sheet uses palette roles the dark palette
    // leaves unset, which made tab labels grey on grey; these colours keep every tab readable and
    // mark the active tab of each area (raised, with a top bar) and of the focused area (accent).
    struct TabColours {
        const char *bg, *text, *hover_bg, *hover_text, *active_bg, *active_bar, *active_text, *line;
    };
    const TabColours c = theme == "dark"
        ? TabColours{"#1e222d", "#b2b5be", "#2a2e39", "#e0e3eb", "#363a45", "#2962ff", "#ffffff", "#2a2e39"}
        : TabColours{"#e9ecf2", "#434651", "#dde1e8", "#131722", "#ffffff", "#2962ff", "#131722", "#d1d4dc"};
    const QString tabs = QString(R"(
ads--CDockAreaTitleBar { background: %1; border-bottom: 2px solid %8; }
ads--CDockAreaWidget[focused="true"] ads--CDockAreaTitleBar { border-bottom: 2px solid #2962ff; }
ads--CDockWidgetTab { background: %1; border-color: %8; border-style: solid; border-width: 2px 1px 0 0;
    border-top-color: %1; padding: 0 4px; }
ads--CDockWidgetTab QLabel { color: %2; }
ads--CDockWidgetTab:hover { background: %3; border-top-color: %3; }
ads--CDockWidgetTab:hover QLabel { color: %4; }
ads--CDockWidgetTab[activeTab="true"] { background: %5; border-top-color: %6; }
ads--CDockWidgetTab[activeTab="true"] QLabel { color: %7; font-weight: bold; }
ads--CDockWidgetTab[focused="true"] { background: #2962ff; border-color: #2962ff; border-top-color: #82a4ff; }
ads--CDockWidgetTab[focused="true"] QLabel { color: #ffffff; font-weight: bold; }
ads--CDockWidget { background: palette(window); border-color: %8; }
)")
                             .arg(c.bg, c.text, c.hover_bg, c.hover_text, c.active_bg, c.active_bar, c.active_text, c.line);
    docks_->setStyleSheet(ads_sheet_ + tabs);
    const auto t = theme == "dark" ? chart::Theme::dark_theme() : chart::Theme::light_theme();
    for (auto* w : charts_) w->set_theme(t);
    if (watchlist_) watchlist_->chart()->set_theme(t);
}

void MainWindow::build_panels() {
    watchlist_ = new WatchlistPanel(ctx_);
    portfolio_ = new PortfolioPanel(ctx_);
    triggers_ = new TriggerEventsPanel(&ctx_);
    auto* live = new LiveSymbolsPanel(ctx_);
    // Each panel is a dock window like a chart window: it can be moved, tabbed with other windows,
    // floated as its own OS window and closed (View menu reopens it). No scroll area: the panels'
    // tables scroll themselves.
    auto make = [this](const QString& title, const QString& name, QWidget* w) {
        auto* d = new ads::CDockWidget(title);
        d->setObjectName(name);
        d->setWidget(w, ads::CDockWidget::ForceNoScrollArea);
        keep_docked_if_needed(d);
        return d;
    };
    watchlist_dock_ = make("Watchlist", "watchlist-panel", watchlist_);
    portfolio_dock_ = make("Portfolio", "portfolio-panel", portfolio_);
    triggers_dock_ = make("Trigger events", "trigger-events-panel", triggers_);
    live_dock_ = make("Live symbols", "live-symbols-panel", live);
    for (auto* d : panel_docks())
        connect(d, &ads::CDockWidget::closed, this, &MainWindow::schedule_save);
    dock_panels_default(panel_docks());
    connect(watchlist_, &WatchlistPanel::open_symbol, this,
            [this](const Instrument& in, bool new_window) { send_to_charts(watchlist_->link_group(), in, new_window); });
    connect(portfolio_, &PortfolioPanel::open_symbol, this,
            [this](const Instrument& in, bool new_window) { send_to_charts(portfolio_->link_group(), in, new_window); });
    connect(watchlist_->link_button(), &LinkButton::group_chosen, this, &MainWindow::schedule_save);
    connect(watchlist_, &WatchlistPanel::state_changed, this, &MainWindow::schedule_save);
    // The watchlist's chart (decision 0022) re-attaches a rebuilt script's items, as each chart window does.
    if (ctx_.plugins)
        connect(ctx_.plugins, &scripting::PluginManager::loaded_module, watchlist_,
                [this](const QString& sid, bool) { watchlist_->chart()->scripts_reloaded(sid); });
    // The Option Chain window: registered with the dock manager (closed) so layouts can place it;
    // View → Option chain opens it where Settings → Charts says.
    chain_ = new OptionChainPanel(ctx_);
    chain_dock_ = make("Option chain", "option-chain-panel", chain_);
    docks_->addDockWidget(ads::BottomDockWidgetArea, chain_dock_);
    chain_dock_->toggleView(false);
    connect(chain_dock_, &ads::CDockWidget::closed, this, &MainWindow::schedule_save);
    connect(chain_, &OptionChainPanel::state_changed, this, &MainWindow::schedule_save);
    connect(chain_, &OptionChainPanel::link_group_chosen, this, &MainWindow::chain_colour_chosen);
    connect(chain_, &OptionChainPanel::add_to_watchlist, this, [this](const Instrument& in) {
        watchlist_->add_symbol(in);
        show_watchlist();
        statusBar()->showMessage("Added " + in.display_name() + " to the watchlist", 4000);
    });
    connect(portfolio_, &PortfolioPanel::state_changed, this, &MainWindow::schedule_save);
    connect(portfolio_, &PortfolioPanel::add_to_watchlist, this, [this](const Instrument& in) {
        watchlist_->add_symbol(in);
        show_watchlist();
        statusBar()->showMessage("Added " + in.display_name() + " to the watchlist", 4000);
    });
    // The Orders window: only with an order router; registered closed below the charts (View → Orders).
    if (ctx_.open_ticket) {
        orders_ = new OrdersPanel(ctx_);
        orders_dock_ = make("Orders", "orders-panel", orders_);
        docks_->addDockWidget(ads::BottomDockWidgetArea, orders_dock_);
        orders_dock_->toggleView(false);
        connect(orders_dock_, &ads::CDockWidget::closed, this, &MainWindow::schedule_save);
        connect(orders_, &OrdersPanel::state_changed, this, &MainWindow::schedule_save);
        // Its Positions tab has no link button: a clicked position goes to the chart that last had focus.
        connect(orders_, &OrdersPanel::open_symbol, this, [this](const Instrument& in, bool new_window) { send_to_charts(0, in, new_window); });
        connect(orders_, &OrdersPanel::add_to_watchlist, this, [this](const Instrument& in) {
            watchlist_->add_symbol(in);
            show_watchlist();
            statusBar()->showMessage("Added " + in.display_name() + " to the watchlist", 4000);
        });
    }
    connect(triggers_, &TriggerEventsPanel::activate, this, [this](const QString& wid, qint64 t) {
        if (auto* w = charts_.value(wid)) {
            w->go_to_time(t);
            if (auto* d = chart_docks_.value(wid)) d->raise();
        }
    });
}

void MainWindow::dock_panels_default(const QVector<ads::CDockWidget*>& panels) {
    // A column on the right: Watchlist, Portfolio, Trigger events from top to bottom; Live symbols
    // is a tab next to Trigger events.
    ads::CDockAreaWidget* above = nullptr;
    for (auto* d : panel_docks()) {
        if (!panels.contains(d)) {
            if (!d->isClosed() && d->dockAreaWidget() && d != live_dock_) above = d->dockAreaWidget();
            continue;
        }
        if (d == live_dock_ && triggers_dock_->dockAreaWidget() && !triggers_dock_->isClosed()) {
            docks_->addDockWidgetTabToArea(d, triggers_dock_->dockAreaWidget());
            triggers_dock_->setAsCurrentTab();
        } else {
            above = above ? docks_->addDockWidget(ads::BottomDockWidgetArea, d, above) : docks_->addDockWidget(ads::RightDockWidgetArea, d);
        }
        d->toggleView(true);
        if (d == live_dock_ && !triggers_dock_->isClosed()) triggers_dock_->setAsCurrentTab();
    }
    // Default heights 3 : 4 : 1 (the trigger list is usually short), once the docks have their geometry. The
    // constructor asks for them before a workspace is restored: a restored layout brings its own and cancels this.
    default_heights_due_ = true;
    QTimer::singleShot(0, this, [this] {
        if (!std::exchange(default_heights_due_, false)) return;
        auto* area = watchlist_dock_->dockAreaWidget();
        if (!area) return;
        QList<int> sizes = docks_->splitterSizes(area);
        if (sizes.size() != 3 || portfolio_dock_->dockAreaWidget() == area) return;
        const int total = sizes[0] + sizes[1] + sizes[2];
        docks_->setSplitterSizes(area, {total * 3 / 8, total * 4 / 8, total - total * 7 / 8});
    });
}

void MainWindow::show_panels(bool on) {
    if (on) show_view(View::Charts);
    for (auto* d : panel_docks()) d->toggleView(on);
    schedule_save();
}

void MainWindow::build_menus() {
    auto* file = menuBar()->addMenu("&File");
    new_action_ = file->addAction("New chart window", QKeySequence::New, this, [this] {
        show_view(View::Charts);
        // From a chart with a symbol (it, or a widget in it, has focus): a chart in its colour.
        for (QWidget* f = QApplication::focusWidget(); f; f = f->parentWidget())
            if (auto* from = qobject_cast<ChartWindow*>(f)) {
                if (from->instrument().valid()) {
                    new_chart_beside(from);
                    return;
                }
                break;
            }
        if (auto* w = new_chart_window()) {
            SymbolSearchDialog d(ctx_, this, {}, /*allow_options=*/false);
            if (d.exec() == QDialog::Accepted && d.selected()) w->set_instrument(*d.selected());
        }
    });
    file->addSeparator();
    file->addAction("Save as…", QKeySequence("Ctrl+Shift+S"), this, &MainWindow::save_workspace_as);
    file->addAction("Load…", QKeySequence::Open, this, &MainWindow::load_workspace_interactive);
    file->addAction("Export workspace…", this, [this] {
        const QString path = QFileDialog::getSaveFileName(this, "Export workspace", "workspace.swa.json", "Workspace (*.json)");
        if (path.isEmpty()) return;
        save_workspace("__export__");
        auto ws = ctx_.user->workspace("__export__");
        QFile f(path);
        if (ws && f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(QJsonDocument(*ws).toJson());
    });
    file->addAction("Import workspace…", this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, "Import workspace", {}, "Workspace (*.json)");
        if (path.isEmpty()) return;
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return;
        const auto doc = QJsonDocument::fromJson(f.readAll());
        if (!doc.isObject() || doc.object()["schema"].toString() != "swa_workspace_v1") {
            QMessageBox::warning(this, "Import", "Not an SWA workspace (schema swa_workspace_v1).");
            return;
        }
        ctx_.user->save_workspace("__import__", doc.object());
        restore_workspace("__import__");
    });
    file->addSeparator();
    file->addAction("Exit", QKeySequence::Quit, this, &QWidget::close);

    auto* view = menuBar()->addMenu("&View");
    if (charts_action_) {
        view->addAction(charts_action_);
        view->addAction(history_action_);
        view->addSeparator();
    }
    auto* layouts = view->addMenu("Layout presets");
    for (const QString p : {"1", "2 side by side", "2 stacked", "2x2", "1+2", "1+3", "2x3", "2x4"})
        layouts->addAction(p, this, [this, p] { apply_layout_preset(p); });
    view->addSeparator();
    // One checkable entry per panel window (ticked while it is open), plus all of them at once.
    for (auto* d : panel_docks()) {
        view->addAction(d->toggleViewAction());
        connect(d->toggleViewAction(), &QAction::triggered, this, [this, d](bool on) {
            if (on && !d->isInFloatingContainer()) show_view(View::Charts);
        });
    }
    auto* all = view->addAction("Show / hide all panels", this, [this] {
        bool any_open = false;
        for (auto* d : panel_docks()) any_open = any_open || !d->isClosed();
        show_panels(!any_open);
    });
    all->setShortcut(QKeySequence("Ctrl+Shift+P"));
    // The chain opens where Settings → Charts says (docked below the charts, or floating).
    auto* chain = view->addAction("Option chain");
    chain->setCheckable(true);
    chain->setChecked(!chain_dock_->isClosed());
    connect(chain, &QAction::triggered, this, [this](bool on) {
        if (on) open_option_chain();
        else chain_dock_->toggleView(false);
    });
    connect(chain_dock_, &ads::CDockWidget::viewToggled, chain, [chain](bool open) { chain->setChecked(open); });
    if (orders_dock_) {
        auto* orders = view->addAction("Orders");
        orders->setCheckable(true);
        orders->setChecked(!orders_dock_->isClosed());
        connect(orders, &QAction::triggered, this, [this](bool on) {
            if (on) open_orders(OrdersModel::Working);
            else orders_dock_->toggleView(false);
        });
        connect(orders_dock_, &ads::CDockWidget::viewToggled, orders, [orders](bool open) { orders->setChecked(open); });
    }
    view->addSeparator();
    auto* theme = view->addMenu("Theme");
    theme->addAction("Dark", this, [this] {
        store::set_setting(*ctx_.user, store::keys::theme, "dark");
        apply_display_settings();
    });
    theme->addAction("Light", this, [this] {
        store::set_setting(*ctx_.user, store::keys::theme, "light");
        apply_display_settings();
    });

    auto* ind = menuBar()->addMenu("&Indicators");
    ind->addAction("Add indicator to active window…", this, [this] {
        auto* w = active_window();
        if (!w) return;
        IndicatorCatalogDialog d(ctx_, this);
        if (d.exec() == QDialog::Accepted && !d.selected().isEmpty()) w->add_indicator(d.selected());
    });
    ind->addAction("Script editor", this, [this] {
        script_editor();
        if (!editor_dock_->isInFloatingContainer()) show_view(View::Charts);
        editor_dock_->toggleView(true);
        editor_dock_->raise();
    });
    ind->addAction("New indicator…", this, [this] {
        NewIndicatorDialog d(this);
        if (d.exec() != QDialog::Accepted) return;
        QString err;
        auto s = ctx_.scripts->create(d.name(), d.template_name(), &err);
        if (!s) {
            QMessageBox::warning(this, "New indicator", err);
            return;
        }
        if (ctx_.rebuild_script) ctx_.rebuild_script(s->id);
        open_script(s->id);
    });
    ind->addAction("Rebuild all indicators", this, [this] {
        for (const auto& s : ctx_.scripts->scripts()) ctx_.builds->build(s, true);
    });
    ind->addAction("Load plugin…", this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, "Load indicator plugin", {}, "NTF plugins (*.ntfplugin.dll *.ntfplugin.so)");
        if (path.isEmpty()) return;
        auto t = ctx_.plugins->evaluate(path);
        if (!t.trusted && !t.needs_confirmation) {
            QMessageBox::warning(this, "Plugin refused", t.reason);
            return;
        }
        if (t.needs_confirmation) {
            if (!confirm_plugin_trust(this, path, t.sha256, QString())) return;
            ctx_.plugins->approve(path, t.sha256);
        }
        const QString id = "external." + QFileInfo(path).baseName().section('.', 0, 0);
        QString err;
        if (!ctx_.plugins->load(id, path, &err)) QMessageBox::warning(this, "Plugin", err);
        else if (auto* w = active_window()) w->add_indicator(id);
    });

    auto* tools = menuBar()->addMenu("&Tools");
    tools->addAction("Data Browser…", this, [this] {
        DataBrowserDialog d(ctx_, this);
        d.exec();
    });
    tools->addAction("Settings…", this, [this] { open_settings(); });
    auto* help = menuBar()->addMenu("&Help");
    // The diagnostic log (API keys are always masked) for reporting problems.
    help->addAction("Open log folder", this, [] {
        const QString dir = QFileInfo(base::log_file_path()).absolutePath();
        qInfo().noquote() << "Opening the log folder" << dir;
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
    });
    help->addSeparator();
    help->addAction("About", this, [this] {
        QMessageBox::about(this, "About Share Watching App",
                           "<b>Share Watching App</b> 0.1<br>Open-source desktop application for watching US shares, ETFs and options.<br><br>"
                           "Licensed under the Apache License 2.0. Third-party components are listed in THIRD_PARTY_NOTICES.md "
                           "(Qt and Qt Advanced Docking System are used under the LGPL, dynamically linked).<br><br>"
                           "Market data and trading: Interactive Brokers and Alpaca (in development). SWA is an independent "
                           "client and is not affiliated with, endorsed by or sponsored by Interactive Brokers LLC or "
                           "AlpacaDB, Inc. Data is cached only for the account holder's personal use.<br><br>"
                           "Demo mode uses synthetic data, clearly labelled, never real market prices.");
    });
}

void MainWindow::save_workspace_as() {
    bool ok = false;
    const QString n = QInputDialog::getText(this, "Save as", "Save every chart window and its layers (drawings included) as", QLineEdit::Normal,
                                            last_workspace_.isEmpty() ? QString("My workspace") : last_workspace_, &ok);
    if (!ok || n.trimmed().isEmpty() || n.startsWith("__")) return;
    if (ctx_.user->workspace_names().contains(n.trimmed()) &&
        QMessageBox::question(this, "Save as", "Replace the saved workspace '" + n.trimmed() + "'?") != QMessageBox::Yes)
        return;
    save_workspace(n.trimmed());
    last_workspace_ = n.trimmed();
    statusBar()->showMessage("Saved workspace '" + last_workspace_ + "'", 4000);
}

void MainWindow::load_workspace_interactive() {
    const QStringList names = ctx_.user->workspace_names();
    if (names.isEmpty()) {
        QMessageBox::information(this, "Load", "No saved workspaces yet. Use Save as… first.");
        return;
    }
    bool ok = false;
    const QString n = QInputDialog::getItem(this, "Load", "Restore every chart window and its layers from", names,
                                            std::max<int>(0, names.indexOf(last_workspace_)), false, &ok);
    if (!ok) return;
    if (!charts_.isEmpty() &&
        QMessageBox::question(this, "Load", "Replace the open chart windows with the workspace '" + n + "'?\n\n"
                                            "Save the current windows first with Save as… if you want to keep them.") != QMessageBox::Yes)
        return;
    restore_workspace(n);
    last_workspace_ = n;
    save_workspace();
}

QVector<ChartWindow*> MainWindow::chart_windows() const {
    QVector<ChartWindow*> v;
    for (auto* w : charts_) v << w;
    return v;
}

ChartWindow* MainWindow::active_window() const {
    if (active_) return active_;
    return charts_.isEmpty() ? nullptr : *charts_.begin();
}

void MainWindow::update_new_action() {
    const bool full = charts_.size() >= kMaxWindows;
    new_action_->setEnabled(!full);
    new_action_->setToolTip(full ? QString("At most %1 chart windows may be open").arg(kMaxWindows) : QString("Open a new chart window"));
    for (auto* w : charts_) w->set_can_add_chart(!full);
    update_new_chart_buttons();
}

void MainWindow::add_new_chart_button(ads::CDockAreaWidget* area) {
    auto* bar = area->titleBar();
    auto* b = new QToolButton(bar);
    b->setText("+");
    b->setAutoRaise(true);
    b->setObjectName("newChartButton");
    b->setToolTip("New chart: this chart's symbol and link colour, the default timeframe (Ctrl+N)");
    b->hide();
    bar->insertWidget(bar->indexOf(bar->tabBar()) + 1, b);
    connect(b, &QToolButton::clicked, this, [this, a = QPointer<ads::CDockAreaWidget>(area)] {
        if (!a || !a->currentDockWidget()) return;
        if (auto* from = charts_.value(a->currentDockWidget()->objectName())) new_chart_beside(from);
    });
    connect(area, &ads::CDockAreaWidget::currentChanged, this, &MainWindow::update_new_chart_buttons);
    new_chart_buttons_.push_back({b, area});
    // ADS creates the area empty and reports no change when its first dock widget is already
    // current, so the last area a layout builds would keep its + hidden: look again once the
    // dock widget is in.
    QTimer::singleShot(0, this, &MainWindow::update_new_chart_buttons);
}

void MainWindow::update_new_chart_buttons() {
    const bool shown = !ctx_.user || load_chart_prefs(*ctx_.user).button_shown("new_chart");
    const bool full = charts_.size() >= kMaxWindows;
    new_chart_buttons_.removeIf([](const NewChartButton& n) { return !n.button || !n.area; });
    for (const auto& n : new_chart_buttons_) {
        auto* cur = n.area->currentDockWidget();
        n.button->setVisible(shown && cur && charts_.contains(cur->objectName()));  // chart areas only
        n.button->setEnabled(!full);
    }
}

ads::CDockWidget* MainWindow::chart_dock(const ChartWindow* w) const { return w ? chart_docks_.value(w->id()) : nullptr; }

ChartWindow* MainWindow::new_chart_beside(ChartWindow* from) {
    if (!from) return new_chart_window();
    auto* dock = chart_docks_.value(from->id());
    const bool split = ctx_.user && load_chart_prefs(*ctx_.user).new_chart_split;
    auto* w = new_chart_window({}, {}, dock ? dock->dockAreaWidget() : nullptr, split);
    if (!w) return nullptr;
    w->set_link_group(from->link_group());
    if (from->instrument().valid()) w->set_instrument(from->instrument());
    return w;
}

ChartWindow* MainWindow::new_chart_window(const QString& symbol, const QString& id_in, ads::CDockAreaWidget* beside, bool split) {
    if (charts_.size() >= kMaxWindows) {
        statusBar()->showMessage(QString("At most %1 chart windows may be open").arg(kMaxWindows), 4000);
        return nullptr;
    }
    QString id = id_in;
    if (id.isEmpty()) {
        do {
            id = QString("chart-%1").arg(++counter_);
        } while (charts_.contains(id));
    }
    auto* w = new ChartWindow(ctx_, id);
    w->set_workspace(docks_);  // it keeps streaming while the Trade history view is shown
    w->set_theme(store::get_setting(*ctx_.user, store::keys::theme) == "dark" ? chart::Theme::dark_theme() : chart::Theme::light_theme());
    auto* dock = new ads::CDockWidget("Chart");
    dock->setObjectName(id);
    // No scroll area: a narrow window shrinks its chart (the toolbar wraps) instead of scrolling,
    // so the price axis always stays on screen.
    dock->setWidget(w, ads::CDockWidget::ForceNoScrollArea);
    dock->setFeature(ads::CDockWidget::DockWidgetDeleteOnClose, true);
    keep_docked_if_needed(dock);
    charts_[id] = w;
    chart_docks_[id] = dock;
    ads::CDockAreaWidget* area = beside;
    if (!area)
        for (auto* d : chart_docks_)
            if (d != dock && d->dockAreaWidget()) {
                area = d->dockAreaWidget();
                break;
            }
    if (area && split && beside) docks_->addDockWidget(ads::RightDockWidgetArea, dock, area);
    else if (area) docks_->addDockWidgetTabToArea(dock, area);
    else {
        // The first chart window goes to the left edge of the whole window. A chain docked below the
        // charts (now none) belongs under it, with its companions (Orders beside it, say).
        auto* chain_area = chain_dock_->dockAreaWidget();
        bool own_place = chain_area != nullptr;  // not tabbed with a side panel
        if (own_place)
            for (auto* d : chain_area->dockWidgets()) own_place = own_place && (d == chain_dock_ || chain_companion(d));
        const bool restack = !restoring_ && chain_placed_ && !chain_dock_->isFloating() && own_place &&
                             !load_chart_prefs(*ctx_.user).chain_floating;
        const int height = restack && chain_slot()->isVisible() ? chain_slot()->height() : 0;
        docks_->addDockWidget(ads::LeftDockWidgetArea, dock);
        if (restack) restack_chain(height);
    }
    connect(w, &ChartWindow::title_changed, dock, [dock](const QString& t) { dock->setWindowTitle(t); });
    connect(w, &ChartWindow::focused, this, [this](ChartWindow* cw) { active_ = cw; });
    connect(w, &ChartWindow::new_chart_requested, this, [this](ChartWindow* from) { new_chart_beside(from); });
    connect(w, &ChartWindow::state_changed, this, &MainWindow::schedule_save);
    connect(w, &ChartWindow::symbol_chosen, this, [this, w](int g, const Instrument& in) { link_symbol(w, g, in); });
    connect(w, &ChartWindow::trigger_event, this, [this](const TriggerEvent& e) { triggers_->add(e); });
    // A new default setup reaches the watchlist's chart at once (decision 0022 D5b).
    connect(w, &ChartWindow::default_setup_saved, this, [this] { watchlist_->chart()->default_setup_saved(); });
    // One account for every chart's trades (0016 O3): the one picked in any chart's Trades menu. A new chart reads the
    // saved choice (chart_trades_account) itself.
    connect(w, &ChartWindow::trades_account_chosen, this, [this](const QString& key) {
        for (auto* o : charts_) o->set_trades_account(key);
    });
    connect(dock, &ads::CDockWidget::closed, this, [this, id] {
        charts_.remove(id);
        chart_docks_.remove(id);
        if (active_ && active_->id() == id) active_ = nullptr;
        update_new_action();
        schedule_save();
    });
    connect(ctx_.plugins, &scripting::PluginManager::loaded_module, w, [w](const QString& sid, bool) { w->scripts_reloaded(sid); });
    active_ = w;
    update_new_action();
    if (!symbol.isEmpty())
        if (auto in = ctx_.master->resolve(symbol)) w->set_instrument(*in);
    schedule_save();
    return w;
}

void MainWindow::show_watchlist() {
    if (!watchlist_dock_->isClosed()) return;
    // Opened in the dock workspace: show it. (isFloating() is false for a closed dock, and for one sharing a floating window.)
    if (!watchlist_dock_->isInFloatingContainer()) show_view(View::Charts);
    watchlist_dock_->toggleView(true);
}

void MainWindow::reveal_chart(const ChartWindow* w) {
    // A chart in the dock workspace is hidden behind the Trade history view; a floating one is already on screen.
    if (auto* d = chart_dock(w); d && !d->isInFloatingContainer()) show_view(View::Charts);
}

void MainWindow::send_to_charts(int group, const Instrument& in, bool new_window) {
    if (new_window) {  // "Open in new window": the new chart joins the panel's group
        auto* w = new_chart_window();
        if (!w) return;
        reveal_chart(w);
        if (group > 0) w->set_link_group(group);
        if (w->set_instrument(in)) link_symbol(w, w->link_group(), in);
        return;
    }
    ChartWindow* first = nullptr;
    if (group == 0) {
        // No link: the chart that last had focus (and the charts linked to it).
        first = active_window();
        if (!first) first = new_chart_window();
    } else {
        for (auto* w : charts_)
            if (w->link_group() == group) {
                first = w;
                break;
            }
        if (!first && (first = new_chart_window())) {  // no chart in the group yet: open one in it
            first->set_link_group(group);
            statusBar()->showMessage(QString("Opened a new %1 chart for %2").arg(link_name(group), in.symbol()), 4000);
        }
    }
    if (!first) return;  // at most 8 windows: new_chart_window has said so
    reveal_chart(first);
    if (first->set_instrument(in)) link_symbol(first, first->link_group(), in);
}

void MainWindow::link_symbol(ChartWindow* from, int group, const Instrument& in) {
    if (group == 0) return;
    for (auto* w : charts_)
        if (w != from && w->link_group() == group) w->set_instrument(in);
    // The chain only receives: it follows the symbol sent to its colour (an option: its underlying).
    if (chain_ && chain_->link_group() == group) chain_->follow(in);
}

void MainWindow::chain_colour_chosen(int group) {
    // Choosing a colour loads that colour's current symbol; a colour without a chart keeps the chain's.
    if (group == 0) return;
    for (auto* w : charts_)
        if (w->link_group() == group && w->instrument().valid()) {
            chain_->follow(w->instrument());
            return;
        }
}

void MainWindow::open_option_chain() {
    const ChartPrefs prefs = load_chart_prefs(*ctx_.user);
    if (!(prefs.chain_floating && floating_supported())) show_view(View::Charts);
    if (prefs.chain_floating && floating_supported()) {
        chain_dock_->toggleView(true);
        if (!chain_dock_->isFloating()) {
            chain_dock_->setFloating();
            // The docking library sizes a new floating window like the area it left, which can be a thin strip.
            place_floating_chain();
        }
    } else {
        // Docked by default: a chain last left in a floating window comes back below the charts. Ask its
        // container: a closed floating dock widget no longer reports isFloating().
        auto* container = chain_dock_->dockContainer();
        const bool in_floating_window = container && container->isFloating();
        if (in_floating_window || !chain_placed_) dock_chain_below_charts();
        chain_dock_->toggleView(true);
    }
    chain_placed_ = true;
    chain_dock_->raise();
    QTimer::singleShot(0, this, [this] { ensure_chain_usable(); });  // once the docks have their geometry
    schedule_save();
}

void MainWindow::place_floating_chain() {
    auto* f = chain_dock_->floatingDockContainer();
    if (!f) return;
    const QRect main = frameGeometry();
    const QRect avail = (screen() ? screen()->availableGeometry() : main);
    QSize s(std::max(kChainFloatMin.width(), main.width() * 55 / 100), std::max(kChainFloatMin.height(), main.height() * 55 / 100));
    s = s.boundedTo(avail.size());
    QRect r(QPoint(0, 0), s);
    r.moveCenter(main.center());
    r.moveLeft(std::clamp(r.left(), avail.left(), std::max(avail.left(), avail.right() - s.width())));
    r.moveTop(std::clamp(r.top(), avail.top(), std::max(avail.top(), avail.bottom() - s.height())));
    f->setGeometry(r);
}

void MainWindow::ensure_chain_usable() {
    if (!chain_dock_ || chain_dock_->isClosed()) return;
    auto* container = chain_dock_->dockContainer();
    if (container && container->isFloating()) {
        // A floating window saved as a thin strip (or moved off every screen) comes back usable and visible.
        auto* f = chain_dock_->floatingDockContainer();
        if (!f) return;
        const QSize min = kChainFloatMin.boundedTo(screen() ? screen()->availableGeometry().size() : kChainFloatMin);
        bool on_screen = false;
        for (auto* sc : QGuiApplication::screens()) on_screen = on_screen || sc->availableGeometry().intersects(f->frameGeometry());
        if (f->width() < min.width() || f->height() < min.height() || !on_screen) place_floating_chain();
        return;
    }
    QWidget* slot = chain_slot();  // its area, or the row it shares with Orders, say
    auto* s = slot ? qobject_cast<ads::CDockSplitter*>(slot->parentWidget()) : nullptr;
    if (!s || s->orientation() != Qt::Vertical || s->count() < 2) return;
    int total = 0;
    for (int v : s->sizes()) total += v;
    if (total <= 0) return;
    // A chain saved closed comes back at height 0, and showing it again gives it only its title bar.
    if (slot->height() < std::min(kChainDockedMin, total / 2)) set_chain_height(total * kChainDockedShare / 100);
}

void MainWindow::dock_chain_below_charts(double panel_share) {
    // First at the bottom of the whole dock container; then, when the side-panel column sits beside
    // the charts, the chain's area moves into a vertical splitter with the chart windows, so it spans
    // the charts only. (The docking library restructures its splitters the same way when it docks.)
    auto* area = docks_->addDockWidget(ads::BottomDockWidgetArea, chain_dock_);
    if (!area) return;
    ads::CDockAreaWidget* panel_area = watchlist_dock_ && !watchlist_dock_->isClosed() ? watchlist_dock_->dockAreaWidget() : nullptr;
    if (!panel_area || panel_area == area) return;
    QWidget* child = panel_area;
    for (QWidget* w = panel_area->parentWidget(); w; child = w, w = w->parentWidget()) {
        auto* h = qobject_cast<ads::CDockSplitter*>(w);
        if (!h || h->orientation() != Qt::Horizontal || h->isAncestorOf(area)) continue;
        const int panel = h->indexOf(child);
        QVector<QWidget*> charts;
        int first = -1;
        for (int i = 0; i < h->count(); ++i)
            if (i != panel && holds_chart(h->widget(i))) {
                charts << h->widget(i);
                if (first < 0) first = i;
            }
        if (panel < 0 || charts.isEmpty()) continue;
        auto split = [](Qt::Orientation o) {
            auto* s = new ads::CDockSplitter(o);
            s->setOpaqueResize(ads::CDockManager::testConfigFlag(ads::CDockManager::OpaqueSplitterResize));
            s->setChildrenCollapsible(false);
            return s;
        };
        auto* column = split(Qt::Vertical);
        h->insertWidget(first, column);
        QWidget* top = charts.front();
        if (charts.size() > 1) {
            auto* row = split(Qt::Horizontal);
            for (auto* c : charts) row->addWidget(c);
            top = row;
        }
        column->addWidget(top);
        column->addWidget(area);  // leaves the container's bottom splitter
        top->show();
        area->show();
        column->show();
        const int height = std::max(200, column->height());
        column->setSizes({height * 62 / 100, height - height * 62 / 100});
        QTimer::singleShot(0, this, [this, panel_share] { size_side_panels(panel_share); });
        return;
    }
}

bool MainWindow::holds_chart(QWidget* w) const {
    QList<ads::CDockAreaWidget*> areas = w->findChildren<ads::CDockAreaWidget*>();
    if (auto* self = qobject_cast<ads::CDockAreaWidget*>(w)) areas.append(self);
    for (auto* a : std::as_const(areas))
        for (auto* d : a->dockWidgets())
            if (chart_docks_.value(d->objectName()) == d) return true;
    return false;
}

bool MainWindow::chain_companion(ads::CDockWidget* d) const {
    if (!d || d == chain_dock_ || panel_docks().contains(d)) return false;
    return chart_docks_.value(d->objectName()) != d;
}

QWidget* MainWindow::chain_slot() const {
    auto* area = chain_dock_ ? chain_dock_->dockAreaWidget() : nullptr;
    if (!area) return nullptr;
    // Side by side with companions only (Orders docked beside the chain, say): the whole row is its place.
    auto* row = qobject_cast<ads::CDockSplitter*>(area->parentWidget());
    if (!row || row->orientation() != Qt::Horizontal) return area;
    for (int i = 0; i < row->count(); ++i) {
        auto* a = qobject_cast<ads::CDockAreaWidget*>(row->widget(i));
        if (!a) return area;  // a nested split, not a plain row
        for (auto* d : a->dockWidgets())
            if (d != chain_dock_ && !chain_companion(d)) return area;
    }
    return row;
}

bool MainWindow::chain_below_charts() const {
    if (!chain_placed_ || chain_dock_->isFloating()) return false;
    auto* area = chain_dock_->dockAreaWidget();
    if (!area) return false;
    for (auto* d : area->dockWidgets())
        if (d != chain_dock_ && !chain_companion(d)) return false;  // tabbed with a chart or a side panel
    QWidget* slot = chain_slot();
    auto* s = qobject_cast<ads::CDockSplitter*>(slot->parentWidget());
    if (!s || s->orientation() != Qt::Vertical || s->indexOf(slot) != s->count() - 1) return false;
    for (int i = 0; i < s->count() - 1; ++i)
        if (holds_chart(s->widget(i))) return true;
    return false;
}

MainWindow::ChainRow MainWindow::take_chain_row() {
    ChainRow r;
    auto* area = chain_dock_->dockAreaWidget();
    if (!area) return r;
    QList<ads::CDockAreaWidget*> areas{area};
    if (auto* row = qobject_cast<ads::CDockSplitter*>(chain_slot())) {
        areas.clear();
        for (int i = 0; i < row->count(); ++i) areas << qobject_cast<ads::CDockAreaWidget*>(row->widget(i));
        r.widths = row->sizes();
    }
    for (int i = 0; i < areas.size(); ++i) {
        ChainRowArea ra;
        ra.current = areas[i]->currentDockWidget();
        for (auto* d : areas[i]->dockWidgets()) {
            if (d == chain_dock_) r.chain_at = i;
            else if (chain_companion(d)) {  // a side panel tabbed with the chain stays where it is
                ra.docks << d;
                ra.open << !d->isClosed();
            }
        }
        r.areas << ra;
    }
    for (const auto& ra : std::as_const(r.areas))
        for (auto* d : ra.docks) docks_->removeDockWidget(d);
    return r;
}

void MainWindow::put_chain_row(const ChainRow& r) {
    auto* chain_area = chain_dock_->dockAreaWidget();
    if (!chain_area || r.areas.isEmpty()) return;
    // Each area's first window beside the previous one (outwards from the chain), the rest as its tabs.
    auto add_area = [this](const ChainRowArea& ra, ads::DockWidgetArea side, ads::CDockAreaWidget* rel) {
        if (ra.docks.isEmpty()) return rel;
        auto* a = docks_->addDockWidget(side, ra.docks[0], rel);
        for (int k = 1; k < ra.docks.size(); ++k) docks_->addDockWidgetTabToArea(ra.docks[k], a);
        return a;
    };
    for (auto* d : r.areas[r.chain_at].docks) docks_->addDockWidgetTabToArea(d, chain_area);
    ads::CDockAreaWidget* rel = chain_area;
    for (int i = r.chain_at + 1; i < r.areas.size(); ++i) rel = add_area(r.areas[i], ads::RightDockWidgetArea, rel);
    rel = chain_area;
    for (int i = r.chain_at - 1; i >= 0; --i) rel = add_area(r.areas[i], ads::LeftDockWidgetArea, rel);
    for (const auto& ra : r.areas)
        for (int k = 0; k < ra.docks.size(); ++k) ra.docks[k]->toggleView(ra.open[k]);
    for (const auto& ra : r.areas)
        if (ra.current && !ra.current->isClosed()) ra.current->setAsCurrentTab();
    if (r.widths.size() == r.areas.size())
        QTimer::singleShot(0, this, [this, widths = r.widths] {  // once the row has its geometry
            auto* a = chain_dock_->dockAreaWidget();
            auto* row = a ? qobject_cast<ads::CDockSplitter*>(a->parentWidget()) : nullptr;
            if (row && row->orientation() == Qt::Horizontal && row->count() == widths.size()) row->setSizes(widths);
        });
}

void MainWindow::restack_chain(int height, double panel_share) {
    const bool open = !chain_dock_->isClosed();
    const ChainRow row = take_chain_row();
    docks_->removeDockWidget(chain_dock_);
    dock_chain_below_charts(panel_share);
    chain_dock_->toggleView(open);
    put_chain_row(row);
    if (height > 0) QTimer::singleShot(0, this, [this, height] { set_chain_height(height); });
}

void MainWindow::set_chain_height(int height) {
    // The chain (with the companions in its row) keeps its height; the charts above it always keep at least
    // half the column.
    QWidget* slot = chain_slot();
    auto* s = slot ? qobject_cast<ads::CDockSplitter*>(slot->parentWidget()) : nullptr;
    if (!s || s->orientation() != Qt::Vertical || s->count() < 2) return;
    QList<int> sizes = s->sizes();
    const int at = s->indexOf(slot);
    int total = 0;
    for (int v : sizes) total += v;
    if (total <= 0 || at < 0) return;
    const int chain = std::clamp(height, std::min(kChainDockedMin, total / 2), total / 2);
    const int rest = total - sizes[at];
    for (int i = 0; i < sizes.size(); ++i)
        if (i != at) sizes[i] = rest > 0 ? int(qint64(sizes[i]) * (total - chain) / rest) : (total - chain) / (sizes.size() - 1);
    sizes[at] = chain;
    s->setSizes(sizes);
}

void MainWindow::apply_layout_preset(const QString& preset) {
    show_view(View::Charts);
    static const QHash<QString, int> counts = {{"1", 1}, {"2 side by side", 2}, {"2 stacked", 2}, {"2x2", 4}, {"1+2", 3},
                                               {"1+3", 4}, {"2x3", 6}, {"2x4", 8}};
    const int n = counts.value(preset, 1);
    QVector<ads::CDockWidget*> ds;
    for (auto* d : chart_docks_) ds << d;
    QStringList symbols;
    for (auto* w : charts_)
        if (w->instrument().valid()) symbols << w->instrument().symbol();
    while (ds.size() < n) {
        auto* w = new_chart_window(symbols.isEmpty() ? QString() : symbols[ds.size() % symbols.size()]);
        if (!w) break;
        ds << chart_docks_.value(w->id());
    }
    // A chain docked under the charts stays under all of them: it leaves while they are rebuilt and
    // comes back below the new grid at the same height.
    // Its companions (Orders beside it, say) leave and come back with it.
    const bool restack = chain_below_charts();
    const bool chain_was_open = !chain_dock_->isClosed();
    const int chain_height = restack && chain_slot()->isVisible() ? chain_slot()->height() : 0;
    ChainRow chain_row;
    if (restack) {
        chain_row = take_chain_row();
        docks_->removeDockWidget(chain_dock_);
    }
    for (auto* d : ds) docks_->removeDockWidget(d);
    QVector<ads::CDockAreaWidget*> areas;
    auto add = [&](int i, ads::DockWidgetArea where, ads::CDockAreaWidget* rel) {
        if (i >= ds.size()) return static_cast<ads::CDockAreaWidget*>(nullptr);
        return docks_->addDockWidget(where, ds[i], rel);
    };
    ads::CDockAreaWidget* a0 = add(0, ads::LeftDockWidgetArea, nullptr);
    if (preset == "1") {
        for (int i = 1; i < ds.size(); ++i) docks_->addDockWidgetTabToArea(ds[i], a0);
    } else if (preset == "2 side by side") {
        add(1, ads::RightDockWidgetArea, a0);
    } else if (preset == "2 stacked") {
        add(1, ads::BottomDockWidgetArea, a0);
    } else if (preset == "2x2") {
        auto* a1 = add(1, ads::RightDockWidgetArea, a0);
        add(2, ads::BottomDockWidgetArea, a0);
        add(3, ads::BottomDockWidgetArea, a1);
    } else if (preset == "1+2") {
        auto* a1 = add(1, ads::RightDockWidgetArea, a0);
        add(2, ads::BottomDockWidgetArea, a1);
    } else if (preset == "1+3") {
        auto* a1 = add(1, ads::RightDockWidgetArea, a0);
        auto* a2 = add(2, ads::BottomDockWidgetArea, a1);
        add(3, ads::BottomDockWidgetArea, a2);
    } else if (preset == "2x3") {
        auto* a1 = add(1, ads::RightDockWidgetArea, a0);
        auto* a2 = add(2, ads::RightDockWidgetArea, a1);
        add(3, ads::BottomDockWidgetArea, a0);
        add(4, ads::BottomDockWidgetArea, a1);
        add(5, ads::BottomDockWidgetArea, a2);
    } else if (preset == "2x4") {
        auto* a1 = add(1, ads::RightDockWidgetArea, a0);
        auto* a2 = add(2, ads::RightDockWidgetArea, a1);
        auto* a3 = add(3, ads::RightDockWidgetArea, a2);
        add(4, ads::BottomDockWidgetArea, a0);
        add(5, ads::BottomDockWidgetArea, a1);
        add(6, ads::BottomDockWidgetArea, a2);
        add(7, ads::BottomDockWidgetArea, a3);
    }
    for (int i = n; i < ds.size(); ++i) docks_->addDockWidgetTabToArea(ds[i], a0);
    if (restack) {
        dock_chain_below_charts();
        chain_dock_->toggleView(chain_was_open);
        put_chain_row(chain_row);
    }
    // Every window in the preset gets the same size, and the side panels (watchlist, portfolio...)
    // a narrow column; done once the docks have their geometry.
    QTimer::singleShot(0, this, [this, chain_height] {
        size_side_panels(kSidePanelShare);
        equalise_chart_splitters();
        if (chain_height > 0) set_chain_height(chain_height);
    });
    schedule_save();
}

std::pair<ads::CDockSplitter*, int> MainWindow::side_panel_place() const {
    // The nearest horizontal splitter above the watchlist's area that also holds a chart window.
    ads::CDockAreaWidget* area = watchlist_dock_ && !watchlist_dock_->isClosed() ? watchlist_dock_->dockAreaWidget() : nullptr;
    if (!area) return {nullptr, -1};
    auto has_chart = [this](QWidget* w) {
        // Named: ranging over `findChildren() << x` would iterate a destroyed temporary.
        const auto areas = w->findChildren<ads::CDockAreaWidget*>() << qobject_cast<ads::CDockAreaWidget*>(w);
        for (auto* a : areas)
            if (a)
                for (auto* d : a->dockWidgets())
                    if (chart_docks_.value(d->objectName()) == d) return true;
        return false;
    };
    QWidget* child = area;
    for (QWidget* w = area->parentWidget(); w; child = w, w = w->parentWidget()) {
        auto* s = qobject_cast<ads::CDockSplitter*>(w);
        if (!s || s->orientation() != Qt::Horizontal) continue;
        const int panel = s->indexOf(child);
        bool charts_beside = false;
        for (int i = 0; i < s->count(); ++i)
            if (i != panel && !s->widget(i)->isHidden() && has_chart(s->widget(i))) charts_beside = true;
        if (panel >= 0 && charts_beside) return {s, panel};
    }
    return {nullptr, -1};
}

void MainWindow::size_side_panels(double share) {
    const auto [s, panel] = side_panel_place();
    if (!s || !s->isVisible()) return;
    QList<int> sizes = s->sizes();
    int total = 0, others = 0;
    for (int i = 0; i < sizes.size(); ++i) {
        total += sizes[i];
        if (i != panel) others += sizes[i];
    }
    if (total <= 0) return;
    const int want = std::max(qRound(total * share), s->widget(panel)->minimumSizeHint().width());
    const int rest = total - want;
    for (int i = 0; i < sizes.size(); ++i)
        if (i != panel) sizes[i] = others > 0 ? int(qint64(sizes[i]) * rest / others) : rest / std::max(1, int(sizes.size()) - 1);
    sizes[panel] = want;
    s->setSizes(sizes);
}

void MainWindow::equalise_chart_splitters() {
    // A splitter child counts as a chart cell when every dock widget inside it is a chart window.
    // Chart cells in one splitter share the space they occupy equally; other docks (panel windows,
    // script editor) keep their size. Nested splitters are handled outer first, so a 2x2 grid
    // gets equal columns and then equal rows in each column.
    auto chart_only = [this](QWidget* w) {
        const auto areas = w->findChildren<ads::CDockAreaWidget*>() << qobject_cast<ads::CDockAreaWidget*>(w);
        bool any = false;
        for (auto* a : areas) {
            if (!a) continue;
            for (auto* d : a->dockWidgets()) {
                if (!chart_docks_.contains(d->objectName()) || chart_docks_.value(d->objectName()) != d) return false;
                any = true;
            }
        }
        return any;
    };
    QList<ads::CDockSplitter*> splitters = docks_->findChildren<ads::CDockSplitter*>();
    // Outer splitters first (parents before children).
    std::stable_sort(splitters.begin(), splitters.end(), [](QWidget* a, QWidget* b) {
        auto depth = [](QWidget* w) {
            int d = 0;
            for (; w; w = w->parentWidget()) ++d;
            return d;
        };
        return depth(a) < depth(b);
    });
    for (auto* s : splitters) {
        QList<int> sizes = s->sizes();
        int total = 0, cells = 0;
        for (int i = 0; i < s->count(); ++i)
            if (s->widget(i)->isVisible() && chart_only(s->widget(i))) {
                total += sizes[i];
                ++cells;
            }
        if (cells < 2) continue;
        int k = 0;
        for (int i = 0; i < s->count(); ++i)
            if (s->widget(i)->isVisible() && chart_only(s->widget(i))) {
                sizes[i] = total / cells + (k < total % cells ? 1 : 0);
                ++k;
            }
        s->setSizes(sizes);
    }
}

ScriptEditor* MainWindow::script_editor() {
    if (!editor_) {
        editor_ = new ScriptEditor(ctx_);
        editor_dock_ = new ads::CDockWidget("Script editor");
        editor_dock_->setObjectName("script-editor");
        editor_dock_->setWidget(editor_);
        keep_docked_if_needed(editor_dock_);
        docks_->addDockWidget(ads::BottomDockWidgetArea, editor_dock_);
        connect(ctx_.builds, &scripting::BuildService::finished, editor_, &ScriptEditor::build_finished);
        connect(ctx_.builds, &scripting::BuildService::output, editor_, &ScriptEditor::build_output);
    }
    return editor_;
}

void MainWindow::open_script(const QString& script_id) {
    show_view(View::Charts);
    script_editor()->open_script(script_id);
    editor_dock_->toggleView(true);
    editor_dock_->raise();
}

void MainWindow::set_build_status(const QString& s) { build_label_->setText(s); }

void MainWindow::schedule_save() {
    if (!restoring_) save_timer_.start();
}

void MainWindow::save_workspace(const QString& name) {
    QJsonArray windows;
    for (auto* w : charts_) windows.append(w->state());
    QJsonObject ws{{"schema", "swa_workspace_v1"},
                   {"version", 1},
                   {"ads", QString::fromLatin1(docks_->saveState().toBase64())},
                   {"windows", windows},
                   {"active", active_ ? active_->id() : QString()},
                   {"watchlist", watchlist_->state()},
                   {"portfolio", portfolio_->state()},
                   {"orders", orders_ ? orders_->state() : QJsonObject()},
                   {"chain", chain_->state()},
                   {"geometry", QString::fromLatin1(saveGeometry().toBase64())}};
    if (history_) ws.insert("trade_history", history_->state());
    // Workspaces never contain market data (design §3.4).
    ctx_.user->save_workspace(name, ws);
}

void MainWindow::restore_workspace(const QString& name) {
    show_view(View::Charts);  // the dock layout is restored while it is shown
    auto ws = ctx_.user->workspace(name);
    restoring_ = true;
    for (auto* d : QList<ads::CDockWidget*>(chart_docks_.values())) d->closeDockWidget();
    charts_.clear();
    chart_docks_.clear();
    if (!ws || ws->value("windows").toArray().isEmpty()) {
        // First run: one chart window with a sensible default, linked (Red) to the watchlist and
        // portfolio, so a clicked symbol has a visible destination.
        const QString first = ctx_.demo ? "DEMO1" : "AAPL";  // US symbols, no exchange suffix
        auto* w = new_chart_window(first);
        if (w && !w->instrument().valid())
            if (auto in = ctx_.master->resolve(first)) w->set_instrument(*in);
        if (w) w->set_link_group(kDefaultLinkGroup);
        watchlist_->set_link_group(kDefaultLinkGroup);
        portfolio_->set_link_group(kDefaultLinkGroup);
        chain_->set_link_group(kDefaultLinkGroup);
        if (w && w->instrument().valid()) chain_->follow(w->instrument());
        restoring_ = false;
        return;
    }
    for (const auto& v : ws->value("windows").toArray()) {
        const auto o = v.toObject();
        if (auto* w = new_chart_window({}, o["id"].toString())) w->restore(o);
    }
    const QByteArray ads_state = QByteArray::fromBase64(ws->value("ads").toString().toLatin1());
    // The dock layout places and opens or closes each panel window. A layout saved before the
    // panels were separate windows (one "Side panel") does not mention them, and the docking
    // library would unassign windows it does not find (losing their tabs). Take those out of the
    // dock manager while the layout is restored, then put them back in their default places.
    QVector<ads::CDockWidget*> unplaced;
    for (auto* d : panel_docks())
        if (!ads_state.isEmpty() && !ads_state.contains(d->objectName().toLatin1())) {
            unplaced << d;
            docks_->removeDockWidget(d);
        }
    // A layout from before the Option Chain window: keep the chain out while it is restored, then
    // register it again, closed and not yet placed.
    chain_placed_ = !ads_state.isEmpty() && ads_state.contains(chain_dock_->objectName().toLatin1());
    if (!ads_state.isEmpty() && !chain_placed_) docks_->removeDockWidget(chain_dock_);
    if (!ads_state.isEmpty() && docks_->restoreState(ads_state)) default_heights_due_ = false;
    if (!floating_supported()) {  // a layout saved with floating windows, opened on native Wayland: dock them
        for (auto* f : docks_->floatingWidgets())
            for (auto* d : f->dockWidgets()) {
                const bool closed = d->isClosed();
                if (d == chain_dock_) {
                    dock_chain_below_charts();
                } else {
                    docks_->addDockWidget(ads::RightDockWidgetArea, d);
                }
                if (closed) d->toggleView(false);
            }
    }
    if (!ads_state.isEmpty() && !chain_placed_) {
        docks_->addDockWidget(ads::BottomDockWidgetArea, chain_dock_);
        chain_dock_->toggleView(false);
    }
    restoreGeometry(QByteArray::fromBase64(ws->value("geometry").toString().toLatin1()));
    if (!unplaced.isEmpty()) {
        dock_panels_default(unplaced);
        if (!ws->value("side_panel").toBool(true))  // the old side panel was hidden
            for (auto* d : unplaced) d->toggleView(false);
    }
    watchlist_->restore(ws->value("watchlist").toObject());
    portfolio_->restore(ws->value("portfolio").toObject());
    if (orders_) orders_->restore(ws->value("orders").toObject());
    chain_->restore(ws->value("chain").toObject());
    if (history_) history_->restore(ws->value("trade_history").toObject());
    // Once the docks have their geometry (before the window is first shown, every size reads 0).
    QTimer::singleShot(0, this, &MainWindow::settle_restored_chain);
    if (auto* w = charts_.value(ws->value("active").toString())) active_ = w;
    restoring_ = false;
}

void MainWindow::settle_restored_chain() {
    // A saved layout keeps where the docked chain was: never opened, it is under the side panels too, and an earlier
    // build could leave it there. Docked, it goes back below the charts (opening it does not move it again).
    auto* container = chain_dock_->dockContainer();
    const bool floating = chain_dock_->isFloating() || (container && container->isFloating());
    if (chain_placed_ && !floating && !chart_docks_.isEmpty() && !chain_below_charts()) {
        // The side panels keep the width they were saved with.
        double share = kSidePanelShare;
        if (const auto [s, panel] = side_panel_place(); s) {
            const QList<int> sizes = s->sizes();
            const int total = std::accumulate(sizes.begin(), sizes.end(), 0);
            if (total > 0 && sizes[panel] > 0) share = double(sizes[panel]) / total;
        }
        auto* area = chain_dock_->dockAreaWidget();
        restack_chain(!chain_dock_->isClosed() && area ? area->height() : 0, share);
    }
    QTimer::singleShot(0, this, [this] { ensure_chain_usable(); });  // a chain restored open at an unusable size
}

void MainWindow::closeEvent(QCloseEvent* e) {
    save_workspace();
    QMainWindow::closeEvent(e);
}

}  // namespace swa::ui
