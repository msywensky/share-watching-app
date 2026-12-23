// SPDX-License-Identifier: Apache-2.0
// Order lines on the chart, B5 (docs/bracket-orders-plan.md, decision 0018 D1, D2): the builder over the order service,
// the view's lines, tags, axis tags and hit geometry in both themes, × on a tag, and the window's account chip and cancel.
// Display only: nothing is dragged yet. Offscreen; synthetic orders on the demo broker only.
#include <catch_amalgamated.hpp>

#include <QApplication>
#include <QMenu>
#include <QMouseEvent>
#include <QToolButton>

#include "test_support.hpp"
#include "trading_rig.hpp"

#include "chart/chart_view.hpp"
#include "ui/app_context.hpp"
#include "ui/chart_orders.hpp"
#include "ui/chart_window.hpp"

using namespace swa_test;
using swa::chart::OrderLine;
using swa::chart::OrderLineRole;
using swa::chart::TradeColourRole;
using swa::market::BracketRole;
using swa::market::OrderType;
using swa::orders::BracketDraft;

namespace {

BracketDraft bracket(TradeRig& rig, Side side, double qty, double entry, double target, double stop) {
    BracketDraft d;
    d.entry = rig.request(TradeRig::stock(), side, qty, entry);
    d.target_price = target;
    d.stop_type = OrderType::Stop;
    d.stop_price = stop;
    return d;
}

swa::orders::BracketSubmitResult send_bracket(TradeRig& rig, const BracketDraft& d) {
    QVector<Issue> list;
    auto c = rig.svc->confirm_bracket(d, {}, &list);
    REQUIRE(c);
    return rig.svc->submit_bracket(*c);
}

bool all_of_state(TradeRig& rig, const swa::orders::BracketSubmitResult& r, OrderState s) {
    for (const auto& ref : r.order_refs)
        if (rig.order(ref).state != s) return false;
    return true;
}
bool all_working(TradeRig& rig, const swa::orders::BracketSubmitResult& r) { return all_of_state(rig, r, OrderState::Working); }

ui::ChartOrdersEnv env_of(TradeRig& rig) {
    ui::ChartOrdersEnv e;
    auto* svc = rig.svc.get();
    e.held = [svc](const swa::orders::TrackedOrder& o) { return svc->held(o); };
    e.bracket_flag = [svc](const QString& id) { return svc->bracket_flag(id); };
    e.leg = [svc](const QString& id, BracketRole r) { return svc->bracket_leg(id, r); };
    e.leg_modify = rig.broker->capabilities().bracket_leg_modify;  // the demo broker modifies legs (B7: a leg's grip needs it)
    return e;
}

chart::OrderOverlay lines_of(TradeRig& rig, const QString& symbol = "DEMO1", const QString& account = "DEMO001") {
    return ui::chart_orders(rig.svc->orders(), symbol, "demo", account, env_of(rig));
}

const OrderLine* line_of(const chart::OrderOverlay& o, const QString& ref) {
    for (const auto& l : o.lines)
        if (l.order_ref == ref) return &l;
    return nullptr;
}

// An order placed outside the app, on DEMO1, published as the broker would.
void outside_order(TradeRig& rig, const QString& id, double limit) {
    market::OrderUpdate u;
    u.handle = {"demo", {}, id};
    u.perm_ref = id;
    u.state = OrderState::Working;
    u.account = "DEMO001";
    u.source = "open_order";
    u.details = market::OrderDetails{"DEMO1", Side::Sell, 5, OrderType::Limit, limit, market::Tif::Day};
    rig.hub.publish(market::OrdersTopic{"demo"}, u);
    REQUIRE(rig.spin_until([&] { return rig.svc->order("ext:demo:" + id) != nullptr; }));
}

}  // namespace

