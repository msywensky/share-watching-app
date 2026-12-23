// SPDX-License-Identifier: Apache-2.0
// Placing a bracket on the chart, B6 (docs/bracket-orders-plan.md, decision 0018): the entry type from where the price is,
// the ATR defaults through the framework's ta::atr, the draft's lines, the right-click items, the Bracket tool, typing and
// dragging, the three-leg confirmation, the frozen order and a demo bracket end to end. Offscreen; synthetic bars and the
// demo broker only.
#include <catch_amalgamated.hpp>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QToolButton>

#include "test_support.hpp"
#include "trading_rig.hpp"

#include "chart/chart_view.hpp"
#include "ui/app_context.hpp"
#include "ui/chart_bracket.hpp"
#include "ui/chart_window.hpp"
#include "ui/dialogs.hpp"
#include "ui/order_ticket.hpp"

using namespace swa_test;
using swa::market::BracketRole;
using swa::market::OrderType;
using swa::market::TickLadder;
using Catch::Approx;

namespace {

BarRec bar_at(Millis t, double o, double h, double l, double c) { return bar(t, o, h, l, c, 1000, 300000); }

struct BracketRig {
    TradeRig rig;
    TempStores s;
    market::MarketCalendar cal{*s.market, SWA_TEST_TZDATA};
    market::InstrumentMaster master{*s.market};
    history::HistoryService hist{*s.market, cal, master, rig.hub};
    indicators::IndicatorHost host{hist, master, cal, SWA_TEST_TZDATA};
    ui::AppContext ctx;
    std::unique_ptr<ui::ChartWindow> w;
    Instrument demo1;

    explicit BracketRig(demo::DemoBroker::Options o = {}) : rig(o) {
        ctx.hub = &rig.hub;
        ctx.market = s.market.get();
        ctx.user = s.user.get();
        ctx.calendar = &cal;
        ctx.master = &master;
        ctx.history = &hist;
        ctx.indicators = &host;
        ctx.orders = rig.svc.get();
        demo1 = TradeRig::stock();
        demo1.id = master.ensure(demo1);
        w = std::make_unique<ui::ChartWindow>(ctx, "chart-bracket");
        w->resize(1000, 520);
        w->set_instrument(demo1);
        bars();
        w->view()->set_render_log(true);
    }
    // 60 bars of 9.5 to 10.5: every true range is 1.0, so ATR(14) is 1.0.
    void bars() {
        auto series = std::make_shared<BarSeries>();
        for (int k = 0; k < 60; ++k) series->bars.push_back(bar_at(1'800'000'000'000 + k * 300000LL, 10.0, 10.5, 9.5, 10.1));
        series->interval = Interval::M5;
        w->view()->set_series(series, false);
    }
    ui::BracketTicket* ticket() const { return w->bracket_ticket(); }
    // The draft ready to review: the broker's contract found and nothing refused.
    bool ready() const { return ticket() && ticket()->review_button()->isEnabled(); }
    const chart::OrderLine* line(const QString& ref) const {
        for (const auto& l : w->view()->order_overlay().lines)
            if (l.order_ref == ref) return &l;
        return nullptr;
    }
    int line_index(const QString& ref) const {
        const auto& lines = w->view()->order_overlay().lines;
        for (int i = 0; i < lines.size(); ++i)
            if (lines[i].order_ref == ref) return i;
        return -1;
    }
    // A point on a line, from the last paint: the middle of the band where the view finds the line itself, at `x_frac` of
    // the view's width. None found: (-1, -1).
    QPointF on_line(const QString& ref, double x_frac = 0.5) const {
        const auto* v = w->view();
        const int x = int(v->width() * x_frac);
        int lo = -1, hi = -1;
        for (int y = 0; y < v->height(); ++y) {
            const auto hit = v->order_at(QPoint(x, y));
            if (hit.order_ref == ref && hit.part == chart::ChartView::OrderPart::Line) {
                if (lo < 0) lo = y;
                hi = y;
            }
        }
        return lo < 0 ? QPointF(-1, -1) : QPointF(x, (lo + hi) / 2.0);
    }
    void paint() {
        w->show();
        spin(50);
        bars();
        (void)w->view()->grab();
    }
    void mouse(QEvent::Type type, QPointF at, Qt::MouseButton button = Qt::LeftButton) {
        const Qt::MouseButtons held = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::MouseButtons(Qt::LeftButton);
        QMouseEvent e(type, at, w->view()->mapToGlobal(at), type == QEvent::MouseMove ? Qt::NoButton : button, held, Qt::NoModifier);
        QApplication::sendEvent(w->view(), &e);
    }
};

QAction* action(QMenu& m, const QString& name) {
    for (auto* a : m.actions())
        if (a->objectName() == name) return a;
    return nullptr;
}

}  // namespace

