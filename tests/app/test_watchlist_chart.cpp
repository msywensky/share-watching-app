// SPDX-License-Identifier: Apache-2.0
// The chart in the watchlist (watchlist chart plan W2, decision 0022): ui::WatchlistChart under WatchlistPanel's table. One
// chart of the current row (an option row: its underlying), with the default setup's indicators, read-only, and never a
// trade, an order line or a bracket.
#include <catch_amalgamated.hpp>

#include <DockAreaWidget.h>
#include <DockManager.h>
#include <DockWidget.h>

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHeaderView>
#include <QJsonArray>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QSplitter>
#include <QSplitterHandle>
#include <QTabBar>
#include <QTableView>
#include <QToolButton>

#include <mutex>

#include "test_support.hpp"
#include "trades_rig.hpp"
#include "trading_rig.hpp"

#include "chart/chart_view.hpp"
#include "demo/demo.hpp"
#include "options/options.hpp"
#include "trades/trade_history.hpp"
#include "ui/app_context.hpp"
#include "ui/chart_window.hpp"
#include "ui/main_window.hpp"
#include "ui/panels.hpp"
#include "ui/symbol_header.hpp"
#include "ui/watchlist_analysis.hpp"
#include "ui/watchlist_chart.hpp"
#include "ui/watchlist_details.hpp"

using namespace swa_test;
using swa::market::OrderType;
using swa::orders::BracketDraft;
using trades::TradeHistoryService;
using View = ui::MainWindow::View;

namespace {

// 5-minute (or the asked resolution's) bars for every fetch, and a record of what was asked.
struct CountingHistory final : market::IHistoryProvider {
    std::mutex mu;
    QStringList codes;
    QVector<QPair<Millis, Millis>> ranges;
    QString id() const override { return "test"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    QString feed(const Instrument&) const override { return "test"; }
    void fetch(const Instrument& in, SourceInterval iv, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        {
            std::lock_guard l(mu);
            codes << in.code;
            ranges << qMakePair(from, to);
        }
        market::FetchResult r;
        const Millis step = Millis(source_minutes(iv)) * 60000;
        for (Millis t = std::max(from, to - 2 * 86400000LL) / step * step; t + step <= to; t += step) r.bars.push_back(bar(t, 10, 11, 9, 10.5, 100, step));
        done(std::move(r));
    }
    QStringList asked() {
        std::lock_guard l(mu);
        return codes;
    }
    QVector<QPair<Millis, Millis>> asked_ranges() {
        std::lock_guard l(mu);
        return ranges;
    }
    void clear() {
        std::lock_guard l(mu);
        codes.clear();
        ranges.clear();
    }
};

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

Instrument make_stock(market::InstrumentMaster& m, const QString& code, bool synthetic = false) {
    Instrument in;
    in.code = code;
    in.name = code + " Synthetic Inc";
    in.exchange = "US";
    in.currency = "USD";
    in.synthetic = synthetic;
    in.id = m.ensure(in);
    return in;
}

// A default setup's layers, as Save ▸ Save as default writes them: Chart, Volume, and an indicator layer of `items`.
QJsonObject item_json(const QString& id, const QString& script, int pane = 0, const QJsonObject& inputs = {}) {
    return QJsonObject{{"id", id}, {"name", id}, {"script", script}, {"pane", pane}, {"inputs", inputs}};
}

QJsonArray setup_layers(const QJsonArray& items, const QJsonArray& more = {}) {
    QJsonArray a{QJsonObject{{"id", "chart"}, {"kind", "chart"}, {"name", "Chart"}},
                 QJsonObject{{"id", "volume"}, {"kind", "volume"}, {"name", "Volume"}, {"z", -10}},
                 QJsonObject{{"id", "ind"}, {"kind", "indicator"}, {"name", "Indicators"}, {"items", items}}};
    for (const auto& v : more) a.append(v);
    return a;
}

void save_default(store::UserStore& user, const QJsonArray& layers, const QJsonObject& chart = {}) {
    QJsonObject o{{"schema", "swa_setup_v1"}, {"layers", layers}};
    if (!chart.isEmpty()) o["chart"] = chart;
    user.save_layout_template(QString(), o);
}

QStringList kinds(const QVector<chart::LayerState>& ls) {
    QStringList out;
    for (const auto& l : ls) out << chart::layer_kind_name(l.kind);
    return out;
}

QStringList menu_texts(QMenu& m) {
    QStringList out;
    for (auto* a : m.actions())
        if (!a->isSeparator()) out << a->text();
    return out;
}

// The view redrawn in full, and what it logged doing so.
QStringList render(chart::ChartView* v) {
    v->set_render_log(true);
    v->invalidate();
    (void)v->grab();
    return v->render_log();
}

QToolButton* button(QWidget& w, const QString& text) {
    for (auto* b : w.findChildren<QToolButton*>())
        if (b->text() == text) return b;
    return nullptr;
}

// Drags the splitter's handle by `dy` (as the user does: the splitter reports splitterMoved).
void drag_handle(QSplitter* s, int dy) {
    auto* h = s->handle(1);
    REQUIRE(h);
    const QPoint at = h->rect().center();
    auto send = [&](QEvent::Type type, QPoint local, Qt::MouseButtons held) {
        QMouseEvent e(type, QPointF(local), QPointF(h->mapToGlobal(local)), Qt::LeftButton, held, Qt::NoModifier);
        QApplication::sendEvent(h, &e);
    };
    send(QEvent::MouseButtonPress, at, Qt::LeftButton);
    send(QEvent::MouseMove, at + QPoint(0, dy / 2), Qt::LeftButton);
    send(QEvent::MouseMove, at + QPoint(0, dy), Qt::LeftButton);
    send(QEvent::MouseButtonRelease, at + QPoint(0, dy), Qt::NoButton);
    spin(20);
}

// Opens the table's right-click menu on `row` and picks the item `text`.
// Returns whether it was picked. Its timers go with the call (a context object): none fires in a later test case.
bool pick_row_menu(ui::WatchlistPanel& p, int row, const QString& text) {
    bool picked = false;
    QObject scope;
    QTimer::singleShot(50, &scope, [&] {
        auto* m = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!m) return;
        for (auto* a : m->actions())
            if (a->text() == text) {
                m->setActiveAction(a);
                picked = true;
            }
        QKeyEvent press(QEvent::KeyPress, picked ? Qt::Key_Return : Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(m, &press);
    });
    QTimer::singleShot(3000, &scope, [] {  // never left open, whatever happened
        if (auto* m = QApplication::activePopupWidget()) m->close();
    });
    const QPoint at = p.view()->visualRect(p.model()->index(row, 0)).center();
    Q_EMIT p.view()->customContextMenuRequested(at);
    CHECK(picked);
    spin(20);
    return picked;
}

// A watchlist panel on its own: AAPL, MSFT, SPY and QQQ (its first-run rows), real (not synthetic) stocks.
struct WlRig {
    TempStores s;
    CountingHistory provider;  // before the history service: it may still be asked while that is torn down
    hub::DataHub hub;
    market::MarketCalendar cal{*s.market, SWA_TEST_TZDATA};
    market::InstrumentMaster master{*s.market};
    history::HistoryService hist{*s.market, cal, master, hub};
    history::QuoteService quotes{hub, cal};
    indicators::IndicatorHost host{hist, master, cal, SWA_TEST_TZDATA};
    ui::AppContext ctx;
    Instrument aapl, msft, spy, qqq;
    std::unique_ptr<ui::WatchlistPanel> panel;

    WlRig() {
        ctx.hub = &hub;
        ctx.market = s.market.get();
        ctx.user = s.user.get();
        ctx.calendar = &cal;
        ctx.master = &master;
        ctx.history = &hist;
        ctx.quotes = &quotes;
        ctx.indicators = &host;
        ctx.demo = false;
        aapl = make_stock(master, "AAPL");
        msft = make_stock(master, "MSFT");
        spy = make_stock(master, "SPY");
        qqq = make_stock(master, "QQQ");
    }
    ~WlRig() {
        panel.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    ui::WatchlistPanel& make(bool chart_on = false, QSize size = {360, 640}) {
        panel = std::make_unique<ui::WatchlistPanel>(ctx);
        panel->resize(size);
        panel->show();
        spin(30);
        REQUIRE(panel->model()->rows().size() == 4);
        if (chart_on) panel->set_chart_on(true);
        spin(30);
        return *panel;
    }
    ui::WatchlistChart& chart() { return *panel->chart(); }
    void select(int row) { panel->view()->setCurrentIndex(panel->model()->index(row, 0)); }
    // The row delay, then until the chart has the current row (or none): a fixed wait alone can be short under load.
    void settle() {
        spin(ui::WatchlistPanel::kChartRowDelayMs + 20);
        (void)wait_until([&] {
            const auto cur = panel->view()->currentIndex();
            const auto& rows = panel->model()->rows();
            if (!cur.isValid() || cur.row() >= int(rows.size())) return !chart().row_instrument().valid();
            return chart().row_instrument().id == rows[cur.row()]->in.id;
        }, 2000);
        spin(20);
    }
    int row_of(const QString& symbol) const {
        const auto& rows = panel->model()->rows();
        for (int r = 0; r < int(rows.size()); ++r)
            if (rows[r]->item.symbol == symbol) return r;
        return -1;
    }
    QString key(const Instrument& in) const { return QString::number(in.id); }
    // `n` daily bars in the cache for `in`, ending on 2026-03-27.
    void daily_bars(const Instrument& in, int n) {
        QVector<BarRec> bars;
        QDate d(2026, 3, 27);
        while (bars.size() < n) {
            if (d.dayOfWeek() <= 5) {
                const double c = 100 + (n - bars.size()) * 0.3 + (bars.size() % 4);
                bars.prepend(bar(utc(d.year(), d.month(), d.day()), c, c + 1, c - 1, c + 0.5, 1000, 86400000LL));
            }
            d = d.addDays(-1);
        }
        s.market->write_bars(hist.series_id(in, SourceInterval::D1), bars);
    }
};

// A main window, with a trade history (no fills) so the Trade history view exists.
struct WinRig : TradesRig {
    CountingHistory provider;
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
    Instrument aapl, msft, spy, qqq;

    WinRig() {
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
        aapl = make_stock(im, "AAPL");
        msft = make_stock(im, "MSFT");
        spy = make_stock(im, "SPY");
        qqq = make_stock(im, "QQQ");
        svc = std::make_unique<TradeHistoryService>(std::make_unique<RowsSource>(&rows), env(), &hub);
        ctx.trade_history = svc.get();
        win = std::make_unique<ui::MainWindow>(ctx);
    }
    ~WinRig() {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        win.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    // A shown window (one chart), its watchlist's chart on.
    ui::WatchlistPanel& start(bool chart_on = true) {
        win->resize(1400, 900);
        win->restore_workspace("none");
        win->show();
        spin(50);
        auto* wl = win->watchlist();
        REQUIRE(wl);
        REQUIRE(wl->model()->rows().size() == 4);
        if (chart_on) wl->set_chart_on(true);
        spin(50);
        return *wl;
    }
    ui::WatchlistChart& chart() { return *win->watchlist()->chart(); }
};

BracketDraft bracket_of(TradeRig& rig, double qty, double entry, double target, double stop) {
    BracketDraft d;
    d.entry = rig.request(TradeRig::stock(), Side::Buy, qty, entry);
    d.target_price = target;
    d.stop_type = OrderType::Stop;
    d.stop_price = stop;
    return d;
}

void send_bracket(TradeRig& rig, const BracketDraft& d) {
    QVector<Issue> list;
    auto c = rig.svc->confirm_bracket(d, {}, &list);
    REQUIRE(c);
    rig.svc->submit_bracket(*c);
}

// The demo broker with fills and a working bracket on DEMO1, a chart window on DEMO1 and the watchlist (DEMO1 only).
struct TradingRig : TradesRig {
    TradeRig rig;
    market::InstrumentMaster im{*stores.market};
    history::HistoryService hist{*stores.market, cal, im, rig.hub};
    history::QuoteService quotes{rig.hub, cal};
    indicators::IndicatorHost host{hist, im, cal, SWA_TEST_TZDATA};
    QTemporaryDir tmp;
    scripting::BuildService builds{tmp.path() + "/sdk", tmp.path() + "/builds"};
    options::OptionChainService chain{rig.hub, im, cal, nullptr, [] { return now_ms(); }};
    std::unique_ptr<TradeHistoryService> svc;
    ui::AppContext ctx;
    std::unique_ptr<ui::MainWindow> win;
    Instrument demo1;