// ================================================================ the builder
TEST_CASE("a bracket draws three lines: the entry in its side's colour, the target in the win colour, the stop in the loss "
          "colour, with their P&L and R",
          "[chart][orders][bracket]") {
    TradeRig rig;
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    REQUIRE(r.sent);
    REQUIRE(rig.spin_until([&] { return all_working(rig, r); }));
    const auto o = lines_of(rig);
    REQUIRE(o.lines.size() == 3);
    const auto* e = line_of(o, r.order_refs[0]);
    const auto* tp = line_of(o, r.order_refs[1]);
    const auto* sl = line_of(o, r.order_refs[2]);
    REQUIRE((e && tp && sl));
    CHECK(e->role == OrderLineRole::Entry);
    CHECK(e->colour == TradeColourRole::Buy);
    CHECK(e->text == "ENTRY BUY LMT 10 9.90");
    CHECK(e->state == "WORKING");
    CHECK(e->pnl.isEmpty());
    CHECK(tp->colour == TradeColourRole::Win);
    CHECK(tp->text == "TP SELL LMT 10 10.40");
    CHECK(tp->state == "HELD");
    CHECK(tp->pnl == QString::fromUtf8("+$5.00 · 1.7R"));
    CHECK(sl->colour == TradeColourRole::Loss);
    CHECK(sl->price == Catch::Approx(9.60));
    CHECK(sl->text == "SL SELL STP 10 9.60");
    CHECK(sl->pnl == QString::fromUtf8("−$3.00 · −1.0R"));
    for (const auto& l : o.lines) {
        CHECK(l.grip);
        CHECK(l.cancellable);
        CHECK_FALSE(l.outside);
        CHECK_FALSE(l.draft);
    }
    // The entry fills: its line becomes the open-position line at the average fill (B7), the exits work and show no state, and
    // their P&L is from the average fill.
    rig.broker->fill(rig.order(r.order_refs[0]).broker_order_id, 10, 9.80);
    REQUIRE(rig.spin_until([&] { return rig.order(r.order_refs[0]).state == OrderState::Filled; }));
    const auto f = lines_of(rig);
    REQUIRE(f.lines.size() == 3);
    CHECK(line_of(f, r.order_refs[0]) == nullptr);
    REQUIRE(line_of(f, "position:" + rig.order(r.order_refs[0]).request.bracket_id));
    CHECK(line_of(f, r.order_refs[1])->state.isEmpty());
    CHECK(line_of(f, r.order_refs[2])->state.isEmpty());
    CHECK(line_of(f, r.order_refs[1])->pnl.startsWith("+$6.00"));
    // The flag, when there is one, is under the stop loss's tag only.
    CHECK(line_of(f, r.order_refs[1])->flag.isEmpty());
}

TEST_CASE("only the chart's symbol in the chart's account, open orders with a price; an outside order is dimmed with no grip "
          "and no ×, and drawn under the app's",
          "[chart][orders]") {
    TradeRig rig;
    const auto single = rig.send(rig.place(TradeRig::stock(), Side::Buy, 5, 9.80));
    REQUIRE(single.sent);
    REQUIRE(rig.spin_until([&] { return rig.order(single.order_ref).state == OrderState::Working; }));
    outside_order(rig, "p-77", 10.60);
    const auto o = lines_of(rig);
    REQUIRE(o.lines.size() == 2);
    CHECK(o.lines[0].outside);  // first: drawn under
    CHECK_FALSE(o.lines[0].grip);
    CHECK_FALSE(o.lines[0].cancellable);
    CHECK(o.lines[0].colour == TradeColourRole::Sell);
    const auto* s = line_of(o, single.order_ref);
    REQUIRE(s);
    CHECK(s->role == OrderLineRole::Single);
    CHECK(s->grip);  // a single order's line has a grip too (D1)
    CHECK(s->colour == TradeColourRole::Buy);
    CHECK(lines_of(rig, "DEMO2").lines.isEmpty());
    CHECK(lines_of(rig, "DEMO1", "DEMO999").lines.isEmpty());
    // Cancelled: gone.
    REQUIRE(rig.svc->cancel(single.order_ref).sent);
    REQUIRE(rig.spin_until([&] { return rig.order(single.order_ref).state == OrderState::Cancelled; }));
    CHECK(lines_of(rig).lines.size() == 1);
}