TEST_CASE("a bracket's entry is a limit or a stop by where its price is against the market", "[chart][bracket]") {
    using market::Side;
    CHECK(ui::bracket_entry_type(Side::Buy, 9.80, 10.00) == OrderType::Limit);
    CHECK(ui::bracket_entry_type(Side::Buy, 10.20, 10.00) == OrderType::Stop);
    CHECK(ui::bracket_entry_type(Side::Sell, 10.20, 10.00) == OrderType::Limit);
    CHECK(ui::bracket_entry_type(Side::Sell, 9.80, 10.00) == OrderType::Stop);
    CHECK(ui::bracket_entry_type(Side::Buy, 10.00, 10.00) == OrderType::Limit);  // at the market
    CHECK(ui::bracket_entry_type(Side::Sell, 9.80, kNaN) == OrderType::Limit);   // no market known
}

TEST_CASE("the chart's ATR is the framework's ta::atr over the chart's real bars", "[chart][bracket]") {
    // Wilder's ATR by hand: the first 14 true ranges averaged, then (prev × 13 + tr) / 14.
    QVector<BarRec> bars;
    std::vector<double> tr;
    double prev_c = kNaN;
    for (int k = 0; k < 40; ++k) {
        const double base = 50 + std::sin(k * 0.7) * 3;
        const double h = base + 0.5 + (k % 5) * 0.1, l = base - 0.4 - (k % 3) * 0.2, c = base + ((k % 2) ? 0.2 : -0.1);
        bars.push_back(bar_at(1'800'000'000'000 + k * 60000LL, base, h, l, c));
        tr.push_back(std::isfinite(prev_c) ? std::max({h - l, std::abs(h - prev_c), std::abs(l - prev_c)}) : h - l);
        prev_c = c;
    }
    double atr = 0;
    for (int i = 0; i < 14; ++i) atr += tr[i] / 14;
    for (std::size_t i = 14; i < tr.size(); ++i) atr = (atr * 13 + tr[i]) / 14;
    const auto got = ui::chart_atr(bars, 14, SWA_TEST_TZDATA);
    REQUIRE(got);
    CHECK(*got == Approx(atr).epsilon(1e-9));
    // A placeholder bar is skipped, not counted as a range of zero.
    QVector<BarRec> gap = bars;
    BarRec hole = gap.back();
    hole.t += 60000;
    hole.t_end = hole.t + 60000;
    hole.status = kBarMissing;
    hole.h = hole.l = hole.o = hole.c = kNaN;
    gap.push_back(hole);
    const auto with_gap = ui::chart_atr(gap, 14, SWA_TEST_TZDATA);
    REQUIRE(with_gap);
    CHECK(*with_gap == Approx(atr).epsilon(1e-9));
    // Too few bars: none.
    CHECK_FALSE(ui::chart_atr(bars.mid(0, 14), 14, SWA_TEST_TZDATA));
}

TEST_CASE("a bracket's target and stop start at ATR multiples from the entry, on the tick", "[chart][bracket]") {
    using market::Side;
    ui::BracketDefaults d{1.0, 2.0, 5};  // 1 × ATR stop, 2 × ATR target, a stop-limit 5 ticks past its stop
    TickLadder cents;
    cents.tiers = {{0, 0.01}};
    ui::BracketPlan buy;
    buy.side = Side::Buy;
    buy.entry = 10.00;
    buy.quantity = 100;
    ui::place_exits(buy, 0.2034, d, cents);
    CHECK(buy.stop == Approx(9.80));
    CHECK(buy.target == Approx(10.41));
    CHECK(buy.stop_limit == Approx(9.75));
    CHECK(buy.risk() == Approx(0.20));
    CHECK(buy.reward() == Approx(0.41));
    ui::BracketPlan sell = buy;
    sell.side = Side::Sell;
    ui::place_exits(sell, 0.2034, d, cents);
    CHECK(sell.stop == Approx(10.20));
    CHECK(sell.target == Approx(9.59));
    CHECK(sell.stop_limit == Approx(10.25));
    // No ATR (too few bars): 1 % of the price stands in for it.
    ui::BracketPlan none = buy;
    ui::place_exits(none, std::nullopt, d, cents);
    CHECK(none.stop == Approx(9.90));
    CHECK(none.target == Approx(10.20));
    // A tiny ATR still leaves a tick each side.
    ui::BracketPlan tiny = buy;
    ui::place_exits(tiny, 0.0001, d, cents);
    CHECK(tiny.stop == Approx(9.99));
    CHECK(tiny.target == Approx(10.01));
    // The settings' multiples.
    ui::BracketDefaults wide{1.5, 3.0, 2};
    ui::BracketPlan w = buy;
    ui::place_exits(w, 0.2, wide, cents);
    CHECK(w.stop == Approx(9.70));
    CHECK(w.target == Approx(10.60));
    CHECK(w.stop_limit == Approx(9.68));
    CHECK(ui::snap_price(10.004, {}) == Approx(10.00));
    CHECK(ui::snap_price(0.12345, {}) == Approx(0.1235));
}