    TradingRig() {
        now = now_ms();
        master.insert("DEMO1", {InstrumentKind::Stock, 1, {}});
        login.insert("demo/DEMO001", market::PaperFlag::Paper);
        demo1 = TradeRig::stock();
        demo1.id = im.ensure(demo1);
        ctx.hub = &rig.hub;
        ctx.market = stores.market.get();
        ctx.user = rig.user.get();  // the journal's store, as in the app
        ctx.calendar = &cal;
        ctx.master = &im;
        ctx.history = &hist;
        ctx.quotes = &quotes;
        ctx.indicators = &host;
        ctx.builds = &builds;
        ctx.chain = &chain;
        ctx.option_capacity = [] { return 12; };
        ctx.orders = rig.svc.get();
        ctx.open_ticket = [](const ui::TicketRequest&) {};
        ctx.demo = true;
        rig.user->set_setting("chart_trades_account", "demo/DEMO001");
        svc = std::make_unique<TradeHistoryService>(std::make_unique<trades::JournalFillSource>(*rig.journal), env(), &rig.hub);
        svc->set_include_demo(true);  // as main.cpp does in --demo: the demo broker's account is listed
        QObject::connect(rig.svc.get(), &orders::OrderService::executions_changed, svc.get(), &TradeHistoryService::on_executions_changed);
        ctx.trade_history = svc.get();
        win = std::make_unique<ui::MainWindow>(ctx);
    }
    ~TradingRig() {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        win.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    // 5-minute bars up to the next bar after now: the fills (at the wall clock) fall on them.
    static BarSeriesPtr bars_to_now() {
        auto s = std::make_shared<BarSeries>();
        const Millis step = 300000;
        const Millis last = now_ms() / step * step + step;
        for (int k = 59; k >= 0; --k) s->bars.push_back(bar(last - k * step, 10.0, 10.5, 9.5, 10.1, 1000, step));
        s->interval = Interval::M5;
        return s;
    }
};

}  // namespace

// ================================================================ following the watchlist
TEST_CASE("the watchlist's chart is off until switched on, and then shows the current row's symbol", "[watchlist][chart]") {
    WlRig r;
    auto& p = r.make();
    CHECK_FALSE(p.chart_on());
    CHECK_FALSE(p.chart_button()->isChecked());
    CHECK_FALSE(r.chart().isVisible());
    CHECK_FALSE(r.chart().is_on());
    CHECK(r.hist.open_instruments().isEmpty());

    // Switched on with no row selected: the first row.
    p.set_chart_on(true);
    CHECK(r.chart().isVisible());
    CHECK(r.chart().instrument().id == r.aapl.id);
    CHECK(p.view()->currentIndex().row() == 0);
    CHECK(r.chart().header_symbol() == "AAPL");
    CHECK(r.chart().header_name() == "AAPL Synthetic Inc");
    CHECK(r.hist.open_instruments() == QSet<InstrumentId>{r.aapl.id});

    // A click or an arrow key: shown once the current row stops changing (D2).
    r.select(2);
    spin(60);
    CHECK(r.chart().instrument().id == r.aapl.id);
    r.settle();
    CHECK(r.chart().instrument().id == r.spy.id);
    CHECK(r.chart().header_symbol() == "SPY");
    CHECK(r.hist.open_instruments() == QSet<InstrumentId>{r.spy.id});  // one series at a time

    // An arrow key moves the current row too.
    QKeyEvent down(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
    QApplication::sendEvent(p.view(), &down);
    r.settle();
    CHECK(r.chart().instrument().id == r.qqq.id);

    // A double-click still sends the row to the linked charts.
    int sent = 0;
    QObject::connect(&p, &ui::WatchlistPanel::open_symbol, [&](const Instrument& in, bool) { sent += in.id == r.qqq.id; });
    Q_EMIT p.view()->doubleClicked(p.model()->index(3, 0));
    CHECK(sent == 1);
}

TEST_CASE("an option row's chart shows its underlying and says so, or why there is none", "[watchlist][chart]") {
    WlRig r;
    auto& p = r.make(true);
    Instrument call;
    call.code = "AAPL261218C00250000";
    call.kind = InstrumentKind::Option;
    call.exchange = "USOPT";
    call.currency = "USD";
    call.multiplier = 100;
    call.option_root = "AAPL";
    call.underlying = r.aapl.id;
    call.expiry = QDate(2026, 12, 18);
    call.strike = 250;
    call.right = 'C';
    call.id = r.master.ensure(call);
    p.add_symbol(call);
    r.select(r.row_of(call.code));
    r.settle();
    CHECK(r.chart().instrument().id == r.aapl.id);
    CHECK(r.chart().row_instrument().id == call.id);
    CHECK(r.chart().header_symbol() == "AAPL");
    CHECK(r.chart().header_name() == "underlying of AAPL 18 Dec 26 250 C");
    CHECK(r.hist.open_instruments() == QSet<InstrumentId>{r.aapl.id});  // never a chart of the contract

    // An option whose underlying isn't known (the panel finds none): no chart, and the chart says why.
    r.chart().show_row(call, Instrument{});
    CHECK_FALSE(r.chart().instrument().valid());
    CHECK(r.hist.open_instruments().isEmpty());
    CHECK(r.chart().view()->empty_hint() == "No chart for AAPL 18 Dec 26 250 C: its underlying stock isn't known");
    CHECK(r.chart().header_symbol() == "AAPL 18 Dec 26 250 C");
    CHECK_FALSE(r.chart().holds_demand());
}

TEST_CASE("ten row changes within 100 ms open one series and attach the indicators once, for the last row", "[watchlist][chart]") {
    WlRig r;
    r.hist.set_provider(&r.provider);
    save_default(*r.s.user, setup_layers({item_json("ma", "swa.not-built")}));
    const QString uid = QString(ui::WatchlistChart::kStudyPrefix) + ":ma";
    // The symbols the host's study has run on (it also retries a failed study itself when new bars come).
    QSet<InstrumentId> studied;
    QObject::connect(&r.host, &indicators::IndicatorHost::status_changed, [&](const QString& layer) {
        if (layer == uid)
            if (const auto* st = r.host.study(uid)) studied.insert(st->context.instrument.id);
    });
    auto& p = r.make(true);
    REQUIRE(wait_until([&] { return r.provider.asked().contains("AAPL"); }, 3000));
    CHECK(r.chart().study_attaches() == 1);
    CHECK(studied == QSet<InstrumentId>{r.aapl.id});
    spin(100);
    r.provider.clear();
    studied.clear();
    const int attaches = r.chart().study_attaches();

    for (int k : {1, 2, 3, 0, 1, 2, 3, 0, 1, 2}) {
        r.select(k);
        spin(8);
    }
    CHECK(r.chart().instrument().id == r.aapl.id);  // nothing yet
    r.settle();
    CHECK(r.chart().instrument().id == r.spy.id);
    REQUIRE(wait_until([&] { return !r.provider.asked().isEmpty(); }, 3000));
    spin(100);
    for (const auto& code : r.provider.asked()) CHECK(code == "SPY");
    CHECK(r.chart().study_attaches() == attaches + 1);
    CHECK(studied == QSet<InstrumentId>{r.spy.id});  // never an intermediate row
    REQUIRE(r.host.study(uid));
    CHECK(r.host.study(uid)->context.instrument.id == r.spy.id);
    CHECK(r.hist.open_instruments() == QSet<InstrumentId>{r.spy.id});
    (void)p;
}

// ================================================================ never trades or brackets
TEST_CASE("the watchlist's chart never shows trades or bracket orders", "[watchlist][chart][trading]") {
    TradingRig t;
    t.win->resize(1400, 900);
    t.win->restore_workspace("none");
    REQUIRE(t.win->chart_windows().size() == 1);
    auto* w = t.win->chart_windows()[0];
    w->set_instrument(t.demo1);
    t.win->show();
    spin(50);
    auto* wl = t.win->watchlist();
    REQUIRE(wl->model()->rows().size() == 1);  // DEMO1 (the other demo symbols aren't in this master)

    // Fills and a working bracket on DEMO1, drawn on the chart window.
    t.rig.send(t.rig.place(TradeRig::stock(), Side::Buy, 10));
    t.rig.wait_position("DEMO1", 10);
    send_bracket(t.rig, bracket_of(t.rig, 5, 9.0, 11.0, 8.5));
    const bool read = wait_until([&] { return t.svc->loaded() && w->trades_on_symbol() > 0; }, 4000);
    if (!read)
        WARN("loaded " << t.svc->loaded() << " leases " << t.svc->leases() << " on symbol " << w->trades_on_symbol() << " fills "
                       << t.rig.journal->read_fills(0, 100).size() << " account " << w->trades_account().toStdString());
    REQUIRE(read);
    auto window_shows_both = [&] {
        w->view()->set_series(TradingRig::bars_to_now(), false);
        (void)w->view()->grab();
        return !w->view()->trade_overlay().marks.isEmpty() && !w->view()->order_overlay().lines.isEmpty();
    };
    REQUIRE(wait_until(window_shows_both, 4000));
    // The default setup holds a Trades layer that is on.
    w->save_default_setup();
    const auto setup = t.rig.user->layout_template(QString());
    REQUIRE(setup);
    bool trades_on = false;
    for (const auto& v : (*setup)["layers"].toArray())
        if (v.toObject()["kind"].toString() == "trades") trades_on = v.toObject()["visible"].toBool(true);
    REQUIRE(trades_on);

    const int leases = t.svc->leases();
    const int windows = t.win->chart_windows().size();
    wl->set_chart_on(true);
    auto& c = *wl->chart();
    REQUIRE(c.instrument().id == t.demo1.id);
    auto shows_none = [&] {
        c.view()->set_series(TradingRig::bars_to_now(), false);
        bool logged = false;
        for (const auto& l : render(c.view())) logged = logged || l.startsWith("trades") || l.startsWith("order");
        CHECK_FALSE(kinds(c.layers()).contains("trades"));
        CHECK_FALSE(kinds(c.view()->layers()).contains("trades"));
        CHECK(c.view()->trade_overlay().marks.isEmpty());
        CHECK(c.view()->trade_overlay().badges.isEmpty());
        CHECK(c.view()->trade_overlay().open_lines.isEmpty());
        CHECK(c.view()->order_overlay().lines.isEmpty());
        CHECK_FALSE(c.view()->bracket_tool());
        CHECK_FALSE(logged);
        CHECK(t.svc->leases() == leases);  // no TradeHistoryService lease
    };
    shows_none();
    CHECK(t.win->chart_windows().size() == windows);
    // Its menu has none of a chart window's trading items (D9).
    auto m = c.make_menu();
    CHECK(menu_texts(*m) == QStringList{"Open in active window", "Open in new window", "Interval\t" + interval_name(c.interval()),
                                        "Chart type\t" + chart::chart_type_name(c.chart_type()), "Volume", "Reset axis"});

    // A new fill and a new bracket: the chart window draws them, the watchlist's chart still nothing.
    const int marks = w->view()->trade_overlay().marks.size();
    const int lines = w->view()->order_overlay().lines.size();
    const auto sold = t.rig.send(t.rig.place(TradeRig::stock(), Side::Sell, 4), {"bracket.exits"});  // acknowledged, as the ticket asks
    INFO("sell: " << sold.message.toStdString());
    t.rig.wait_position("DEMO1", 6);
    send_bracket(t.rig, bracket_of(t.rig, 3, 9.2, 11.5, 8.0));
    REQUIRE(wait_until([&] {
        (void)w->view()->grab();
        return w->view()->trade_overlay().marks.size() > marks && w->view()->order_overlay().lines.size() > lines;
    }, 4000));
    spin(50);
    shows_none();
}

// ================================================================ the default setup
TEST_CASE("the watchlist's chart shows the default setup's indicators on its price pane and in their own, drawn",
          "[watchlist][chart][indicators]") {
    const QString dir = QCoreApplication::applicationDirPath() + "/share/swa/plugins/";
    const QString ma_path = dir + "swa_ma.ntfplugin" SWA_TEST_MODULE_SUFFIX, rsi_path = dir + "swa_rsi.ntfplugin" SWA_TEST_MODULE_SUFFIX;
    if (!QFileInfo::exists(ma_path) || !QFileInfo::exists(rsi_path)) SKIP("the bundled modules are built with the app (target swa_bundle)");
    auto ma = trading::plugin::PluginModule::load(ma_path.toStdString(), trading::plugin::TrustDecision{true, "test"});
    auto rsi = trading::plugin::PluginModule::load(rsi_path.toStdString(), trading::plugin::TrustDecision{true, "test"});
    REQUIRE(ma);
    REQUIRE(rsi);
    WlRig r;
    r.host.set_module_lookup([&](const QString& id) -> std::optional<trading::plugin::PluginModule> {
        if (id == "swa.ma") return ma.value();
        if (id == "swa.rsi") return rsi.value();
        return std::nullopt;
    });
    const auto ind = make_stock(r.master, "INDW", true);
    r.daily_bars(ind, 80);
    save_default(*r.s.user, setup_layers({item_json("ma", "swa.ma", 0, {{"ma_type", "ema"}, {"length", 5}}), item_json("rsi", "swa.rsi", 1)}),
                 QJsonObject{{"type", "kagi"}, {"up", "#ff112233"}});
    // A symbol's own setup is not used.
    r.s.user->save_layout_template("INDW", QJsonObject{{"schema", "swa_setup_v1"}, {"layers", setup_layers({item_json("own", "swa.ma")})}});
    auto& p = r.make();
    p.add_symbol(ind);
    r.chart().set_interval(Interval::D1);
    r.chart().set_chart_type(chart::ChartType::Bars);
    r.select(r.row_of("INDW"));
    p.set_chart_on(true);
    REQUIRE(r.chart().instrument().id == ind.id);
    const QString pre = QString(ui::WatchlistChart::kStudyPrefix) + ":";
    auto computed = [&](const QString& id) {
        const auto* st = r.host.study(pre + id);
        if (!st) return false;
        for (const auto& [k, plot] : st->model.plots)
            if (!plot.values.empty() && std::isfinite(plot.values.back())) return true;
        return false;
    };
    REQUIRE(wait_until([&] { return computed("ma") && computed("rsi"); }, 5000));
    CHECK(r.chart().study_uid("ma") == pre + "ma");
    CHECK_FALSE(r.host.study(pre + "own"));
    CHECK_FALSE(r.host.study("INDW:ma"));  // under the chart's own prefix only
    CHECK(kinds(r.chart().layers()) == QStringList{"chart", "volume", "indicator"});
    // The setup's chart settings, but the chart type stays the watchlist chart's own (D4).
    CHECK(r.chart().view()->config().type == chart::ChartType::Bars);
    CHECK(r.chart().view()->config().up == QColor(0x11, 0x22, 0x33));
    bool price_pane = false, own_pane = false, volume = false;
    for (const auto& l : render(r.chart().view())) {
        price_pane = price_pane || l.startsWith("pane 0 layer ma plot");
        own_pane = own_pane || l.startsWith("pane 1 layer rsi plot");
        volume = volume || l.startsWith("pane 0 volume");
    }
    CHECK(price_pane);
    CHECK(own_pane);
    CHECK(volume);

    // A double-click on a plotted line asks for nothing (D5b). Found with the legend made editable for the search: there,
    // a double-click on the line asks for the item's settings.
    auto* v = r.chart().view();
    int settings = 0;
    QObject::connect(v, &chart::ChartView::item_settings_requested, [&] { ++settings; });
    auto dbl = [&](QPoint at) {
        QMouseEvent e(QEvent::MouseButtonDblClick, QPointF(at), QPointF(v->mapToGlobal(at)), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(v, &e);
    };
    v->set_legend_read_only(false);
    (void)v->grab();
    QPoint on_line;
    for (int x = v->width() / 4; x < v->width() / 2 && on_line.isNull(); x += 3)
        for (int y = 0; y < v->height() && on_line.isNull(); ++y)
            if (v->legend_at(QPoint(x, y)).second == chart::ChartView::LegendPart::None) {
                dbl(QPoint(x, y));
                if (settings > 0) on_line = QPoint(x, y);
            }
    REQUIRE_FALSE(on_line.isNull());
    v->set_legend_read_only(true);
    (void)v->grab();
    settings = 0;
    dbl(on_line);
    CHECK(settings == 0);

    // The menu's Volume hides it, and the setup isn't read again.
    const int reads = r.chart().setup_reads();
    r.chart().set_volume(false);
    volume = false;
    for (const auto& l : render(r.chart().view())) volume = volume || l.startsWith("pane 0 volume");
    CHECK_FALSE(volume);
    CHECK(r.chart().setup_reads() == reads);

    // Switching the chart off detaches its studies and closes its series.
    p.set_chart_on(false);
    CHECK_FALSE(r.host.study(pre + "ma"));
    CHECK_FALSE(r.host.study(pre + "rsi"));
    CHECK(r.hist.open_instruments().isEmpty());
    CHECK_FALSE(r.chart().holds_demand());
}

TEST_CASE("with no default setup the watchlist's chart has Chart and Volume only", "[watchlist][chart]") {
    WlRig r;
    r.make(true);
    CHECK(kinds(r.chart().layers()) == QStringList{"chart", "volume"});
    CHECK(r.chart().chart_type() == chart::ChartType::Candles);
    CHECK(r.chart().interval() == Interval::M5);  // Settings -> Charts' default timeframe (D4)
}

TEST_CASE("the watchlist's chart leaves the default setup's triggers and drawings out", "[watchlist][chart]") {
    WlRig r;
    const QJsonObject trigger{{"id", "trg"},
                              {"kind", "trigger"},
                              {"name", "Triggers"},
                              {"items", QJsonArray{QJsonObject{{"id", "t1"},
                                                               {"name", "Close above 1"},
                                                               {"config", QJsonObject{{"rule", QJsonObject{{"left", "close"}, {"op", ">"}, {"right", 1.0}}}}}}}}};
    const QJsonObject drawings{{"id", "drw"}, {"kind", "drawings"}, {"name", "Drawings"}};
    save_default(*r.s.user, setup_layers({item_json("ma", "swa.not-built")}, {trigger, drawings}));
    r.make(true);
    CHECK(kinds(r.chart().layers()) == QStringList{"chart", "volume", "indicator"});
    CHECK_FALSE(kinds(r.chart().view()->layers()).contains("trigger"));
    const QString pre = QString(ui::WatchlistChart::kStudyPrefix) + ":";
    CHECK(r.host.study(pre + "ma"));
    CHECK_FALSE(r.host.study(pre + "t1"));
    r.chart().view()->set_series(TradingRig::bars_to_now(), false);
    const auto log = render(r.chart().view());
    CHECK_FALSE(log.isEmpty());
    for (const auto& l : log) {
        CHECK_FALSE(l.contains(" trigger "));
        CHECK_FALSE(l.contains(" drawings "));
    }
}

TEST_CASE("the watchlist's chart legend is read-only and a chart window's isn't", "[watchlist][chart]") {
    WlRig r;
    save_default(*r.s.user, setup_layers({item_json("ma", "swa.not-built")}));
    const auto ind = make_stock(r.master, "LEGW", true);
    r.daily_bars(ind, 40);
    auto& p = r.make();
    p.add_symbol(ind);
    r.chart().set_interval(Interval::D1);
    r.select(r.row_of("LEGW"));
    p.set_chart_on(true);
    auto* v = r.chart().view();
    CHECK(v->legend_read_only());
    REQUIRE(wait_until([&] { return r.host.study(r.chart().study_uid("ma")) != nullptr; }, 2000));
    int settings = 0, eye = 0, removed = 0;
    QObject::connect(v, &chart::ChartView::item_settings_requested, [&] { ++settings; });
    QObject::connect(v, &chart::ChartView::item_visibility_toggled, [&] { ++eye; });
    QObject::connect(v, &chart::ChartView::item_remove_requested, [&] { ++removed; });
    // Every part of the legend under the pointer, as last painted.
    auto scan = [&] {
        (void)v->grab();
        QSet<int> parts;
        QPoint text;
        for (int y = 0; y < 140; y += 2)
            for (int x = 0; x < v->width() / 2; x += 2) {
                const auto [item, part] = v->legend_at(QPoint(x, y));
                if (item != "ma") continue;
                parts.insert(int(part));
                if (part == chart::ChartView::LegendPart::Text && text.isNull()) text = QPoint(x, y);
            }
        return std::pair{parts, text};
    };
    auto [parts, text] = scan();
    CHECK(parts == QSet<int>{int(chart::ChartView::LegendPart::Text)});  // no eye, gear or ×
    REQUIRE_FALSE(text.isNull());
    auto click = [&](QEvent::Type type, QPoint at) {
        QMouseEvent e(type, QPointF(at), QPointF(v->mapToGlobal(at)), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(v, &e);
        QMouseEvent up(QEvent::MouseButtonRelease, QPointF(at), QPointF(v->mapToGlobal(at)), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(v, &up);
    };
    click(QEvent::MouseButtonDblClick, text);
    CHECK(settings == 0);

    // The same view not read-only (as every chart window's is) has the buttons, and a double-click asks for settings.
    v->set_legend_read_only(false);
    auto [rw_parts, rw_text] = scan();
    CHECK(rw_parts.contains(int(chart::ChartView::LegendPart::Eye)));
    CHECK(rw_parts.contains(int(chart::ChartView::LegendPart::Settings)));
    CHECK(rw_parts.contains(int(chart::ChartView::LegendPart::Remove)));
    click(QEvent::MouseButtonDblClick, rw_text);
    CHECK(settings == 1);
    v->set_legend_read_only(true);
    CHECK(eye == 0);
    CHECK(removed == 0);
    ui::ChartWindow w(r.ctx, "chart-legend");
    CHECK_FALSE(w.view()->legend_read_only());
}

TEST_CASE("the default setup is read when the chart is switched on and on each save, never on a row change; a save or a "
          "script reload re-attaches",
          "[watchlist][chart]") {
    WinRig r;
    auto& wl = r.start(false);
    CHECK(r.chart().setup_reads() == 0);
    wl.set_chart_on(true);
    CHECK(r.chart().setup_reads() == 1);
    CHECK(kinds(r.chart().layers()) == QStringList{"chart", "volume"});
    for (int k : {1, 2, 3, 0}) {
        wl.view()->setCurrentIndex(wl.model()->index(k, 0));
        spin(ui::WatchlistPanel::kChartRowDelayMs + 60);
    }
    CHECK(r.chart().setup_reads() == 1);

    // Saving a new default setup from a chart window changes the watchlist chart's indicators at once.
    auto* w = r.win->chart_windows()[0];
    // The window's layers as a workspace restores them (Add indicator asks to wait for a script that isn't built).
    w->restore(QJsonObject{{"symbol", "MSFT"}, {"interval", "5m"}, {"link", w->link_group()},
                           {"layers", setup_layers({item_json("ind1", "swa.not-built", 0, {{"length", 3}})})}});
    spin(30);
    const QString item = "ind1";
    const QString uid = r.chart().study_uid(item);
    CHECK_FALSE(r.host.study(uid));
    w->save_default_setup();
    CHECK(r.chart().setup_reads() == 2);
    CHECK(kinds(r.chart().layers()).contains("indicator"));
    CHECK_FALSE(kinds(r.chart().layers()).contains("trades"));
    const auto* st = r.host.study(uid);
    REQUIRE(st);
    CHECK(st->context.instrument.id == r.chart().instrument().id);
    CHECK(st->inputs_json == R"({"length":3})");

    // A rebuilt script re-attaches its items.
    int status = 0;
    QObject::connect(&r.host, &indicators::IndicatorHost::status_changed, [&](const QString& l) { status += l == uid; });
    r.chart().scripts_reloaded("swa.other");
    CHECK(status == 0);
    r.chart().scripts_reloaded("swa.not-built");
    CHECK(status == 1);

    // Off, then on: read again.
    wl.set_chart_on(false);
    CHECK_FALSE(r.host.study(uid));
    w->save_default_setup();  // while off: read when switched on
    CHECK(r.chart().setup_reads() == 2);
    wl.set_chart_on(true);
    CHECK(r.chart().setup_reads() == 3);
    CHECK(r.host.study(uid));
}

// ================================================================ the workspace
TEST_CASE("the watchlist's chart is kept across a workspace save and restore, and finds its row by symbol",
          "[watchlist][chart][workspace]") {
    WinRig r;
    r.hist.set_provider(&r.provider);  // the fetches a restore asks for are counted
    auto& wl = r.start();
    wl.view()->setCurrentIndex(wl.model()->index(2, 0));  // SPY
    spin(ui::WatchlistPanel::kChartRowDelayMs + 80);
    REQUIRE(r.chart().instrument().id == r.spy.id);
    r.chart().set_interval(Interval::H1);
    r.chart().set_chart_type(chart::ChartType::Line);
    r.chart().set_volume(false);
    drag_handle(wl.splitter(), -60);
    const int height = wl.chart_height();
    CHECK(height == r.chart().height());
    const auto state = wl.state()["chart"].toObject();
    CHECK(state["on"].toBool());
    CHECK(state["height"].toInt() == height);
    CHECK(state["interval"].toString() == "1h");
    CHECK(state["type"].toString() == "line");
    CHECK_FALSE(state["volume"].toBool());
    CHECK(state["symbol"].toString() == "SPY");
    r.win->save_workspace("w2");

    // Changed, and SPY's row moved: the restore finds it by its symbol.
    wl.set_chart_on(false);
    r.chart().set_interval(Interval::M5);
    r.chart().set_chart_type(chart::ChartType::Candles);
    r.chart().set_volume(true);
    wl.model()->swap(2, 0);  // SPY first now
    wl.view()->setCurrentIndex(wl.model()->index(3, 0));
    r.win->restore_workspace("w2");
    spin(ui::WatchlistPanel::kChartRowDelayMs + 80);
    CHECK(wl.chart_on());
    CHECK(wl.chart_button()->isChecked());
    CHECK(r.chart().isVisible());
    CHECK(r.chart().instrument().id == r.spy.id);
    CHECK(wl.view()->currentIndex().row() == 0);
    CHECK(r.chart().interval() == Interval::H1);
    CHECK(r.chart().interval_box()->currentText() == "1h");
    CHECK(r.chart().chart_type() == chart::ChartType::Line);
    CHECK_FALSE(r.chart().volume());
    CHECK(wl.chart_height() == height);  // kept, whatever room the restored layout gives the panel
    // The restored dock layout can give the side column less room: the chart then has what is left above the table's
    // minimum (never under 120 px), and gets its height back once there is room.
    const int room = wl.splitter()->height() - wl.splitter()->handleWidth() - wl.view()->minimumHeight();
    CHECK(r.chart().height() == std::max(120, std::min(height, room)));
    r.win->panel_docks()[1]->closeDockWidget();  // the Portfolio closed: the watchlist gets room
    r.win->panel_docks()[2]->closeDockWidget();
    r.win->panel_docks()[3]->closeDockWidget();
    REQUIRE(wait_until([&] { return wl.splitter()->height() - wl.splitter()->handleWidth() - wl.view()->minimumHeight() > height; }, 2000));
    REQUIRE(wait_until([&] { return r.chart().height() == height; }, 2000));

    // Restored while on, from another symbol and interval: one series opened, the restored symbol's at the restored
    // interval (never the old symbol at the restored interval first).
    int qqq_row = -1;
    for (int i = 0; i < int(wl.model()->rows().size()); ++i)
        if (wl.model()->rows()[i]->in.id == r.qqq.id) qqq_row = i;
    REQUIRE(qqq_row >= 0);
    wl.view()->setCurrentIndex(wl.model()->index(qqq_row, 0));
    r.chart().set_interval(Interval::M5);
    r.chart().set_chart_type(chart::ChartType::Candles);
    REQUIRE(wait_until([&] { return r.chart().instrument().id == r.qqq.id; }, 2000));
    spin(50);
    r.provider.clear();
    const int attaches = r.chart().study_attaches();
    r.win->restore_workspace("w2");
    spin(ui::WatchlistPanel::kChartRowDelayMs + 80);
    CHECK(r.chart().instrument().id == r.spy.id);
    CHECK(r.chart().interval() == Interval::H1);
    CHECK(r.chart().chart_type() == chart::ChartType::Line);
    CHECK(r.chart().study_attaches() == attaches + 1);
    CHECK_FALSE(r.provider.asked().contains("QQQ"));

    // A saved symbol no longer in the list: the current row, or the first when there is none.
    auto saved = wl.state();
    auto c = saved["chart"].toObject();
    c["symbol"] = "GONE";
    saved["chart"] = c;
    wl.set_chart_on(false);
    wl.view()->setCurrentIndex(wl.model()->index(1, 0));
    wl.restore(saved);
    spin(50);
    CHECK(r.chart().row_instrument().id == wl.model()->rows()[1]->in.id);
    wl.set_chart_on(false);
    wl.view()->setCurrentIndex(QModelIndex());
    wl.restore(saved);
    spin(50);
    CHECK(wl.view()->currentIndex().row() == 0);
    CHECK(r.chart().row_instrument().id == wl.model()->rows()[0]->in.id);

    // A workspace saved before W2 (no chart object) restores with the chart off.
    wl.restore(QJsonObject{{"live", true}, {"hidden", false}, {"link", 1}});
    CHECK_FALSE(wl.chart_on());
    CHECK_FALSE(r.chart().is_on());
    CHECK_FALSE(r.chart().isVisible());
    QSet<InstrumentId> windows;  // what the chart windows still have open
    for (auto* w : r.win->chart_windows()) windows.insert(w->instrument().id);
    CHECK(r.hist.open_instruments() == windows);
}

TEST_CASE("resizing the watchlist changes the table's height and keeps the chart's; neither side collapses", "[watchlist][chart]") {
    WlRig r;
    auto& p = r.make(true, {360, 640});
    auto* split = p.splitter();
    auto* table = p.view();
    const int total = split->height() - split->handleWidth();
    // The first time: 40% of the panel (D8).
    CHECK(std::abs(r.chart().height() - int(total * 0.4)) <= 2);
    const int chart_h = r.chart().height();
    const int table_h = table->height();
    p.resize(360, 840);
    spin(30);
    CHECK(r.chart().height() == chart_h);
    CHECK(table->height() == table_h + 200);
    p.resize(360, 560);
    spin(30);
    CHECK(r.chart().height() == chart_h);

    // Dragged to either end: the table keeps its header and two rows, the chart 120 px.
    CHECK_FALSE(split->childrenCollapsible());
    drag_handle(split, -2000);
    const int table_min = table->horizontalHeader()->sizeHint().height() + 2 * table->verticalHeader()->defaultSectionSize();
    CHECK(table->height() >= table_min);
    CHECK(p.chart_height() == r.chart().height());
    drag_handle(split, 4000);
    CHECK(r.chart().height() == 120);
    CHECK(p.chart_height() == 120);
    CHECK(table->height() > table_min);
    // Off: the table takes the space back; on again: the height kept.
    p.set_chart_on(false);
    spin(30);
    CHECK(table->height() > split->height() - 10);
    p.set_chart_on(true);
    spin(30);
    CHECK(r.chart().height() == 120);

    // A larger interface font: the table's minimum is the header and two rows at the new row height.
    const int row_h = table->verticalHeader()->defaultSectionSize();
    QFont big = p.font();
    big.setPointSize(big.pointSize() * 2);
    p.setFont(big);
    spin(30);
    REQUIRE(table->verticalHeader()->defaultSectionSize() > row_h);
    CHECK(table->minimumHeight() ==
          table->horizontalHeader()->sizeHint().height() + 2 * table->verticalHeader()->defaultSectionSize() + 2 * table->frameWidth());
}

TEST_CASE("switched on, or restored, before the window is shown (as --watchlist-chart and a start are), the chart gets "
          "40% of the laid-out watchlist, or its kept height",
          "[watchlist][chart][workspace]") {
    WinRig r;
    r.win->resize(1400, 900);
    r.win->restore_workspace("none");
    for (int k = 1; k < 4; ++k) r.win->panel_docks()[k]->closeDockWidget();  // the watchlist has the side column
    auto* wl = r.win->watchlist();
    wl->set_chart_on(true);  // main.cpp's order: before the window is shown
    CHECK(wl->chart_height() == 0);  // nothing taken from the splitter's size before its first layout
    r.win->show();
    REQUIRE(wait_until([&] { return wl->chart_height() > 0; }, 2000));
    spin(100);
    const int total = wl->splitter()->height() - wl->splitter()->handleWidth();
    REQUIRE(total * 0.4 > 130);  // room for 40%, over the 120 px minimum
    CHECK(std::abs(wl->chart_height() - int(total * 0.4)) <= 2);
    CHECK(r.chart().height() == wl->chart_height());
    drag_handle(wl->splitter(), 40);
    const int kept = wl->chart_height();
    CHECK(kept == r.chart().height());
    r.win->save_workspace("before-show");

    // A start: a new window restores the workspace before it is shown.
    r.win.reset();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    r.win = std::make_unique<ui::MainWindow>(r.ctx);
    r.win->resize(1400, 900);
    r.win->restore_workspace("before-show");
    wl = r.win->watchlist();
    REQUIRE(wl->chart_on());
    CHECK(wl->chart_height() == kept);
    r.win->show();
    REQUIRE(wait_until([&] { return r.chart().height() == kept; }, 2000));
    CHECK(wl->chart_height() == kept);
}

TEST_CASE("removing the row the chart shows moves it to the new current row; Move up and Move down keep its symbol",
          "[watchlist][chart]") {
    WlRig r;
    auto& p = r.make(true);
    r.select(1);  // MSFT
    r.settle();
    REQUIRE(r.chart().instrument().id == r.msft.id);

    pick_row_menu(p, 1, "Move up");
    CHECK(r.row_of("MSFT") == 0);
    CHECK(p.view()->currentIndex().row() == 0);
    r.settle();
    CHECK(r.chart().instrument().id == r.msft.id);
    pick_row_menu(p, 0, "Move down");
    CHECK(r.row_of("MSFT") == 1);
    r.settle();
    CHECK(r.chart().instrument().id == r.msft.id);
    CHECK(p.state()["chart"].toObject()["symbol"].toString() == "MSFT");
    // Moving another row keeps the chart where it is.
    pick_row_menu(p, 3, "Move up");
    r.settle();
    CHECK(r.chart().instrument().id == r.msft.id);

    // Removing it: the chart goes to the new current row.
    pick_row_menu(p, 1, "Remove");
    spin(30);
    const auto cur = p.view()->currentIndex();
    REQUIRE(cur.isValid());
    CHECK(r.chart().instrument().id == p.model()->rows()[cur.row()]->in.id);
    CHECK(r.hist.open_instruments() == QSet<InstrumentId>{r.chart().instrument().id});
    // Removing every row: the empty hint.
    for (int left = 8; !p.model()->rows().empty() && left > 0; --left) REQUIRE(pick_row_menu(p, 0, "Remove"));
    REQUIRE(p.model()->rows().empty());
    spin(30);
    CHECK_FALSE(r.chart().instrument().valid());
    CHECK(r.chart().header_symbol() == "No symbol");
    CHECK(r.chart().view()->empty_hint() == "Select a symbol in the watchlist");
    CHECK(r.hist.open_instruments().isEmpty());
    CHECK_FALSE(r.chart().holds_demand());
}

// ================================================================ live demand
TEST_CASE("the watchlist's chart asks for Chart priority only while on screen and Live is on", "[watchlist][chart][live]") {
    WlRig r;
    auto& p = r.make(true);
    // A synthetic symbol: its badges don't depend on the clock (a real one's say "Market closed" first out of hours).
    const auto sym = make_stock(r.master, "LIVW", true);
    p.add_symbol(sym);
    r.select(4);
    r.settle();
    REQUIRE(r.chart().instrument().id == sym.id);
    const QString key = r.key(sym);
    REQUIRE(wait_until([&] { return r.chart().holds_demand(); }, 2000));
    CHECK(r.hub.demand_priority("trade", key) == hub::ChartDemand);
    const int ch = r.hub.demand_channels("trade", key);
    CHECK((ch & hub::TradesChannel));
    CHECK((ch & hub::SessionBarChannel));
    CHECK((ch & hub::FinalBarsChannel));  // intraday
    CHECK(r.hub.demand_users("trade", key).contains("Watchlist chart"));  // named in Live symbols
    CHECK(r.hub.demand_users("trade", key).contains("Watchlist"));        // and the row's own

    // Hide hides the table and the chart: no demand at all.
    auto* hide = button(p, "Hide");
    REQUIRE(hide);
    hide->setChecked(true);
    spin(150);
    CHECK_FALSE(r.chart().isVisible());
    CHECK_FALSE(p.view()->isVisible());
    CHECK_FALSE(r.chart().holds_demand());
    CHECK(r.hub.demand_priority("trade", key) == hub::NoDemand);
    CHECK(r.hist.open_instruments() == QSet<InstrumentId>{sym.id});  // the series stays open (D7)
    hide->setChecked(false);
    REQUIRE(wait_until([&] { return r.chart().holds_demand(); }, 2000));

    // Chart off: the rows keep theirs.
    p.set_chart_on(false);
    spin(150);
    CHECK_FALSE(r.chart().holds_demand());
    CHECK(r.hub.demand_priority("trade", key) == hub::WatchlistDemand);
    p.set_chart_on(true);
    REQUIRE(wait_until([&] { return r.chart().holds_demand(); }, 2000));

    // Live off: none.
    auto* live = button(p, "Live");
    REQUIRE(live);
    live->setChecked(false);
    spin(150);
    CHECK_FALSE(r.chart().holds_demand());
    CHECK(r.hub.demand_priority("trade", key) == hub::NoDemand);
    CHECK(r.chart().view()->badges().contains("Live off"));
    live->setChecked(true);
    REQUIRE(wait_until([&] { return r.chart().holds_demand(); }, 2000));

    // A symbol switched off in Live symbols: the badge, and no demand.
    r.hub.publish(hub::LiveMutedTopic{}, QStringList{"LIVW"});
    REQUIRE(wait_until([&] { return !r.chart().holds_demand(); }, 2000));
    CHECK(r.chart().view()->badges().contains("Live off (Live symbols)"));
    r.hub.publish(hub::LiveMutedTopic{}, QStringList{});
    REQUIRE(wait_until([&] { return r.chart().holds_demand(); }, 2000));
    CHECK_FALSE(r.chart().view()->badges().contains("Live off (Live symbols)"));

    // A hidden panel (a closed dock): none.
    p.hide();
    spin(30);
    CHECK_FALSE(r.chart().holds_demand());
    CHECK(r.hub.demand_priority("trade", key) == hub::NoDemand);
}

TEST_CASE("hidden for a while, then shown again, the watchlist's chart fetches the bars it missed", "[watchlist][chart][live]") {
    WlRig r;
    r.hist.set_provider(&r.provider);
    auto& p = r.make(true);
    const auto id = r.aapl.id;
    REQUIRE(wait_until([&] { return r.provider.asked().contains("AAPL"); }, 3000));
    r.hub.publish(hub::FeedStatusTopic{id}, hub::FeedStatus{id, "live", {}});
    spin(100);
    r.provider.clear();

    // Hidden: the demand goes and the stream stops, but the series stays open.
    p.hide();
    spin(30);
    CHECK_FALSE(r.chart().holds_demand());
    r.hub.publish(hub::FeedStatusTopic{id}, hub::FeedStatus{id, "snapshot", {}});
    const Millis lost = now_ms();
    spin(200);
    CHECK(r.hist.open_instruments().contains(id));
    CHECK(r.provider.asked().isEmpty());

    // Shown again: the stream comes back and the gap is fetched.
    p.show();
    REQUIRE(wait_until([&] { return r.chart().holds_demand(); }, 2000));
    r.hub.publish(hub::FeedStatusTopic{id}, hub::FeedStatus{id, "live", {}});
    REQUIRE(wait_until([&] { return r.provider.asked().contains("AAPL"); }, 3000));
    bool covers = false;
    for (const auto& [from, to] : r.provider.asked_ranges()) covers = covers || (from <= lost && to >= lost);
    CHECK(covers);
}

TEST_CASE("the watchlist and its chart release their demand under the Trade history view, in a background tab and when closed",
          "[watchlist][chart][live][trades]") {
    WinRig r;
    auto& wl = r.start();
    // QQQ: a row no chart window shows (charts keep streaming behind the Trade history view).
    wl.view()->setCurrentIndex(wl.model()->index(3, 0));
    spin(ui::WatchlistPanel::kChartRowDelayMs + 80);
    REQUIRE(r.chart().instrument().id == r.qqq.id);
    for (auto* w : r.win->chart_windows()) REQUIRE(w->instrument().id != r.qqq.id);
    const QString key = QString::number(r.qqq.id);
    REQUIRE(wait_until([&] { return r.chart().holds_demand() && !wl.demanded().isEmpty(); }, 2000));
    CHECK(r.hub.demand_priority("trade", key) == hub::ChartDemand);
    r.win->show_view(View::TradeHistory);
    REQUIRE(wait_until([&] { return !r.chart().holds_demand() && wl.demanded().isEmpty(); }, 2000));
    CHECK(r.hub.demand_priority("trade", key) == hub::NoDemand);
    r.win->show_view(View::Charts);
    REQUIRE(wait_until([&] { return r.chart().holds_demand() && !wl.demanded().isEmpty(); }, 2000));
    CHECK(r.hub.demand_priority("trade", key) == hub::ChartDemand);

    // A background tab: the Portfolio in front of the watchlist.
    auto docks = r.win->panel_docks();
    auto* wl_dock = docks[0];
    auto* pf_dock = docks[1];
    wl_dock->dockManager()->addDockWidgetTabToArea(pf_dock, wl_dock->dockAreaWidget());
    pf_dock->setAsCurrentTab();
    REQUIRE(wait_until([&] { return !r.chart().holds_demand() && wl.demanded().isEmpty(); }, 2000));
    wl_dock->setAsCurrentTab();
    REQUIRE(wait_until([&] { return r.chart().holds_demand(); }, 2000));

    // Closed: none.
    wl_dock->closeDockWidget();
    REQUIRE(wait_until([&] { return !r.chart().holds_demand(); }, 2000));
    CHECK(r.hub.demand_priority("trade", key) == hub::NoDemand);
}

TEST_CASE("visibility drives demand with the chart on: a hidden watchlist releases the rows' and the chart's",
          "[watchlist][chart][live][ui]") {
    WlRig r;
    auto& p = r.make(true, {400, 300});
    for (int i = 0; i < 50 && p.demanded().isEmpty(); ++i) spin(20);
    CHECK_FALSE(p.demanded().isEmpty());  // the rows on screen above the chart
    CHECK(r.chart().holds_demand());
    CHECK(r.hub.demand_priority("trade", r.key(r.aapl)) == hub::ChartDemand);
    p.hide();
    spin(20);
    CHECK(p.demanded().isEmpty());
    CHECK_FALSE(r.chart().holds_demand());
    CHECK(r.hub.demand_priority("trade", r.key(r.aapl)) == hub::NoDemand);
}

// ================================================================ not a chart window
TEST_CASE("the watchlist's chart isn't a chart window: not counted, never sent to, never the last-focused chart",
          "[watchlist][chart]") {
    WinRig r;
    const int before_off = [&] {
        r.win->resize(1400, 900);
        r.win->restore_workspace("none");
        r.win->show();
        spin(50);
        return int(r.win->chart_windows().size());
    }();
    auto& wl = *r.win->watchlist();
    wl.set_chart_on(true);
    spin(50);
    CHECK(int(r.win->chart_windows().size()) == before_off);
    for (auto* w : r.win->chart_windows()) CHECK(w->view() != r.chart().view());
    REQUIRE(r.chart().instrument().id == r.aapl.id);

    // A click in it, then a "No link" send (as the Portfolio's): it goes to a chart window.
    const QPoint mid = r.chart().view()->rect().center();
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(mid), QPointF(r.chart().view()->mapToGlobal(mid)), Qt::LeftButton, Qt::LeftButton,
                      Qt::NoModifier);
    QApplication::sendEvent(r.chart().view(), &press);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(mid), QPointF(r.chart().view()->mapToGlobal(mid)), Qt::LeftButton, Qt::NoButton,
                        Qt::NoModifier);
    QApplication::sendEvent(r.chart().view(), &release);
    r.win->send_to_charts(0, r.msft, false);
    spin(30);
    bool to_window = false;
    for (auto* w : r.win->chart_windows()) to_window = to_window || w->instrument().id == r.msft.id;
    CHECK(to_window);
    CHECK(r.chart().instrument().id == r.aapl.id);

    // A link group's symbol never reaches it.
    auto* w = r.win->chart_windows()[0];
    r.win->send_to_charts(w->link_group() ? w->link_group() : 1, r.qqq, false);
    spin(30);
    CHECK(r.chart().instrument().id == r.aapl.id);
    // Its menu's Open items go through the watchlist's link colour, as a double-click does.
    int opened = 0;
    QObject::connect(&wl, &ui::WatchlistPanel::open_symbol, [&](const Instrument& in, bool) { opened += in.id == r.aapl.id; });
    auto m = r.chart().make_menu();
    for (auto* a : m->actions())
        if (a->text() == "Open in active window") a->trigger();
    CHECK(opened == 1);
}

TEST_CASE("a theme change and Settings -> Charts reach the watchlist's chart", "[watchlist][chart]") {
    WinRig r;
    r.start();
    r.win->set_theme("light");
    CHECK_FALSE(r.chart().view()->theme().dark);
    CHECK(r.chart().view()->theme().bg == chart::Theme::light_theme().bg);
    r.win->set_theme("dark");
    CHECK(r.chart().view()->theme().dark);
    auto prefs = ui::load_chart_prefs(*r.ctx.user);
    prefs.show_outside_hours = !prefs.show_outside_hours;
    ui::save_chart_prefs(*r.ctx.user, prefs);
    r.win->apply_display_settings();
    CHECK(r.chart().view()->show_outside_hours() == prefs.show_outside_hours);
}

TEST_CASE("the watchlist chart's header drops the company name first when narrow", "[watchlist][chart]") {
    WlRig r;
    auto& p = r.make(false, {900, 640});
    Instrument longw;
    longw.code = "LONGW";
    longw.name = "Longwinded Holdings International Corporation";
    longw.exchange = "US";
    longw.currency = "USD";
    longw.id = r.master.ensure(longw);
    p.add_symbol(longw);
    r.select(r.row_of("LONGW"));
    p.set_chart_on(true);
    spin(50);
    QLabel* name_label = nullptr;
    for (auto* l : r.chart().findChildren<QLabel*>())
        if (l->toolTip() == longw.name) name_label = l;
    REQUIRE(name_label);
    CHECK(name_label->text() == longw.name);
    p.resize(100, 640);  // as narrow as the panel goes
    spin(50);
    CHECK(name_label->text().length() < longw.name.length());
    CHECK(r.chart().header_symbol() == "LONGW");  // the symbol and the interval stay
    CHECK(r.chart().interval_box()->isVisible());
}

// ================================================================ hardening (W3)
namespace {

// Daily bars over the 400 days before `to`, enough for a default setup's indicators to have work; other resolutions over
// two days, as CountingHistory's (400 days of minutes would only slow the test).
struct LongHistory final : market::IHistoryProvider {
    QString id() const override { return "test"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    QString feed(const Instrument&) const override { return "test"; }
    void fetch(const Instrument&, SourceInterval iv, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        market::FetchResult r;
        const Millis step = Millis(source_minutes(iv)) * 60000;
        const Millis days = iv == SourceInterval::D1 ? 400 : 2;
        for (Millis t = std::max(from, to - days * 86400000LL) / step * step; t + step <= to; t += step) {
            const double c = 100 + double((t / step) % 23) - double((t / step) % 7) * 0.5;
            r.bars.push_back(bar(t, c, c + 1, c - 1, c + 0.25, 1000, step));
        }
        done(std::move(r));
    }
};

// `n` stocks, S000 and on, added to the master and then to the end of the watchlist.
QVector<Instrument> add_rows(WlRig& r, ui::WatchlistPanel& p, int n) {
    QVector<Instrument> out;
    for (int i = 0; i < n; ++i) {
        out << make_stock(r.master, QString("S%1").arg(i, 3, 10, QChar('0')));
        p.add_symbol(out.back());
    }
    return out;
}

// One arrow key on the table, as the keyboard sends it. Returns how long the panel took over it, in ms.
double press(ui::WatchlistPanel& p, Qt::Key key) {
    QElapsedTimer t;
    t.start();
    QKeyEvent down(QEvent::KeyPress, key, Qt::NoModifier, QString(), true);  // autorepeat, as a held key
    QApplication::sendEvent(p.view(), &down);
    QKeyEvent up(QEvent::KeyRelease, key, Qt::NoModifier, QString(), true);
    QApplication::sendEvent(p.view(), &up);
    return double(t.nsecsElapsed()) / 1e6;
}

// The Down key every `every_ms` until the last row, as a held key repeats. The longest pause between two keys, or after
// the last one, tells whether the row delay could have run out on the way (a stalled machine); `key_ms` holds how long
// the panel took over each key.
struct Arrowed {
    int keys{0};
    qint64 longest_pause{0};
    QVector<double> key_ms;
};
Arrowed arrow_to_end(ui::WatchlistPanel& p, int every_ms) {
    Arrowed a;
    QElapsedTimer since;
    const int last = p.model()->rowCount() - 1;
    while (p.view()->currentIndex().row() < last && a.keys <= last) {
        if (since.isValid()) a.longest_pause = std::max(a.longest_pause, since.elapsed());
        a.key_ms << press(p, Qt::Key_Down);
        since.start();
        ++a.keys;
        spin(every_ms);
    }
    if (since.isValid()) a.longest_pause = std::max(a.longest_pause, since.elapsed());
    return a;
}

// The value at `q` (0 to 1) of sorted `v`; 0 when it is empty.
double quantile(const QVector<double>& v, double q) {
    return v.isEmpty() ? 0.0 : v[std::min<qsizetype>(v.size() - 1, qsizetype(q * v.size()))];
}

// A study has computed over a loaded series: at least `bars` bars, and a value on the last bar or the one before it (on
// a trading day, a daily series ends on today's placeholder, which has no price until the session's first bar).
bool computed_over(const indicators::LayerStudy& st, int bars) {
    if (st.model.last_bar_index + 1 < bars) return false;
    for (const auto& [k, plot] : st.model.plots) {
        const auto& v = plot.values;
        for (size_t i = v.size() >= 2 ? v.size() - 2 : 0; i < v.size(); ++i)
            if (std::isfinite(v[i])) return true;
    }
    return false;
}

}  // namespace

TEST_CASE("a 200-row watchlist arrowed through at key-repeat speed opens one series and attaches the indicators once, at "
          "the end",
          "[watchlist][chart]") {
    WlRig r;
    r.hist.set_provider(&r.provider);
    const QStringList ids{"ema", "sma", "vwap", "rsi", "macd"};
    save_default(*r.s.user, setup_layers({item_json("ema", "swa.not-built"), item_json("sma", "swa.not-built"),
                                          item_json("vwap", "swa.not-built"), item_json("rsi", "swa.not-built", 1),
                                          item_json("macd", "swa.not-built", 2)}));
    auto& p = r.make(true);
    const auto stocks = add_rows(r, p, 196);
    REQUIRE(p.model()->rows().size() == 200);
    r.select(0);
    r.settle();
    REQUIRE(wait_until([&] { return r.provider.asked().contains("AAPL"); }, 3000));
    spin(100);
    r.provider.clear();
    const int attaches = r.chart().study_attaches();

    p.view()->setFocus();
    const Arrowed a = arrow_to_end(p, 30);  // about 33 keys a second, a keyboard's fastest repeat
    CHECK(a.keys == 199);
    if (a.longest_pause >= ui::WatchlistPanel::kChartRowDelayMs - 20)
        SKIP("the machine stalled " << a.longest_pause << " ms between two keys: the row delay may have run out on the way");
    CHECK(r.chart().instrument().id == r.aapl.id);  // nothing yet: the last key was about 30 ms ago
    CHECK(r.chart().study_attaches() == attaches);
    CHECK(r.provider.asked().isEmpty());
    r.settle();
    const Instrument& last = stocks.back();
    CHECK(r.chart().instrument().id == last.id);
    REQUIRE(wait_until([&] { return !r.provider.asked().isEmpty(); }, 3000));
    spin(100);
    for (const auto& code : r.provider.asked()) CHECK(code == last.code);
    CHECK(r.chart().study_attaches() == attaches + 1);
    CHECK(r.hist.open_instruments() == QSet<InstrumentId>{last.id});
    for (const auto& id : ids) {
        const auto* st = r.host.study(QString(ui::WatchlistChart::kStudyPrefix) + ":" + id);
        REQUIRE(st);
        CHECK(st->context.instrument.id == last.id);
    }
}

TEST_CASE("the watchlist's chart, with five indicators, keeps the GUI thread free under the load while the list is "
          "arrowed through",
          "[.][perf][watchlist][chart]") {
    const int seconds = std::max(1, qEnvironmentVariableIntValue("SWA_PERF_SECONDS") > 0 ? qEnvironmentVariableIntValue("SWA_PERF_SECONDS") : 10);
    const QString dir = QCoreApplication::applicationDirPath() + "/share/swa/plugins/";
    std::map<QString, trading::plugin::PluginModule> modules;
    for (const QString name : {"swa_ma", "swa_vwap", "swa_rsi", "swa_macd"}) {
        const QString path = dir + name + ".ntfplugin" SWA_TEST_MODULE_SUFFIX;
        if (!QFileInfo::exists(path)) SKIP("the bundled modules are built with the app (target swa_bundle)");
        auto m = trading::plugin::PluginModule::load(path.toStdString(), trading::plugin::TrustDecision{true, "test"});
        REQUIRE(m);
        modules.emplace(QString(name).replace('_', '.'), m.value());
    }
    LongHistory long_history;  // before the rig: it may still be asked while the history service is torn down
    WlRig r;
    r.hist.set_provider(&long_history);
    r.host.set_module_lookup([&](const QString& id) -> std::optional<trading::plugin::PluginModule> {
        const auto it = modules.find(id);
        if (it == modules.end()) return std::nullopt;
        return it->second;
    });
    const QStringList layers = [] {
        QStringList l;
        for (const char* id : {"ema", "sma", "vwap", "rsi", "macd"}) l << QString(ui::WatchlistChart::kStudyPrefix) + ":" + id;
        return l;
    }();
    save_default(*r.s.user, setup_layers({item_json("ema", "swa.ma", 0, {{"ma_type", "ema"}, {"length", 20}}),
                                          item_json("sma", "swa.ma", 0, {{"ma_type", "sma"}, {"length", 50}}),
                                          item_json("vwap", "swa.vwap", 0, {{"hide_on_daily", false}}),  // else empty on a daily chart
                                          item_json("rsi", "swa.rsi", 1), item_json("macd", "swa.macd", 2)}));
    // The generator's 200 stocks are the watchlist's rows after the first four. No live coordinator: the generator
    // streams every symbol, as a provider streaming the demand would, and the bar builder makes their live bars.
    history::LiveBarBuilder builder{r.hub, *r.s.market};
    auto& p = r.make(false, {360, 900});
    demo::LoadGenerator::Config cfg;  // 200 stocks, 80 chain rows, 5,000 messages a second
    const auto stocks = add_rows(r, p, cfg.symbols);
    for (int i = 0; i < int(stocks.size()); ++i) REQUIRE(stocks[i].id == stocks[0].id + i);
    cfg.first_id = stocks[0].id;
    for (const auto& s : stocks) builder.track(s.id);

    // Drawn: each of the five layers has computed values for the symbol shown, over its loaded series (the history has
    // 400 daily bars; the replay over the series before it loaded has none).
    InstrumentId expected = 0;
    QSet<QString> drawn;
    QElapsedTimer since_key;
    QVector<double> to_drawn;
    QObject ctx;
    QObject::connect(&r.host, &indicators::IndicatorHost::outputs_changed, &ctx, [&](const QString& layer) {
        const auto* st = r.host.study(layer);
        if (!expected || !layers.contains(layer) || !st || st->context.instrument.id != expected) return;
        if (!computed_over(*st, 100)) return;
        drawn.insert(layer);
        if (drawn.size() == layers.size() && since_key.isValid()) {
            to_drawn << double(since_key.nsecsElapsed()) / 1e6;
            since_key.invalidate();
        }
    });
    int live_updates = 0;
    QObject::connect(&r.hist, &history::HistoryService::series_live, &ctx, [&](const SeriesKey& k) {
        if (k.instrument == r.chart().instrument().id) ++live_updates;
    });
    // Daily: the history merges a daily chart's live bars at any hour (an intraday chart's only in regular hours).
    r.chart().set_interval(Interval::D1);
    r.select(r.row_of(stocks[0].code));
    expected = stocks[0].id;
    p.set_chart_on(true);
    REQUIRE(r.chart().interval() == Interval::D1);
    since_key.start();
    REQUIRE(wait_until([&] { return drawn.size() == layers.size(); }, 10000));
    to_drawn.clear();

    std::vector<hub::Subscription> subs;
    qint64 trades_seen = 0, out_of_order = 0;
    QHash<InstrumentId, Millis> last_time;
    for (int i = 0; i < cfg.symbols; ++i)
        subs.push_back(r.hub.subscribe(hub::TradeTopic{cfg.first_id + i}, &ctx, [&](const hub::TradeEvent& e) {
            ++trades_seen;
            if (e.time < last_time.value(e.instrument)) ++out_of_order;
            last_time[e.instrument] = e.time;
        }, hub::Throttle::ordered()));
    // The GUI thread's longest stall: the largest gap between 10 ms timer ticks.
    QElapsedTimer tick_since;
    qint64 max_gap = 0;
    QTimer tick;
    tick.setInterval(10);
    QObject::connect(&tick, &QTimer::timeout, &ctx, [&] {
        if (tick_since.isValid()) max_gap = std::max(max_gap, tick_since.elapsed());
        tick_since.restart();
    });
    demo::LoadGenerator gen(r.hub, cfg);
    gen.start();
    tick.start();
    QElapsedTimer clock;
    clock.start();

    // Down to the last row at key-repeat speed, then up one row at a time (each a symbol not shown before), and back down
    // from the top on a run long enough to reach it.
    p.view()->setFocus();
    const Arrowed a = arrow_to_end(p, 30);
    QVector<double> key_ms = a.key_ms;
    const int last = p.model()->rowCount() - 1;
    Qt::Key step_key = Qt::Key_Up;
    int steps = 0, missed = 0;
    while (clock.elapsed() < seconds * 1000LL || steps == 0) {
        r.settle();
        const int row = p.view()->currentIndex().row();
        if (row == 0) step_key = Qt::Key_Down;
        else if (row == last) step_key = Qt::Key_Up;
        drawn.clear();
        since_key.start();
        key_ms << press(p, step_key);
        expected = p.model()->rows()[p.view()->currentIndex().row()]->in.id;
        ++steps;
        if (!wait_until([&] { return drawn.size() == layers.size(); }, 5000)) ++missed;
    }
    tick.stop();
    gen.stop();
    wait_until([&] { return trades_seen == gen.trades(); }, 10000);
    std::sort(to_drawn.begin(), to_drawn.end());
    std::sort(key_ms.begin(), key_ms.end());
    WARN("watchlist chart under load: " << seconds << " s; " << a.keys << " keys down at key-repeat speed, then " << steps
                                        << " rows one at a time; a key: median " << quantile(key_ms, 0.5) << " ms, p95 " << quantile(key_ms, 0.95)
                                        << " ms, max " << quantile(key_ms, 1) << " ms; row change to five indicators drawn (the 250 ms row "
                                        << "delay included): median " << quantile(to_drawn, 0.5) << " ms, p95 " << quantile(to_drawn, 0.95) << " ms, max "
                                        << quantile(to_drawn, 1) << " ms; " << live_updates << " live updates of the chart; GUI thread's "
                                        << "longest gap " << max_gap << " ms; trades " << gen.trades() << " delivered " << trades_seen);
    CHECK(trades_seen == gen.trades());
    CHECK(out_of_order == 0);
    CHECK(missed == 0);
    CHECK(live_updates > 0);             // the chart streamed
    CHECK(quantile(key_ms, 0.95) < 16);  // a row change costs the panel less than a frame
    CHECK(quantile(key_ms, 1) < 100);    // the slowest key loosely: one descheduling on a shared CI runner can cost a frame
    CHECK(max_gap < 500);                // as the other [perf] cases: shared CI runners are slower than a desktop
}

TEST_CASE("every layout preset and the narrowest side column keep the chart within its clamp", "[watchlist][chart][layout]") {
    // At the rig's 1400 x 900. A shorter window with the four side panels stacked, or a floating watchlist, can give the
    // panel less than the chart and the table need, and then the chart's bottom is cut off: the docking library gives
    // every panel a 60 x 40 minimum, whatever its content (a known limit, decision 0022 "As built in W3").
    WinRig r;
    save_default(*r.ctx.user, setup_layers({item_json("ma", "swa.not-built"), item_json("rsi", "swa.not-built", 1)}));
    auto& wl = r.start();
    REQUIRE(wait_until([&] { return r.chart().instrument().valid(); }, 2000));
    REQUIRE(r.chart().view()->pane_ids().size() == 2);  // the price pane and the indicator's own
    const int kept = wl.chart_height();
    REQUIRE(kept >= 120);
    // D8: the chart at least 120 px, the table at least its header and two rows, and the splitter room for both, so
    // neither is cut off. The kept height changes only by a drag.
    auto within_clamp = [&](const QString& where) {
        INFO(where.toStdString());
        spin(100);
        auto* split = wl.splitter();
        auto* table = wl.view();
        const int table_min =
            table->horizontalHeader()->sizeHint().height() + 2 * table->verticalHeader()->defaultSectionSize() + 2 * table->frameWidth();
        CHECK(wl.isVisible());
        CHECK(r.chart().isVisible());
        CHECK(r.chart().height() >= 120);
        CHECK(table->height() >= table_min);
        CHECK(split->height() >= 120 + table_min + split->handleWidth());
        CHECK(r.chart().geometry().bottom() < split->height());
        CHECK(r.chart().geometry().right() < split->width());  // nor its side
        CHECK(split->mapTo(&wl, QPoint(split->width() - 1, split->height() - 1)).x() < wl.width());
        CHECK(split->mapTo(&wl, QPoint(split->width() - 1, split->height() - 1)).y() < wl.height());
        CHECK(r.chart().height() == std::min(kept, split->height() - split->handleWidth() - table->minimumHeight()));
        CHECK(r.chart().view()->pane_ids().size() == 2);
        CHECK(wl.chart_height() == kept);
    };
    within_clamp("the default layout");
    // A preset shows its number of chart windows (the windows beyond it are tabbed behind the first), so a preset that
    // did nothing fails here.
    auto shown_charts = [&] {
        int n = 0;
        for (auto* w : r.win->chart_windows()) n += w->isVisible() ? 1 : 0;
        return n;
    };
    const std::pair<const char*, int> presets[] = {{"1", 1},   {"2 side by side", 2}, {"2 stacked", 2}, {"2x2", 4},
                                                   {"1+2", 3}, {"1+3", 4},            {"2x3", 6},       {"2x4", 8}};
    for (const auto& [preset, charts] : presets) {
        INFO("the layout preset " << preset);
        r.win->apply_layout_preset(preset);
        spin(100);
        CHECK(shown_charts() == charts);
        within_clamp(QString("the layout preset ") + preset);
    }
    const int preset_width = wl.width();
    r.win->size_side_panels(0.0);  // the side column as narrow as it goes
    spin(100);
    CHECK(wl.width() < preset_width);
    within_clamp("the narrowest side column");
}

// ================================================================ the two tabs (watchlist analysis plan WA2, decision 0025)
namespace {

using Tab = ui::WatchlistDetails::Tab;

// Who asks for live trades of `in` below the table ("Watchlist chart" or "Watchlist analysis"), less the table's rows.
QStringList below_the_table(hub::DataHub& hub, const Instrument& in) {
    QStringList out;
    for (const auto& u : hub.demand_users("trade", QString::number(in.id)))
        if (u.startsWith("Watchlist ")) out << u;
    return out;
}
const QStringList kByChart{"Watchlist chart"}, kByAnalysis{"Watchlist analysis"};

}  // namespace

TEST_CASE("the Details button shows the chart alone until the Analysis tab is switched on", "[watchlist][details]") {
    WlRig r;
    auto& p = r.make(true);
    CHECK(p.chart_button()->text() == "Details");
    CHECK_FALSE(p.details()->tab_bar()->isVisible());
    CHECK(p.details()->bar_height() == 0);
    p.details()->set_tab(Tab::Analysis);  // not available: stays on the chart
    CHECK(p.details()->tab() == Tab::Chart);
    CHECK(r.chart().isVisible());
    CHECK(p.state()["chart"].toObject()["tab"].toString() == "chart");
    // A workspace saved on the Analysis tab opens on the chart.
    auto saved = p.state();
    auto c = saved["chart"].toObject();
    c["tab"] = "analysis";
    saved["chart"] = c;
    p.restore(saved);
    CHECK(p.details()->tab() == Tab::Chart);
    CHECK(r.chart().isVisible());
    CHECK_FALSE(p.details()->analysis()->isVisible());

    p.details()->set_analysis_available(true);
    CHECK(p.details()->tab_bar()->isVisible());
    CHECK(p.details()->tab_bar()->count() == 2);
    CHECK(p.details()->tab() == Tab::Chart);  // E8
}

TEST_CASE("only the tab on screen loads the row; the hidden chart lets go of the old symbol and keeps its setup",
          "[watchlist][details]") {
    WlRig r;
    r.hist.set_provider(&r.provider);
    save_default(*r.s.user, setup_layers({item_json("ma", "swa.not-built")}));
    auto& p = r.make();
    p.details()->set_analysis_available(true);
    p.set_chart_on(true);
    REQUIRE(wait_until([&] { return r.provider.asked().contains("AAPL"); }, 3000));
    spin(100);
    const auto& an = *p.details()->analysis();
    const int reads = r.chart().setup_reads(), attaches = r.chart().study_attaches();
    CHECK(reads == 1);
    CHECK_FALSE(an.instrument().valid());  // nothing in the hidden page

    // Analysis, same row: the chart keeps its series (0022 D7).
    r.provider.clear();
    p.details()->tab_bar()->setCurrentIndex(1);
    CHECK(p.details()->tab() == Tab::Analysis);
    CHECK(an.isVisible());
    CHECK_FALSE(r.chart().isVisible());
    CHECK(an.instrument().id == r.aapl.id);
    CHECK(r.hist.open_instruments() == QSet<InstrumentId>{r.aapl.id});
    // And back: nothing is loaded or attached again.
    p.details()->tab_bar()->setCurrentIndex(0);
    CHECK(r.chart().isVisible());
    CHECK_FALSE(an.instrument().valid());
    CHECK(r.chart().study_attaches() == attaches);

    // Analysis, then other rows: the chart's series and studies go, and none opens for the new rows.
    p.details()->set_tab(Tab::Analysis);
    r.select(1);
    spin(ui::WatchlistPanel::kChartRowDelayMs + 80);
    r.select(2);
    REQUIRE(wait_until([&] { return an.instrument().id == r.spy.id; }, 2000));
    spin(100);
    CHECK(r.hist.open_instruments().isEmpty());
    CHECK(r.host.study(r.chart().study_uid("ma")) == nullptr);
    CHECK(r.provider.asked().isEmpty());
    // Nothing brings the old symbol back behind the tab: a new default setup, a rebuilt script, an interval, Live.
    r.chart().default_setup_saved();
    r.chart().scripts_reloaded("swa.not-built");
    r.chart().set_interval(Interval::H1);
    r.chart().set_live(false);
    r.chart().set_live(true);
    spin(50);
    CHECK(r.hist.open_instruments().isEmpty());
    CHECK(r.host.study(r.chart().study_uid("ma")) == nullptr);
    CHECK(r.chart().study_attaches() == attaches);
    CHECK(r.chart().setup_reads() == reads + 1);  // the save's

    // Chart: the new row opens now, once, at the chosen interval, with the setup already read.
    p.details()->set_tab(Tab::Chart);
    CHECK(r.chart().instrument().id == r.spy.id);
    CHECK(r.chart().header_symbol() == "SPY");
    CHECK(r.hist.open_instruments() == QSet<InstrumentId>{r.spy.id});
    CHECK(r.chart().study_attaches() == attaches + 1);
    CHECK(r.chart().setup_reads() == reads + 1);
    REQUIRE(r.host.study(r.chart().study_uid("ma")));
    REQUIRE(wait_until([&] { return !r.provider.asked().isEmpty(); }, 3000));
    for (const auto& code : r.provider.asked()) CHECK(code == "SPY");
}

TEST_CASE("switched on at the Analysis tab, the chart loads nothing until its tab is shown", "[watchlist][details]") {
    WlRig r;
    auto& p = r.make();
    p.details()->set_analysis_available(true);
    p.details()->set_tab(Tab::Analysis);
    CHECK_FALSE(p.details()->analysis()->instrument().valid());  // off: nothing
    p.set_chart_on(true);
    CHECK(p.details()->analysis()->isVisible());
    CHECK(p.details()->analysis()->instrument().id == r.aapl.id);
    CHECK_FALSE(r.chart().is_on());
    CHECK(r.chart().setup_reads() == 0);
    CHECK(r.hist.open_instruments().isEmpty());
    p.details()->set_tab(Tab::Chart);
    CHECK(r.chart().is_on());
    CHECK(r.chart().setup_reads() == 1);
    CHECK(r.hist.open_instruments() == QSet<InstrumentId>{r.aapl.id});
    // Off from either tab: neither holds anything.
    p.details()->set_tab(Tab::Analysis);
    p.set_chart_on(false);
    CHECK_FALSE(r.chart().is_on());
    CHECK_FALSE(p.details()->analysis()->instrument().valid());
    CHECK(r.hist.open_instruments().isEmpty());
    CHECK_FALSE(p.details()->isVisible());
    p.details()->set_tab(Tab::Chart);
    p.details()->set_tab(Tab::Analysis);
    CHECK_FALSE(p.details()->analysis()->instrument().valid());
    CHECK(r.hist.open_instruments().isEmpty());
}

TEST_CASE("the live demand moves with the tab, one at a time, and hiding the watchlist releases it from either",
          "[watchlist][details][live]") {
    WlRig r;
    auto& p = r.make();
    p.details()->set_analysis_available(true);
    p.set_chart_on(true);
    const QString key = r.key(r.aapl);
    REQUIRE(below_the_table(r.hub, r.aapl) == kByChart);
    p.details()->set_tab(Tab::Analysis);
    CHECK(below_the_table(r.hub, r.aapl) == kByAnalysis);
    CHECK(r.hub.demand_priority("trade", key) == hub::ChartDemand);
    // Another row: the old one is let go.
    r.select(1);
    REQUIRE(wait_until([&] { return below_the_table(r.hub, r.msft) == kByAnalysis; }, 2000));
    CHECK(below_the_table(r.hub, r.aapl).isEmpty());
    p.details()->set_tab(Tab::Chart);
    CHECK(below_the_table(r.hub, r.msft) == kByChart);
    CHECK(below_the_table(r.hub, r.aapl).isEmpty());

    auto* hide = button(p, "Hide");
    auto* live = button(p, "Live");
    REQUIRE(hide);
    REQUIRE(live);
    for (const auto t : {Tab::Chart, Tab::Analysis}) {
        INFO("tab " << int(t));
        const auto holder = t == Tab::Chart ? kByChart : kByAnalysis;
        p.details()->set_tab(t);
        REQUIRE(below_the_table(r.hub, r.msft) == holder);
        hide->setChecked(true);
        CHECK(below_the_table(r.hub, r.msft).isEmpty());
        hide->setChecked(false);
        CHECK(below_the_table(r.hub, r.msft) == holder);
        live->setChecked(false);
        CHECK(below_the_table(r.hub, r.msft).isEmpty());
        live->setChecked(true);
        CHECK(below_the_table(r.hub, r.msft) == holder);
        r.hub.publish(hub::LiveMutedTopic{}, QStringList{"MSFT"});  // switched off in Live symbols
        CHECK(wait_until([&] { return below_the_table(r.hub, r.msft).isEmpty(); }, 2000));
        r.hub.publish(hub::LiveMutedTopic{}, QStringList{});
        CHECK(wait_until([&] { return below_the_table(r.hub, r.msft) == holder; }, 2000));
        p.hide();  // a closed dock
        CHECK(below_the_table(r.hub, r.msft).isEmpty());
        p.show();
        CHECK(below_the_table(r.hub, r.msft) == holder);
        p.set_chart_on(false);
        CHECK(below_the_table(r.hub, r.msft).isEmpty());
        p.set_chart_on(true);
        CHECK(below_the_table(r.hub, r.msft) == holder);
    }
}

TEST_CASE("changing tab keeps the symbol's live channels, so no stream restarts and no finished bar is missed",
          "[watchlist][details][live]") {
    // Rows given to the area itself, for a symbol the table doesn't have: every channel seen is the tab's own.
    WlRig r;
    auto& p = r.make();
    auto& d = *p.details();
    d.set_analysis_available(true);
    p.set_chart_on(true);
    p.view()->setCurrentIndex({});
    const auto own = make_stock(r.master, "OWN"), other = make_stock(r.master, "OTHER");
    auto channels = [&](const Instrument& in) { return int(r.hub.demand_channels("trade", r.key(in))); };
    const int basic = hub::TradesChannel | hub::SessionBarChannel;
    spin(ui::WatchlistPanel::kChartRowDelayMs + 50);

    REQUIRE(interval_intraday(r.chart().interval()));
    d.show_row(own, own);
    REQUIRE(channels(own) == (basic | hub::FinalBarsChannel));
    d.set_tab(Tab::Analysis);
    CHECK(below_the_table(r.hub, own) == kByAnalysis);
    CHECK(channels(own) == (basic | hub::FinalBarsChannel));
    d.show_row(own, own);  // the same row again
    CHECK(channels(own) == (basic | hub::FinalBarsChannel));
    // A symbol the chart doesn't hold: no finished bars until the readings need them (WA3), coming back to the first too.
    d.show_row(other, other);
    CHECK(channels(other) == basic);
    d.show_row(own, own);
    CHECK(channels(own) == basic);
    d.set_tab(Tab::Chart);
    CHECK(channels(own) == (basic | hub::FinalBarsChannel));
    // A daily chart asks for none, and neither does the tab in front of it.
    r.chart().set_interval(Interval::D1);
    REQUIRE(channels(own) == basic);
    d.set_tab(Tab::Analysis);
    CHECK(channels(own) == basic);
}

TEST_CASE("changing tab right after choosing a row loads that row, not the one before it", "[watchlist][details]") {
    WlRig r;
    r.hist.set_provider(&r.provider);
    auto& p = r.make();
    p.details()->set_analysis_available(true);
    p.details()->set_tab(Tab::Analysis);
    p.set_chart_on(true);
    REQUIRE(p.details()->analysis()->instrument().id == r.aapl.id);
    r.provider.clear();
    r.select(2);
    p.details()->set_tab(Tab::Chart);  // inside the row's delay
    CHECK(r.chart().instrument().id == r.spy.id);
    REQUIRE(wait_until([&] { return !r.provider.asked().isEmpty(); }, 3000));
    const int attaches = r.chart().study_attaches();
    CHECK(attaches == 1);
    spin(ui::WatchlistPanel::kChartRowDelayMs + 80);
    CHECK(r.chart().study_attaches() == attaches);  // and once only
    for (const auto& code : r.provider.asked()) CHECK(code == "SPY");
}

TEST_CASE("the Trade history view and a background dock release the Analysis tab's demand", "[watchlist][details][live][trades]") {
    WinRig r;
    auto& wl = r.start(false);
    wl.details()->set_analysis_available(true);
    wl.view()->setCurrentIndex(wl.model()->index(3, 0));  // QQQ: a row no chart window shows
    wl.set_chart_on(true);
    wl.details()->set_tab(Tab::Analysis);
    REQUIRE(wait_until([&] { return below_the_table(r.hub, r.qqq) == kByAnalysis; }, 2000));
    r.win->show_view(View::TradeHistory);
    CHECK(wait_until([&] { return below_the_table(r.hub, r.qqq).isEmpty(); }, 2000));
    r.win->show_view(View::Charts);
    CHECK(wait_until([&] { return below_the_table(r.hub, r.qqq) == kByAnalysis; }, 2000));
    auto docks = r.win->panel_docks();
    docks[0]->dockManager()->addDockWidgetTabToArea(docks[1], docks[0]->dockAreaWidget());
    docks[1]->setAsCurrentTab();
    CHECK(wait_until([&] { return below_the_table(r.hub, r.qqq).isEmpty(); }, 2000));
    docks[0]->setAsCurrentTab();
    CHECK(wait_until([&] { return below_the_table(r.hub, r.qqq) == kByAnalysis; }, 2000));
    docks[0]->closeDockWidget();
    CHECK(wait_until([&] { return below_the_table(r.hub, r.qqq).isEmpty(); }, 2000));
}

TEST_CASE("the page keeps its height and the tab bar is added to it, in a small window too", "[watchlist][details]") {
    WlRig r;
    auto& p = r.make(true, {360, 640});
    auto* split = p.splitter();
    const int kept = p.chart_height();
    REQUIRE(r.chart().height() == kept);
    p.set_chart_on(false);
    p.details()->set_analysis_available(true);
    p.set_chart_on(true);
    spin(30);
    const int bar = p.details()->bar_height();
    REQUIRE(bar > 10);
    CHECK(r.chart().height() == kept);
    CHECK(p.details()->height() == kept + bar);
    p.details()->set_tab(Tab::Analysis);
    spin(30);
    CHECK(p.details()->analysis()->height() == kept);
    CHECK(p.chart_height() == kept);
    // A drag keeps the page's height, from either tab.
    drag_handle(split, -40);
    CHECK(p.chart_height() == p.details()->analysis()->height());
    CHECK(p.chart_height() == p.details()->height() - bar);
    CHECK(p.chart_height() > kept);
    p.details()->set_tab(Tab::Chart);
    spin(30);
    CHECK(r.chart().height() == p.chart_height());
    // As small as it goes: 120 px for the page, then the bar.
    drag_handle(split, 4000);
    CHECK(r.chart().height() == 120);
    CHECK(p.details()->height() == 120 + bar);
    // A window with too little room: the table keeps its minimum and the page what is left.
    drag_handle(split, -300);
    const int wanted = p.chart_height();
    p.resize(360, 380);
    spin(30);
    CHECK(p.chart_height() == wanted);
    CHECK(p.view()->height() >= p.view()->minimumHeight());
    CHECK(r.chart().height() == std::max(120, std::min(wanted, split->height() - split->handleWidth() - p.view()->minimumHeight() - bar)));
    CHECK(r.chart().height() < wanted);
    p.resize(360, 640);
    spin(30);
    CHECK(r.chart().height() == wanted);
    // A larger interface font makes the bar higher, not the page smaller.
    QFont big = p.font();
    big.setPointSize(big.pointSize() * 2);
    p.resize(360, 1200);
    spin(30);
    p.setFont(big);
    spin(50);
    CHECK(p.details()->bar_height() > bar);
    CHECK(r.chart().height() == wanted);
}

TEST_CASE("the tab is kept across a workspace save and restore, and a restore loads one symbol", "[watchlist][details][workspace]") {
    WinRig r;
    r.hist.set_provider(&r.provider);
    auto& wl = r.start(false);
    wl.details()->set_analysis_available(true);
    int saves = 0;
    QObject::connect(&wl, &ui::WatchlistPanel::state_changed, [&] { ++saves; });
    wl.view()->setCurrentIndex(wl.model()->index(2, 0));  // SPY
    wl.set_chart_on(true);
    CHECK(wl.state()["chart"].toObject()["tab"].toString() == "chart");
    saves = 0;
    wl.details()->tab_bar()->setCurrentIndex(1);
    CHECK(saves == 1);  // saved with the workspace
    CHECK(wl.state()["chart"].toObject()["tab"].toString() == "analysis");
    const auto on_analysis = wl.state();

    // Back on the chart with another row, then restored: the Analysis tab with SPY; the chart opens nothing for it.
    wl.details()->set_tab(Tab::Chart);
    wl.view()->setCurrentIndex(wl.model()->index(3, 0));  // QQQ
    REQUIRE(wait_until([&] { return r.chart().instrument().id == r.qqq.id; }, 2000));
    spin(100);
    r.provider.clear();
    wl.restore(on_analysis);
    spin(ui::WatchlistPanel::kChartRowDelayMs + 80);
    CHECK(wl.details()->tab() == Tab::Analysis);
    CHECK(wl.details()->tab_bar()->currentIndex() == 1);
    CHECK(wl.details()->analysis()->isVisible());
    CHECK(wl.details()->analysis()->instrument().id == r.spy.id);
    CHECK_FALSE(r.chart().instrument().valid());
    CHECK(r.provider.asked().isEmpty());

    // A workspace from before the tabs: the Chart tab, as it was.
    auto old = on_analysis;
    auto c = old["chart"].toObject();
    c.remove("tab");
    c["symbol"] = "QQQ";
    old["chart"] = c;
    const int attaches = r.chart().study_attaches();
    wl.restore(old);
    CHECK(r.chart().study_attaches() == attaches + 1);  // QQQ only, never SPY first
    CHECK(wl.details()->tab() == Tab::Chart);
    CHECK(r.chart().isVisible());
    CHECK(r.chart().instrument().id == r.qqq.id);
    CHECK_FALSE(wl.details()->analysis()->instrument().valid());
    spin(100);
    CHECK_FALSE(r.provider.asked().contains("SPY"));
}

TEST_CASE("the Analysis tab's heading: the symbol, its price and the feed's state, or why it is empty", "[watchlist][details]") {
    WlRig r;
    auto& p = r.make();
    p.details()->set_analysis_available(true);
    p.details()->set_tab(Tab::Analysis);
    const auto sym = make_stock(r.master, "LIVW", true);  // synthetic: its state doesn't depend on the clock
    p.add_symbol(sym);
    r.select(4);
    p.set_chart_on(true);
    const auto& an = *p.details()->analysis();
    CHECK(an.header().symbol() == "LIVW");
    CHECK(an.header().name() == "LIVW Synthetic Inc");
    CHECK(an.price_text().isEmpty());
    CHECK(an.message().isEmpty());
    CHECK(an.state_text() == "DEMO DATA (synthetic)");
    r.hub.publish(hub::FeedStatusTopic{sym.id}, hub::FeedStatus{sym.id, "live", {}});
    CHECK(wait_until([&] { return an.state_text() == "DEMO DATA (synthetic) · Live"; }, 2000));
    hub::TradeEvent t;
    t.instrument = sym.id;
    t.time = now_ms();
    t.price = 12.345;
    t.size = 100;
    r.hub.publish(hub::TradeTopic{sym.id}, t);
    CHECK(wait_until([&] { return !an.price_text().isEmpty(); }, 2000));
    CHECK(an.price_text() == fmt::price(12.345, auto_decimals(12.345)));
    auto* live = button(p, "Live");
    REQUIRE(live);
    live->setChecked(false);
    CHECK(an.state_text() == "DEMO DATA (synthetic) · Live off");
    // The page never makes the watchlist wider than the chart does: a long state is shortened.
    CHECK(an.minimumSizeHint().width() <= r.chart().minimumSizeHint().width());

    // No row, and another symbol: the last one's price goes.
    p.details()->show_row({}, {});
    CHECK(an.price_text().isEmpty());
    p.details()->show_row(sym, sym);
    CHECK_FALSE(an.price_text().isEmpty());  // the price held shows at once
    r.select(0);
    REQUIRE(wait_until([&] { return an.instrument().id == r.aapl.id; }, 2000));
    CHECK(an.price_text().isEmpty());

    // An option row: its underlying, and it says so. Unknown: why there is nothing.
    Instrument call;
    call.code = "AAPL261218C00250000";
    call.kind = InstrumentKind::Option;
    call.exchange = "USOPT";
    call.currency = "USD";
    call.multiplier = 100;
    call.option_root = "AAPL";
    call.underlying = r.aapl.id;
    call.expiry = QDate(2026, 12, 18);
    call.strike = 250;
    call.right = 'C';
    call.id = r.master.ensure(call);
    p.details()->show_row(call, r.aapl);
    CHECK(an.header().symbol() == "AAPL");
    CHECK(an.header().name() == "underlying of AAPL 18 Dec 26 250 C");
    p.details()->show_row(call, Instrument{});
    CHECK(an.message() == "No analysis for AAPL 18 Dec 26 250 C: its underlying stock isn't known");
    CHECK(an.price_text().isEmpty());
    CHECK(an.state_text().isEmpty());
    CHECK_FALSE(an.holds_demand());
    p.details()->show_row({}, {});
    CHECK(an.message() == "Select a symbol in the watchlist");
}

// ================================================================ pictures
TEST_CASE("the watchlist's chart, as pictures in both themes", "[.screenshot][watchlist][chart][gallery]") {
    // SWA_WATCHLIST_SHOT=<folder>: the app on the demo market with the watchlist's chart on DEMO1 and a default setup of
    // EMA 20 and RSI 14 (and a Trades layer, which the watchlist's chart leaves out). The other side panels are closed so
    // the watchlist has the column: app.png, watchlist.png, menu.png (its right-click menu, Interval open), option.png (an
    // option row: its underlying); "-light" for the light theme.
    const QString dir = qEnvironmentVariable("SWA_WATCHLIST_SHOT");
    if (dir.isEmpty()) return;
    REQUIRE(QDir().mkpath(dir));
    const QString pdir = QCoreApplication::applicationDirPath() + "/share/swa/plugins/";
    auto ma = trading::plugin::PluginModule::load((pdir + "swa_ma.ntfplugin" SWA_TEST_MODULE_SUFFIX).toStdString(), trading::plugin::TrustDecision{true, "test"});
    auto rsi = trading::plugin::PluginModule::load((pdir + "swa_rsi.ntfplugin" SWA_TEST_MODULE_SUFFIX).toStdString(), trading::plugin::TrustDecision{true, "test"});
    if (!ma || !rsi) SKIP("the bundled modules are built with the app (target swa_bundle)");
    for (const bool dark : {true, false}) {
        TempStores s;
        hub::DataHub hub;
        market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
        market::InstrumentMaster master(*s.market);
        demo::DemoMarket dm(hub, cal);
        for (const auto& in : dm.instruments()) master.ensure(in);
        history::HistoryService hist(*s.market, cal, master, hub);
        hist.set_provider(&dm);
        history::QuoteService quotes(hub, cal);
        indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
        host.set_module_lookup([&](const QString& id) -> std::optional<trading::plugin::PluginModule> {
            if (id == "swa.ma") return ma.value();
            if (id == "swa.rsi") return rsi.value();
            return std::nullopt;
        });
        QTemporaryDir tmp;
        scripting::BuildService builds(tmp.path() + "/sdk", tmp.path() + "/builds");
        options::OptionChainService chain(hub, master, cal, nullptr, [] { return now_ms(); });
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
        ctx.chain = &chain;
        ctx.option_capacity = [] { return 12; };
        ctx.demo = true;
        s.user->set_setting(store::keys::theme.name, QString(dark ? "dark" : "light"));
        const QJsonObject trades{{"id", "trades"}, {"kind", "trades"}, {"name", "Trades"}, {"visible", true}, {"items", QJsonArray{}}};
        save_default(*s.user,
                     setup_layers({item_json("ema20", "swa.ma", 0, {{"ma_type", "ema"}, {"length", 20}}), item_json("rsi14", "swa.rsi", 1)},
                                  {trades}));
        const QString suffix = dark ? ".png" : "-light.png";
        {
            ui::MainWindow win(ctx);
            win.resize(1600, 960);
            win.restore_workspace("none");
            auto* w = win.chart_windows().value(0);
            REQUIRE(w);
            w->set_instrument(*master.resolve("DEMO1"));
            w->set_interval(Interval::M5);
            win.show();
            spin(100);
            for (int k = 1; k < 4; ++k) win.panel_docks()[k]->closeDockWidget();
            spin(100);
            auto* wl = win.watchlist();
            wl->set_chart_on(true);
            auto& c = *wl->chart();
            REQUIRE(c.instrument().code == "DEMO1");
            auto computed = [&](const QString& uid) {
                const auto* st = host.study(uid);
                if (!st) return false;
                for (const auto& [k, plot] : st->model.plots)
                    if (!plot.values.empty() && std::isfinite(plot.values.back())) return true;
                return false;
            };
            REQUIRE(wait_until([&] { return computed(c.study_uid("ema20")) && computed(c.study_uid("rsi14")); }, 8000));
            spin(400);
            CHECK(win.grab().save(QDir(dir).filePath("app" + suffix)));
            CHECK(wl->grab().save(QDir(dir).filePath("watchlist" + suffix)));
            {  // its right-click menu (D9), with the Interval submenu open
                auto m = c.make_menu(&c);
                m->popup(c.mapToGlobal(QPoint(40, 60)));
                spin(100);
                auto* ivm = m->actions().value(3) ? m->actions()[3]->menu() : nullptr;
                REQUIRE(ivm);
                m->setActiveAction(m->actions()[3]);
                ivm->popup(m->mapToGlobal(QPoint(m->width(), m->actionGeometry(m->actions()[3]).top())));
                spin(100);
                QPixmap both(m->width() + ivm->width(), std::max(m->height(), ivm->height()));
                both.fill(Qt::transparent);
                {
                    QPainter painter(&both);
                    painter.drawPixmap(0, 0, m->grab());
                    painter.drawPixmap(m->width(), m->actionGeometry(m->actions()[3]).top(), ivm->grab());
                }
                CHECK(both.save(QDir(dir).filePath("menu" + suffix)));
                ivm->close();
                m->close();
            }
            // An option row: its underlying, and the header says so.
            Instrument call;
            call.code = "DEMO1261218C00170000";
            call.kind = InstrumentKind::Option;
            call.currency = "USD";
            call.multiplier = 100;
            call.option_root = "DEMO1";
            call.expiry = QDate(2026, 12, 18);
            call.strike = 170;
            call.right = 'C';
            call.synthetic = true;
            call.id = master.ensure(call);
            wl->add_symbol(call);
            wl->view()->setCurrentIndex(wl->model()->index(int(wl->model()->rows().size()) - 1, 0));
            spin(ui::WatchlistPanel::kChartRowDelayMs + 400);
            CHECK(c.header_name().startsWith("underlying of "));
            CHECK(wl->grab().save(QDir(dir).filePath("option" + suffix)));
        }
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
}