// ================================================================ the view
namespace {

struct OrderView {
    chart::ChartView v;
    explicit OrderView(bool dark = true) {
        v.resize(900, 420);
        v.set_theme(dark ? chart::Theme::dark_theme() : chart::Theme::light_theme());
        v.set_render_log(true);
        v.set_header("DEMO1", "", Interval::M5, 2);
        chart::LayerState c;
        c.id = "chart";
        c.kind = chart::LayerKind::Chart;
        v.layers() = {c};
        v.layers_changed();
        auto s = std::make_shared<BarSeries>();
        for (int k = 0; k < 60; ++k) s->bars.push_back(bar(1'800'000'000'000 + k * 300000LL, 10.0, 10.5, 9.5, 10.1, 1000, 300000));
        s->interval = Interval::M5;
        v.set_series(s, false);
    }
    QStringList paint(const QString& prefix) {
        (void)v.grab();
        QStringList out;
        for (const auto& l : v.render_log())
            if (l.startsWith(prefix)) out << l;
        return out;
    }
    void press(QPointF at) {
        QMouseEvent e(QEvent::MouseButtonPress, at, v.mapToGlobal(at), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&v, &e);
    }
    void release(QPointF at) {
        QMouseEvent e(QEvent::MouseButtonRelease, at, v.mapToGlobal(at), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&v, &e);
    }
    void click(QPointF at) {
        press(at);
        release(at);
    }
};

chart::OrderOverlay two_lines() {
    chart::OrderOverlay o;
    OrderLine out;
    out.order_ref = "ext:demo:p-1";
    out.price = 10.30;
    out.buy = false;
    out.colour = TradeColourRole::Sell;
    out.outside = true;
    out.text = "SELL LMT 5 10.30";
    out.state = "WORKING";
    OrderLine sl;
    sl.order_ref = "ref-stop";
    sl.role = OrderLineRole::StopLoss;
    sl.price = 9.70;
    sl.buy = false;
    sl.colour = TradeColourRole::Loss;
    sl.grip = true;
    sl.cancellable = true;
    sl.text = "SL SELL STP 10 9.70";
    sl.pnl = QString::fromUtf8("−$3.00 · −1.0R");
    sl.state = "HELD";
    sl.flag = "Position 5, exits for 10";
    o.lines = {out, sl};
    return o;
}

}  // namespace

TEST_CASE("order lines are drawn with their tags and axis tags, never change the price scale, and their parts are hit by the "
          "pointer",
          "[chart][orders]") {
    OrderView ov;
    (void)ov.v.grab();
    const QJsonValue before = ov.v.view_state()["panes"];
    auto o = two_lines();
    o.lines.push_back(o.lines[1]);
    o.lines[2].order_ref = "far-away";
    o.lines[2].price = 50.0;  // off the visible range: not drawn, and the scale doesn't stretch for it
    ov.v.set_order_overlay(o);
    const auto lines = ov.paint("order line");
    REQUIRE(lines.size() == 3);
    CHECK(lines[0] == "order line ext:demo role 0 10.30 outside");
    CHECK(lines[1] == "order line ref-stop role 3 9.70 app grip close");
    CHECK(lines[2] == "order line far-away off");
    CHECK(ov.paint("order axis tag") == QStringList{"order axis tag 10.30", "order axis tag 9.70"});
    CHECK(ov.v.view_state()["panes"] == before);
    // Hit geometry.
    CHECK(ov.v.order_grip_rect(0).isEmpty());
    CHECK(ov.v.order_close_rect(0).isEmpty());
    const QRectF tag = ov.v.order_tag_rect(1), grip = ov.v.order_grip_rect(1), close = ov.v.order_close_rect(1);
    REQUIRE_FALSE(tag.isEmpty());
    CHECK(tag.right() < ov.v.width() - ov.v.price_axis_width());
    CHECK(ov.v.order_at(close.center().toPoint()).part == chart::ChartView::OrderPart::Close);
    CHECK(ov.v.order_at(grip.center().toPoint()).part == chart::ChartView::OrderPart::Grip);
    CHECK(ov.v.order_at(tag.center().toPoint()).part == chart::ChartView::OrderPart::Tag);
    const auto on_line = ov.v.order_at(QPoint(100, int(tag.center().y()) + 3));
    CHECK(on_line.part == chart::ChartView::OrderPart::Line);
    CHECK(on_line.line == 1);
    CHECK(ov.v.order_at(QPoint(100, int(tag.center().y()) + 20)).part == chart::ChartView::OrderPart::None);
}