TEST_CASE("a draft's lines are dashed, with the P&L and R at each exit", "[chart][bracket]") {
    ui::BracketPlan p;
    p.side = market::Side::Buy;
    p.quantity = 100;
    p.entry = 10.00;
    p.target = 10.40;
    p.stop = 9.80;
    const auto lines = ui::bracket_draft_lines(p, 2, "USD");
    REQUIRE(lines.size() == 3);
    for (const auto& l : lines) {
        CHECK(l.draft);
        CHECK(l.grip);
        CHECK_FALSE(l.cancellable);
        CHECK(l.state == "DRAFT");
    }
    CHECK(lines[0].order_ref == ui::kDraftEntryRef);
    CHECK(lines[0].text == "ENTRY BUY LMT 100 10.00");
    CHECK(lines[0].colour == chart::TradeColourRole::Buy);
    CHECK(lines[1].text == "TP SELL LMT 100 10.40");
    CHECK(lines[1].pnl == QString::fromUtf8("+$40.00 · 2.0R"));
    CHECK(lines[1].colour == chart::TradeColourRole::Win);
    CHECK(lines[2].text == "SL SELL STP 100 9.80");
    CHECK(lines[2].pnl == QString::fromUtf8("-$20.00 · -1.0R"));
    CHECK(lines[2].colour == chart::TradeColourRole::Loss);
    // A market entry is drawn at the market when the draft started.
    p.entry_type = OrderType::Market;
    p.entry = kNaN;
    p.reference = 10.02;
    const auto m = ui::bracket_draft_lines(p, 2, "USD");
    REQUIRE(m.size() == 3);
    CHECK(m[0].price == Approx(10.02));
    CHECK(m[0].text == QString::fromUtf8("ENTRY BUY MKT 100 ≈ 10.02"));
    // The service's draft: Day, the entry's price in the field its type uses.
    p.entry_type = OrderType::Stop;
    p.entry = 10.30;
    p.stop_type = OrderType::StopLimit;
    p.stop_limit = 9.75;
    const auto d = ui::bracket_draft(p, "demo", "DEMO001", TradeRig::stock(), std::nullopt);
    CHECK(d.entry.type == OrderType::Stop);
    CHECK(d.entry.stop_price == Approx(10.30));
    CHECK_FALSE(std::isfinite(d.entry.limit_price));
    CHECK(d.entry.tif == market::Tif::Day);
    CHECK(d.stop_type == OrderType::StopLimit);
    CHECK(d.stop_limit_price == Approx(9.75));
}

TEST_CASE("the chart's menu offers a bracket at the price, its entry type from where the market is", "[chart][bracket]") {
    BracketRig c;
    QString why0;
    wait_until([&] { return c.w->bracket_allowed(&why0); }, 2000);
    INFO(why0.toStdString());
    REQUIRE(c.w->bracket_allowed());
    // The market is 10.025 (the rig's quote): 9.80 is below it, 10.40 above.
    {
        QMenu m;
        c.w->fill_bracket_menu(&m, 9.80);
        auto* buy = action(m, "bracket_buy_at");
        auto* sell = action(m, "bracket_sell_at");
        REQUIRE(buy);
        REQUIRE(sell);
        CHECK(buy->text() == QString::fromUtf8("Buy bracket at 9.80 · limit entry"));
        CHECK(OrderType(buy->data().toInt()) == OrderType::Limit);
        CHECK(sell->text() == QString::fromUtf8("Sell bracket at 9.80 · stop entry"));
        CHECK(OrderType(sell->data().toInt()) == OrderType::Stop);
        CHECK(action(m, "bracket_buy_market"));
        CHECK(action(m, "bracket_sell_market"));
    }
    {
        QMenu m;
        c.w->fill_bracket_menu(&m, 10.40);
        CHECK(OrderType(action(m, "bracket_buy_at")->data().toInt()) == OrderType::Stop);
        CHECK(OrderType(action(m, "bracket_sell_at")->data().toInt()) == OrderType::Limit);
    }
    {
        QMenu m;  // off the plot: only the at-market items
        c.w->fill_bracket_menu(&m, std::nullopt);
        CHECK_FALSE(action(m, "bracket_buy_at"));
        CHECK(action(m, "bracket_buy_market"));
    }
    CHECK(c.w->bracket_button()->isVisibleTo(c.w.get()));
    SECTION("not on Renko or Kagi") {
        c.w->set_chart_type(chart::ChartType::Renko);
        QString why;
        CHECK_FALSE(c.w->bracket_allowed(&why));
        CHECK(why.contains("Renko"));
        QMenu m;
        c.w->fill_bracket_menu(&m, 9.80);
        CHECK(m.actions().isEmpty());
        CHECK_FALSE(c.w->bracket_button()->isVisibleTo(c.w.get()));
    }
    SECTION("not when trading is off for the account, and an open draft goes") {
        c.w->start_bracket(market::Side::Buy, 9.80);
        REQUIRE(c.ticket());
        c.rig.svc->set_account_enabled("demo", "DEMO001", false);
        REQUIRE(wait_until([&] { return !c.w->bracket_allowed(); }, 2000));
        REQUIRE(wait_until([&] { return c.ticket() == nullptr; }, 2000));
        CHECK(c.line(ui::kDraftEntryRef) == nullptr);
        QMenu m;
        c.w->fill_bracket_menu(&m, 9.80);
        CHECK(m.actions().isEmpty());
    }
}

TEST_CASE("a new draft starts from the chart's ATR and the settings, and its lines follow the ticket", "[chart][bracket]") {
    BracketRig c;
    SECTION("the default multiples: 1 × and 2 × ATR(14) = 1.0") {
        c.w->start_bracket(market::Side::Buy, 9.80);
        REQUIRE(c.ticket());
        const auto& p = c.ticket()->plan();
        CHECK(p.side == market::Side::Buy);
        CHECK(p.entry_type == OrderType::Limit);
        CHECK(p.entry == Approx(9.80));
        CHECK(p.stop == Approx(8.80));
        CHECK(p.target == Approx(11.80));
        CHECK(p.quantity == 1);  // the order ticket's first share button (default 1, 5, 10, 100)
        REQUIRE(c.line(ui::kDraftTargetRef));
        CHECK(c.line(ui::kDraftTargetRef)->price == Approx(11.80));
        CHECK(c.line(ui::kDraftStopRef)->draft);
        CHECK(c.ticket()->summary()->text() == QString::fromUtf8("Risk $1.00 · Reward $2.00 · Ratio 1 : 2.0"));
    }
    SECTION("Settings → Trading's multiples") {
        c.s.user->set_setting(store::keys::bracket_stop_atr.name, 0.5);
        c.s.user->set_setting(store::keys::bracket_target_atr.name, 1.5);
        c.w->start_bracket(market::Side::Sell, 10.40);
        REQUIRE(c.ticket());
        const auto& p = c.ticket()->plan();
        CHECK(p.entry_type == OrderType::Limit);  // a sell above the market
        CHECK(p.stop == Approx(10.90));
        CHECK(p.target == Approx(8.90));
    }
    SECTION("at the market") {
        c.w->start_bracket(market::Side::Buy, std::nullopt);
        REQUIRE(c.ticket());
        const auto& p = c.ticket()->plan();
        CHECK(p.entry_type == OrderType::Market);
        CHECK(p.entry_level() == Approx(10.05));  // a buy is judged against the ask
        CHECK_FALSE(c.ticket()->entry_box()->isEnabled());
    }
    SECTION("typing moves the lines; the entry's type follows its price; the exits move with the entry") {
        c.w->start_bracket(market::Side::Buy, 9.80);
        REQUIRE(c.ticket());
        c.ticket()->target_box()->setValue(11.00);
        CHECK(c.ticket()->plan().target == Approx(11.00));
        CHECK(c.line(ui::kDraftTargetRef)->price == Approx(11.00));
        c.ticket()->entry_box()->setValue(10.30);  // above the market: a buy stop
        CHECK(c.ticket()->plan().entry_type == OrderType::Stop);
        CHECK(c.ticket()->entry_type_box()->currentData().toInt() == int(OrderType::Stop));
        CHECK(c.ticket()->plan().target == Approx(11.50));
        CHECK(c.ticket()->plan().stop == Approx(9.30));
        CHECK(c.line(ui::kDraftEntryRef)->text.startsWith("ENTRY BUY STP"));
        // Sell: the exits go to the other side at the same distances, and the entry's type follows.
        c.ticket()->sell_button()->click();
        CHECK(c.ticket()->plan().side == market::Side::Sell);
        CHECK(c.ticket()->plan().entry_type == OrderType::Limit);
        CHECK(c.ticket()->plan().target == Approx(9.10));
        CHECK(c.ticket()->plan().stop == Approx(11.30));
        // A stop-limit stop loss: its limit 10 ticks past the stop.
        c.ticket()->stop_type_box()->setCurrentIndex(c.ticket()->stop_type_box()->findData(int(OrderType::StopLimit)));
        CHECK(c.ticket()->plan().stop_limit == Approx(11.40));
        CHECK(c.line(ui::kDraftStopRef)->text.endsWith("11.30 / 11.40"));
    }
    SECTION("Discard and Esc end the draft") {
        c.w->start_bracket(market::Side::Buy, 9.80);
        REQUIRE(c.ticket());
        c.ticket()->discard_button()->click();
        CHECK(c.ticket() == nullptr);
        CHECK(c.line(ui::kDraftEntryRef) == nullptr);
        c.w->start_bracket(market::Side::Buy, 9.80);
        REQUIRE(c.ticket());
        QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(c.w->view(), &esc);
        CHECK(c.ticket() == nullptr);
    }
}