TEST_CASE("× on an order's tag asks the window to cancel it; an outside order's tag has none", "[chart][orders]") {
    OrderView ov;
    ov.v.set_order_overlay(two_lines());
    (void)ov.v.grab();
    QStringList asked;
    QObject::connect(&ov.v, &chart::ChartView::order_cancel_requested, &ov.v, [&](const QString& ref) { asked << ref; });
    ov.click(ov.v.order_tag_rect(0).center());  // the outside order's tag: nothing
    CHECK(asked.isEmpty());
    ov.click(ov.v.order_close_rect(1).center());
    CHECK(asked == QStringList{"ref-stop"});
}

TEST_CASE("× acts on release over the same ×, never on a stale tag or a click just after a cancel", "[chart][orders]") {
    OrderView ov;
    auto o = two_lines();
    o.lines.push_back(o.lines[1]);
    o.lines[2].order_ref = "ref-target";
    o.lines[2].role = OrderLineRole::TakeProfit;
    o.lines[2].price = 10.20;
    ov.v.set_order_overlay(o);
    (void)ov.v.grab();
    QStringList asked;
    QObject::connect(&ov.v, &chart::ChartView::order_cancel_requested, &ov.v, [&](const QString& ref) { asked << ref; });
    const QPointF stop_x = ov.v.order_close_rect(1).center(), target_x = ov.v.order_close_rect(2).center();
    SECTION("a press alone, or a release somewhere else: nothing") {
        ov.press(stop_x);
        CHECK(asked.isEmpty());
        ov.release(stop_x + QPointF(-200, 0));
        CHECK(asked.isEmpty());
    }
    SECTION("the overlay changed and isn't painted yet: the old × hits nothing") {
        // The target's line ends (index 2 goes); the stop's moves to index 0. A click on where the target's × was, or the
        // stop's, before a paint: nothing, never the order now at that index.
        auto next = o;
        next.lines = {o.lines[1]};
        ov.v.set_order_overlay(next);
        ov.click(target_x);
        ov.click(stop_x);
        CHECK(asked.isEmpty());
        (void)ov.v.grab();
        ov.click(ov.v.order_close_rect(0).center());
        CHECK(asked == QStringList{"ref-stop"});
    }
    SECTION("a second click just after a cancel (a triple click) is ignored") {
        ov.click(stop_x);
        ov.click(target_x);
        CHECK(asked == QStringList{"ref-stop"});
    }
}

TEST_CASE("an order line's tag is in its role's colour in both themes", "[chart][orders]") {
    for (const bool dark : {true, false}) {
        OrderView ov(dark);
        ov.v.set_order_overlay(two_lines());
        const QImage img = ov.v.grab().toImage();
        const QRectF tag = ov.v.order_tag_rect(1);
        // A pixel of the tag between its grip and its text: the loss colour of this theme.
        const QColor got = img.pixelColor(QPoint(int(ov.v.order_grip_rect(1).right()) + 2, int(tag.top()) + 2));
        const QColor want = ov.v.trade_colour(TradeColourRole::Loss);
        CHECK(std::abs(got.red() - want.red()) < 12);
        CHECK(std::abs(got.green() - want.green()) < 12);
        CHECK(std::abs(got.blue() - want.blue()) < 12);
        // The outside order's tag is outlined, filled with the background.
        // Inside its outline, before its text (no grip: the text starts 6 px in).
        const QColor bg = img.pixelColor(QPoint(int(ov.v.order_tag_rect(0).left()) + 3, int(ov.v.order_tag_rect(0).center().y())));
        const QColor theme_bg = (dark ? chart::Theme::dark_theme() : chart::Theme::light_theme()).bg;
        INFO("dark " << dark << " got " << bg.name().toStdString() << " bg " << theme_bg.name().toStdString());
        CHECK(std::abs(bg.red() - theme_bg.red()) < 24);
        CHECK(std::abs(bg.green() - theme_bg.green()) < 24);
        CHECK(std::abs(bg.blue() - theme_bg.blue()) < 24);
    }
}