TEST_CASE("dragging a draft line and typing in the ticket agree", "[chart][bracket]") {
    BracketRig c;
    // Exits inside the bars' 9.5 to 10.5, where the lines are drawn (they never change the scale).
    c.s.user->set_setting(store::keys::bracket_stop_atr.name, 0.2);
    c.s.user->set_setting(store::keys::bracket_target_atr.name, 0.4);
    c.w->start_bracket(market::Side::Buy, 9.80);
    REQUIRE(c.ticket());
    c.paint();
    const int tp = c.line_index(ui::kDraftTargetRef);
    REQUIRE(tp >= 0);
    // Press on the target's line and move 30 px down: the price under the pointer, snapped, in the ticket and on the line.
    const QPointF from = c.on_line(ui::kDraftTargetRef);
    REQUIRE(from.y() >= 0);
    const QPointF to = from + QPointF(0, 30);
    const auto expect = c.w->view()->price_at(to.toPoint());
    REQUIRE(expect);
    c.mouse(QEvent::MouseButtonPress, from);
    CHECK(c.w->view()->dragging_order());
    c.mouse(QEvent::MouseMove, to);
    const double snapped = ui::snap_price(*expect, {});
    CHECK(c.ticket()->plan().target == Approx(snapped));
    CHECK(c.ticket()->target_box()->value() == Approx(snapped));
    CHECK(c.line(ui::kDraftTargetRef)->price == Approx(snapped));
    c.mouse(QEvent::MouseButtonRelease, to);
    CHECK_FALSE(c.w->view()->dragging_order());
    // The entry drags the exits with it.
    (void)c.w->view()->grab();
    const QPointF efrom = c.on_line(ui::kDraftEntryRef, 0.7);
    REQUIRE(efrom.y() >= 0);
    const double gap = c.ticket()->plan().target - c.ticket()->plan().entry;
    const QPointF eto = efrom + QPointF(0, -20);
    const auto eprice = c.w->view()->price_at(eto.toPoint());
    REQUIRE(eprice);
    c.mouse(QEvent::MouseButtonPress, efrom);
    c.mouse(QEvent::MouseMove, eto);
    c.mouse(QEvent::MouseButtonRelease, eto);
    CHECK(c.ticket()->plan().entry == Approx(ui::snap_price(*eprice, {})));
    CHECK(c.ticket()->plan().target - c.ticket()->plan().entry == Approx(gap));
    // A working order's line isn't dragged in B6: a press on it doesn't start a drag.
    CHECK(c.w->view()->order_overlay().lines.size() == 3);
}

TEST_CASE("a draft is drawn as its line alone, with its price on the axis", "[chart][bracket]") {
    BracketRig c;
    c.s.user->set_setting(store::keys::bracket_stop_atr.name, 0.2);
    c.s.user->set_setting(store::keys::bracket_target_atr.name, 0.4);
    c.w->view()->set_render_log(true);
    c.w->start_bracket(market::Side::Buy, 9.80);
    REQUIRE(c.ticket());
    c.paint();
    const auto* v = c.w->view();
    const QStringList log = v->render_log();
    // Where a working line's tag would end, just inside the price axis.
    const int right = v->width() - v->price_axis_width() - 3;
    for (const char* ref : {ui::kDraftEntryRef, ui::kDraftTargetRef, ui::kDraftStopRef}) {
        CAPTURE(ref);
        const int i = c.line_index(ref);
        REQUIRE(i >= 0);
        // No tag, grip or close: the ticket shows the order, the P&L and the R.
        CHECK(v->order_tag_rect(i).isEmpty());
        CHECK(v->order_grip_rect(i).isEmpty());
        CHECK(v->order_close_rect(i).isEmpty());
        // The line runs across the plot to the axis, through where a tag would be, and is what a press there finds.
        const QPointF on = c.on_line(ref);
        REQUIRE(on.y() >= 0);
        const auto hit = v->order_at(QPoint(right, int(std::lround(on.y()))));
        CHECK(hit.order_ref == ref);
        CHECK(hit.part == chart::ChartView::OrderPart::Line);
        // Its price stays on the axis.
        CHECK(log.contains("order axis tag " + QString::number(c.line(ref)->price, 'f', 2)));
    }
    // The ticket's hint names the line, not a tag.
    const auto labels = c.ticket()->findChildren<QLabel*>();
    CHECK(std::any_of(labels.cbegin(), labels.cend(), [](const QLabel* l) { return l->text().startsWith("Drag a line to move a price."); }));
}