// ================================================================ the window
namespace {

struct ChartOrdersRig {
    TradeRig rig;
    TempStores s;
    market::MarketCalendar cal{*s.market, SWA_TEST_TZDATA};
    market::InstrumentMaster master{*s.market};
    history::HistoryService hist{*s.market, cal, master, rig.hub};
    indicators::IndicatorHost host{hist, master, cal, SWA_TEST_TZDATA};
    ui::AppContext ctx;
    std::unique_ptr<ui::ChartWindow> w;
    Instrument demo1;

    explicit ChartOrdersRig(demo::DemoBroker::Options o = {}) : rig(o) {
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
        w = std::make_unique<ui::ChartWindow>(ctx, "chart-orders");
        w->resize(1000, 500);
        w->set_instrument(demo1);
        auto series = std::make_shared<BarSeries>();
        for (int k = 0; k < 60; ++k) series->bars.push_back(bar(1'800'000'000'000 + k * 300000LL, 10.0, 10.5, 9.5, 10.1, 1000, 300000));
        series->interval = Interval::M5;
        w->view()->set_series(series, false);
        w->view()->set_render_log(true);
    }
    QToolButton* chip() const { return w->findChild<QToolButton*>("orders_account_chip"); }
    // Bars in the view (the window has no provider: its own series is empty, and it may arrive after these).
    void bars() {
        auto series = std::make_shared<BarSeries>();
        for (int k = 0; k < 60; ++k) series->bars.push_back(bar(1'800'000'000'000 + k * 300000LL, 10.0, 10.5, 9.5, 10.1, 1000, 300000));
        series->interval = Interval::M5;
        w->view()->set_series(series, false);
    }
};

}  // namespace

TEST_CASE("the chart's account chip starts on an account trading is on for, and the lines follow the orders", "[chart][orders]") {
    ChartOrdersRig c;
    REQUIRE(c.chip());
    CHECK(c.w->orders_account() == "demo/DEMO001");
    REQUIRE(wait_until([&] { return c.chip()->text().startsWith("PAPER"); }, 2000));
    CHECK(c.chip()->text().contains(base::mask_account("DEMO001")));
    CHECK(c.w->view()->order_overlay().lines.isEmpty());
    const auto r = send_bracket(c.rig, bracket(c.rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    REQUIRE(r.sent);
    REQUIRE(wait_until([&] { return c.w->view()->order_overlay().lines.size() == 3; }, 3000));
    // An account that isn't listed falls back to the default; the menu lists the accounts with the shown one ticked.
    c.w->set_orders_account("demo/NOPE");
    CHECK(c.w->orders_account() == "demo/DEMO001");
    QMenu m;
    c.w->fill_orders_menu(&m);
    REQUIRE_FALSE(m.actions().isEmpty());
    CHECK(m.actions().front()->isChecked());
}

TEST_CASE("the chart's × reaches the window's cancel, which takes only an order the chart shows as cancellable",
          "[chart][orders]") {
    ChartOrdersRig c;
    const auto single = c.rig.send(c.rig.place(TradeRig::stock(), Side::Buy, 5, 9.80));
    REQUIRE(single.sent);
    REQUIRE(c.rig.spin_until([&] { return c.rig.order(single.order_ref).state == OrderState::Working; }));
    REQUIRE(wait_until([&] { return c.w->view()->order_overlay().lines.size() == 1 && c.w->view()->order_overlay().lines[0].cancellable; }, 3000));
    // A cancellable order this chart doesn't show (another symbol): never cancelled from here.
    const auto other = c.rig.send(c.rig.place(TradeRig::stock("DEMO2"), Side::Buy, 5, 9.80));
    REQUIRE(other.sent);
    REQUIRE(c.rig.spin_until([&] { return c.rig.order(other.order_ref).cancellable(); }));
    c.w->cancel_from_chart(other.order_ref);
    spin(50);
    CHECK(c.rig.order(other.order_ref).state == OrderState::Working);
    // A click on the drawn ×.
    c.w->view()->resize(1000, 460);
    spin(100);
    c.bars();
    (void)c.w->view()->grab();
    const QPointF x = c.w->view()->order_close_rect(0).center();
    REQUIRE_FALSE(x.isNull());
    QMouseEvent p(QEvent::MouseButtonPress, x, c.w->view()->mapToGlobal(x), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(c.w->view(), &p);
    QMouseEvent r(QEvent::MouseButtonRelease, x, c.w->view()->mapToGlobal(x), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(c.w->view(), &r);
    REQUIRE(c.rig.spin_until([&] { return c.rig.order(single.order_ref).state == OrderState::Cancelled; }));
}

TEST_CASE("× on a line cancels through the normal cancel; where the broker cancels the whole bracket, the owner is asked first",
          "[chart][orders][bracket]") {
    SECTION("a broker that cancels only the one order: the entry's × cancels it, no question; an exit's is refused meanwhile") {
        ChartOrdersRig c;
        const auto r = send_bracket(c.rig, bracket(c.rig, Side::Buy, 10, 9.90, 10.40, 9.60));
        REQUIRE(c.rig.spin_until([&] { return all_working(c.rig, r); }));
        int asked = 0;
        c.w->ask = [&](const QString&, const QString&) { return ++asked, true; };
        // An exit alone while the entry works would leave what it buys without a stop or target (B8).
        const int before = c.rig.broker->dispatched();
        c.w->cancel_from_chart(r.order_refs[1]);
        CHECK(asked == 0);
        spin(50);
        CHECK(c.rig.broker->dispatched() == before);
        CHECK(c.rig.order(r.order_refs[1]).state == OrderState::Working);
        c.w->cancel_from_chart(r.order_refs[0]);
        CHECK(asked == 0);
        // The entry ends with nothing filled: the app cancels its exits (B2's orphan rule).
        REQUIRE(c.rig.spin_until([&] { return all_of_state(c.rig, r, OrderState::Cancelled); }));
    }
    SECTION("an Alpaca-like broker: asked, and a No sends nothing") {
        demo::DemoBroker::Options o;
        o.replace_mode = true;
        ChartOrdersRig c(o);
        const auto r = send_bracket(c.rig, bracket(c.rig, Side::Buy, 10, 9.90, 10.40, 9.60));
        REQUIRE(c.rig.spin_until([&] { return all_working(c.rig, r); }));
        QString text;
        c.w->ask = [&](const QString&, const QString& t) { return text = t, false; };
        const int before = c.rig.broker->dispatched();
        c.w->cancel_from_chart(r.order_refs[1]);
        CHECK(text.contains("the entry and the other exit"));
        spin(50);
        CHECK(c.rig.broker->dispatched() == before);
        CHECK(c.rig.order(r.order_refs[1]).state == OrderState::Working);
    }
}

TEST_CASE("screenshot of a bracket's order lines (owner's smoke test)", "[chart][orders][.screenshot]") {
    // Run by hand: SWA_ORDERS_SHOT=<path.png> swa_tests "[.screenshot]" writes the chart with a held bracket and an outside order.
    const QByteArray path = qgetenv("SWA_ORDERS_SHOT");
    if (path.isEmpty()) return;
    for (const bool dark : {true, false}) {
        ChartOrdersRig c;
        c.w->view()->set_theme(dark ? chart::Theme::dark_theme() : chart::Theme::light_theme());
        const auto r = send_bracket(c.rig, bracket(c.rig, Side::Buy, 10, 9.90, 10.40, 9.60));
        REQUIRE(c.rig.spin_until([&] { return all_working(c.rig, r); }));
        outside_order(c.rig, "p-9", 10.25);
        REQUIRE(wait_until([&] { return c.w->view()->order_overlay().lines.size() == 4; }, 3000));
        c.w->show();
        spin(200);
        auto series = std::make_shared<BarSeries>();  // again: showing the window reopened its (empty) series
        for (int k = 0; k < 60; ++k) series->bars.push_back(bar(1'800'000'000'000 + k * 300000LL, 10.0, 10.5, 9.5, 10.1, 1000, 300000));
        series->interval = Interval::M5;
        c.w->view()->set_series(series, false);
        spin(50);
        QString p = QString::fromLocal8Bit(path);
        if (!dark) p.replace(".png", "-light.png");
        CHECK(c.w->grab().save(p));
    }
}