TEST_CASE("the Bracket tool drops the entry where the chart is clicked", "[chart][bracket]") {
    BracketRig c;
    c.paint();
    REQUIRE(c.w->bracket_button()->isVisibleTo(c.w.get()));
    c.w->bracket_button()->setChecked(true);
    CHECK(c.w->view()->bracket_tool());
    // The ghost line follows the pointer.
    const QPoint at(300, 200);
    const auto price = c.w->view()->price_at(at);
    REQUIRE(price);
    c.mouse(QEvent::MouseMove, at);
    c.w->view()->repaint();
    const auto log = c.w->view()->overlay_log();
    CHECK(std::any_of(log.cbegin(), log.cend(), [](const QString& s) { return s.startsWith("bracket ghost "); }));
    c.mouse(QEvent::MouseButtonPress, at);
    c.mouse(QEvent::MouseButtonRelease, at);
    REQUIRE(c.ticket());
    CHECK(c.ticket()->plan().entry == Approx(ui::snap_price(*price, {})));
    CHECK_FALSE(c.w->bracket_button()->isChecked());
    CHECK_FALSE(c.w->view()->bracket_tool());
    // Esc leaves the tool first, then discards the draft.
    c.w->bracket_button()->setChecked(true);
    QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(c.w->view(), &esc);
    CHECK_FALSE(c.w->view()->bracket_tool());
    CHECK(c.ticket());
    QKeyEvent esc2(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(c.w->view(), &esc2);
    CHECK(c.ticket() == nullptr);
}

TEST_CASE("Review 3 orders shows one confirmation for the three legs and sends what was confirmed", "[chart][bracket]") {
    BracketRig c;
    c.w->start_bracket(market::Side::Buy, 9.80);
    REQUIRE(c.ticket());
    REQUIRE(wait_until([&] { return c.ready(); }, 3000));
    const double target = c.ticket()->plan().target, stop = c.ticket()->plan().stop;
    SECTION("the dialog's rows, Back sends nothing") {
        QStringList rows;
        bool back_default = false;
        c.ticket()->on_confirm_dialog = [&](ui::BracketConfirmDialog* d) {
            rows = d->rows();
            for (auto* b : d->findChildren<QPushButton*>())
                if (b->text() == "Back") back_default = b->isDefault() && !d->place_button()->isDefault();
            QTimer::singleShot(0, d, [d] { d->reject(); });
        };
        c.ticket()->review_button()->click();
        REQUIRE(rows.size() == 3);
        CHECK(rows[0] == "1 | Entry | BUY | 1 | Limit 9.80 | DAY | Sent first");
        CHECK(rows[1] == QString("2 | Take profit | SELL | 1 | Limit %1 | DAY | Waits for 1 · OCO with 3").arg(target, 0, 'f', 2));
        CHECK(rows[2] == QString("3 | Stop loss | SELL | 1 | Stop %1 | DAY | Waits for 1 · OCO with 2").arg(stop, 0, 'f', 2));
        CHECK(back_default);
        CHECK(c.rig.svc->orders().empty());
        CHECK(c.ticket());
        CHECK(c.ticket()->status()->text() == "Not sent.");
    }
    SECTION("frozen: a change to the ticket while the dialog is open isn't what is sent") {
        c.ticket()->on_confirm_dialog = [&](ui::BracketConfirmDialog* d) {
            c.ticket()->target_box()->setValue(13.00);  // ignored: the plan is frozen while it is sent
            c.ticket()->set_line_price(ui::kDraftStopRef, 9.00);
            CHECK(c.ticket()->plan().target == Approx(target));
            CHECK(c.line(ui::kDraftTargetRef)->price == Approx(target));
            QTimer::singleShot(0, d, [d] { d->place_button()->click(); });
        };
        c.ticket()->review_button()->click();
        REQUIRE(c.rig.svc->orders().size() == 3);
        for (const auto& o : c.rig.svc->orders()) {
            if (o.request.bracket_role == BracketRole::TakeProfit) CHECK(o.request.limit_price == Approx(target));
            if (o.request.bracket_role == BracketRole::StopLoss) CHECK(o.request.stop_price == Approx(stop));
        }
    }
    SECTION("an expired confirmation can't be placed") {
        const auto conf = c.rig.svc->confirm_bracket(c.ticket()->draft(), {});
        REQUIRE(conf);
        Millis now = 1000;
        auto shown = *conf;
        shown.expires_at = 31000;
        ui::BracketConfirmDialog d(shown, {}, [&] { return now; });
        CHECK(d.place_button()->isEnabled());
        CHECK(d.countdown()->text() == "Expires in 30 s");
        now = 31001;
        REQUIRE(wait_until([&] { return !d.place_button()->isEnabled(); }, 2000));
        CHECK(d.expired());
        CHECK_FALSE(d.place_button()->isEnabled());
    }
    SECTION("the chart's account changing under the dialog abandons it") {
        c.ticket()->on_confirm_dialog = [&](ui::BracketConfirmDialog* d) {
            QTimer::singleShot(0, d, [&c] { c.rig.svc->set_account_enabled("demo", "DEMO001", false); });
            QTimer::singleShot(200, d, [d] {
                if (d->isVisible()) d->place_button()->click();
            });
        };
        c.ticket()->review_button()->click();
        CHECK(c.rig.svc->orders().empty());
        REQUIRE(wait_until([&] { return c.ticket() == nullptr; }, 2000));  // closed once the dialog has gone
    }
    SECTION("the chart's symbol changing under the dialog abandons it (the account would still take it)") {
        auto other = TradeRig::stock("DEMO2");
        other.id = c.master.ensure(other);
        c.ticket()->on_confirm_dialog = [&](ui::BracketConfirmDialog* d) {
            QTimer::singleShot(0, d, [&c, other] { c.w->set_instrument(other); });
            QTimer::singleShot(300, d, [d] {
                if (d->isVisible()) d->place_button()->click();
            });
        };
        c.ticket()->review_button()->click();
        CHECK(c.rig.svc->orders().empty());
        REQUIRE(wait_until([&] { return c.ticket() == nullptr; }, 2000));
    }
    SECTION("Enter in the dialog doesn't place") {
        c.ticket()->on_confirm_dialog = [](ui::BracketConfirmDialog* d) {
            QTimer::singleShot(0, d, [d] {
                QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
                QApplication::sendEvent(d, &enter);
            });
            QTimer::singleShot(500, d, [d] {
                if (d->isVisible()) d->reject();
            });
        };
        c.ticket()->review_button()->click();
        CHECK(c.rig.svc->orders().empty());
    }
}

TEST_CASE("a demo bracket placed from the chart goes from dashed draft lines to the working bracket", "[chart][bracket]") {
    BracketRig c;
    c.w->start_bracket(market::Side::Buy, 9.80);
    REQUIRE(wait_until([&] { return c.ready(); }, 3000));
    c.ticket()->on_confirm_dialog = [](ui::BracketConfirmDialog* d) { QTimer::singleShot(0, d, [d] { d->place_button()->click(); }); };
    c.ticket()->review_button()->click();
    REQUIRE(c.rig.svc->orders().size() == 3);
    CHECK(c.ticket() == nullptr);
    QString bracket_id;
    for (const auto& o : c.rig.svc->orders()) {
        CHECK(o.request.tif == market::Tif::Day);
        CHECK_FALSE(o.request.bracket_id.isEmpty());
        bracket_id = o.request.bracket_id;
    }
    REQUIRE(wait_until(
        [&] {
            const auto& lines = c.w->view()->order_overlay().lines;
            return lines.size() == 3 && std::none_of(lines.cbegin(), lines.cend(), [](const chart::OrderLine& l) { return l.draft; });
        },
        3000));
    const auto& lines = c.w->view()->order_overlay().lines;
    CHECK(std::count_if(lines.cbegin(), lines.cend(), [](const chart::OrderLine& l) { return l.state == "HELD"; }) == 2);
    CHECK(c.rig.svc->bracket_orders(bracket_id).size() == 3);
}

TEST_CASE("Settings → Trading keeps the bracket's starting multiples", "[chart][bracket][settings]") {
    BracketRig c;
    ui::TradingPage page(c.ctx);
    REQUIRE(page.bracket_stop_atr());
    CHECK(page.bracket_stop_atr()->value() == Approx(1.0));
    CHECK(page.bracket_target_atr()->value() == Approx(2.0));
    CHECK(page.bracket_stop_limit_ticks()->value() == 10);
    page.bracket_stop_atr()->setValue(0.8);
    page.bracket_target_atr()->setValue(2.4);
    page.bracket_stop_limit_ticks()->setValue(3);
    page.save();
    const auto d = ui::BracketDefaults::load(c.s.user.get());
    CHECK(d.stop_atr == Approx(0.8));
    CHECK(d.target_atr == Approx(2.4));
    CHECK(d.stop_limit_ticks == 3);
    // A stored value out of range falls back to the default.
    c.s.user->set_setting(store::keys::bracket_stop_atr.name, -4);
    CHECK(ui::BracketDefaults::load(c.s.user.get()).stop_atr == Approx(1.0));
}

TEST_CASE("a bracket draft on the chart, as a picture", "[.screenshot][chart][bracket]") {
    // SWA_BRACKET_SHOT=<png>: the draft's lines and its ticket over the chart.
    const QString path = qEnvironmentVariable("SWA_BRACKET_SHOT");
    if (path.isEmpty()) return;
    BracketRig c;
    c.s.user->set_setting(store::keys::bracket_stop_atr.name, 0.2);
    c.s.user->set_setting(store::keys::bracket_target_atr.name, 0.4);
    c.w->start_bracket(market::Side::Buy, 9.80);
    REQUIRE(wait_until([&] { return c.ready(); }, 3000));
    c.paint();
    CHECK(c.w->grab().save(path));
}

TEST_CASE("a broker that takes no stop entry in a bracket refuses it before the confirmation", "[chart][bracket]") {
    demo::DemoBroker::Options o;
    o.no_stop_bracket_entry = true;
    BracketRig c(o);
    REQUIRE(wait_until([&] { return c.w->bracket_allowed(); }, 2000));
    // The menu offers it greyed.
    QMenu m;
    c.w->fill_bracket_menu(&m, 10.40);
    auto* stop = action(m, "bracket_buy_at");
    REQUIRE(stop);
    CHECK(OrderType(stop->data().toInt()) == OrderType::Stop);
    CHECK_FALSE(stop->isEnabled());
    CHECK(action(m, "bracket_sell_at")->isEnabled());  // a sell limit above the market
    // The service refuses it, so Review stays off and nothing is journalled.
    c.w->start_bracket(market::Side::Buy, 10.40);
    REQUIRE(c.ticket());
    CHECK(c.ticket()->plan().entry_type == OrderType::Stop);
    REQUIRE(wait_until([&] {
        const auto& is = c.ticket()->issues();
        return std::any_of(is.cbegin(), is.cend(), [](const Issue& i) { return i.code == "bracket.entry.type"; });
    }, 3000));
    CHECK_FALSE(c.ticket()->review_button()->isEnabled());
    CHECK_FALSE(c.rig.svc->confirm_bracket(c.ticket()->draft(), {}));
    CHECK(c.rig.svc->orders().empty());
}

TEST_CASE("on Heikin Ashi the draft starts from the real bars, never the averages", "[chart][bracket]") {
    BracketRig c;
    c.rig.have_quote = false;  // the market falls back to the chart's last close
    c.w->set_chart_type(chart::ChartType::HeikinAshi);
    c.bars();
    REQUIRE(c.w->bracket_allowed());
    c.w->start_bracket(market::Side::Buy, std::nullopt);
    REQUIRE(c.ticket());
    // The real close is 10.10; a Heikin Ashi close would be (10 + 10.5 + 9.5 + 10.1) / 4 = 10.025.
    CHECK(c.ticket()->plan().entry_level() == Approx(10.10));
    CHECK(c.ticket()->plan().stop == Approx(9.10));  // ATR(14) of the real bars: 1.0
}

TEST_CASE("Esc leaves a drawing tool without discarding the draft, and a drawing tool ends the Bracket tool", "[chart][bracket]") {
    BracketRig c;
    c.paint();
    c.w->start_bracket(market::Side::Buy, 9.80);
    REQUIRE(c.ticket());
    c.w->view()->set_tool(chart::DrawTool::TrendLine);
    QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(c.w->view(), &esc);
    CHECK(c.w->view()->tool() == chart::DrawTool::None);
    CHECK(c.ticket());  // only the tool went
    c.w->bracket_button()->setChecked(true);
    REQUIRE(c.w->view()->bracket_tool());
    c.w->view()->set_tool(chart::DrawTool::TrendLine);
    CHECK_FALSE(c.w->view()->bracket_tool());
    CHECK_FALSE(c.w->bracket_button()->isChecked());
}

TEST_CASE("a warning's box stays while the warning does, so a click on it isn't lost", "[chart][bracket]") {
    BracketRig c;
    c.w->start_bracket(market::Side::Buy, 9.80);
    REQUIRE(wait_until([&] { return c.ready(); }, 3000));
    c.ticket()->stop_type_box()->setCurrentIndex(c.ticket()->stop_type_box()->findData(int(OrderType::StopLimit)));
    auto* box = c.ticket()->findChild<QCheckBox*>("bracket_ack_bracket.stoplimit");
    REQUIRE(box);
    CHECK_FALSE(c.ticket()->review_button()->isEnabled());
    // A recheck (a quote, a position, here the quantity) keeps the same box.
    c.ticket()->quantity_box()->setValue(3);
    spin(20);
    CHECK(c.ticket()->findChild<QCheckBox*>("bracket_ack_bracket.stoplimit") == box);
    box->click();
    REQUIRE(wait_until([&] { return c.ticket()->review_button()->isEnabled(); }, 2000));
}
