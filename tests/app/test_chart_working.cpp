// SPDX-License-Identifier: Apache-2.0
// Working brackets on the chart, B7 (docs/bracket-orders-plan.md, decision 0018): dragging a working line to modify its
// order with the Settings switch on and off (the prompt, Undo), a modify refused by the broker putting the line back, no
// grip where the broker can't modify a leg, the open-position line, the bracket's card with Cancel exits and Flatten (D5,
// never sending the close while an exit may still fill) and the warning before the close (D6, early closes too).
// Offscreen; synthetic bars and the demo broker only.
#include <catch_amalgamated.hpp>

#include <QApplication>
#include <QCheckBox>
#include <QContextMenuEvent>
#include <QLabel>
#include <QMenu>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPushButton>
#include <QTimeZone>

#include "test_support.hpp"
#include "trading_rig.hpp"

#include "chart/chart_view.hpp"
#include "ui/app_context.hpp"
#include "ui/chart_orders.hpp"
#include "ui/chart_window.hpp"
#include "ui/chart_working.hpp"
#include "ui/dialogs.hpp"
#include "ui/orders_panel.hpp"

using namespace swa_test;
using swa::chart::OrderLine;
using swa::chart::OrderLineRole;
using swa::market::BracketRole;
using swa::market::OrderType;
using swa::orders::BracketDraft;
using Catch::Approx;

namespace {

BracketDraft bracket_of(TradeRig& rig, double qty, double entry, double target, double stop, OrderType stop_type = OrderType::Stop,
                        double stop_limit = kNaN) {
    BracketDraft d;
    d.entry = rig.request(TradeRig::stock(), Side::Buy, qty, entry);
    d.target_price = target;
    d.stop_type = stop_type;
    d.stop_price = stop;
    d.stop_limit_price = stop_limit;
    return d;
}

swa::orders::BracketSubmitResult send_bracket(TradeRig& rig, const BracketDraft& d, const QSet<QString>& acks = {}) {
    QVector<Issue> list;
    auto c = rig.svc->confirm_bracket(d, acks, &list);
    REQUIRE(c);
    return rig.svc->submit_bracket(*c);
}

// ET wall time on a date, as UTC ms (December: EST, UTC-5).
Millis et(int y, int mo, int d, int h, int mi) { return QDateTime(QDate(y, mo, d), QTime(h, mi), QTimeZone::UTC).toMSecsSinceEpoch() + 5 * 3600000LL; }

struct WorkRig {
    TradeRig rig;
    TempStores s;
    market::MarketCalendar cal{*s.market, SWA_TEST_TZDATA};
    market::InstrumentMaster master{*s.market};
    history::HistoryService hist{*s.market, cal, master, rig.hub};
    indicators::IndicatorHost host{hist, master, cal, SWA_TEST_TZDATA};
    ui::AppContext ctx;
    std::unique_ptr<ui::ChartWindow> w;
    Instrument demo1;
    QVector<ui::TicketRequest> tickets;  // what Flatten opened
    int asked{0};
    QString asked_text;
    bool answer{true};

    explicit WorkRig(demo::DemoBroker::Options o = {}) : rig(o) {
        ctx.hub = &rig.hub;
        ctx.market = s.market.get();
        ctx.user = s.user.get();
        ctx.calendar = &cal;
        ctx.master = &master;
        ctx.history = &hist;
        ctx.indicators = &host;
        ctx.orders = rig.svc.get();
        ctx.open_ticket = [this](const ui::TicketRequest& t) { tickets.push_back(t); };
        rig.svc->set_ack_timeout_ms(3000);
        demo1 = TradeRig::stock();
        demo1.id = master.ensure(demo1);
        w = std::make_unique<ui::ChartWindow>(ctx, "chart-working");
        w->resize(1000, 520);
        w->set_instrument(demo1);
        w->ask = [this](const QString&, const QString& t) {
            ++asked;
            asked_text = t;
            return answer;
        };
        // A fixed clock outside any session: no close warning unless a test asks for one.
        w->clock = [] { return et(2026, 12, 19, 12, 0); };  // a Saturday
        bars();
        w->view()->set_render_log(true);
    }
    // 60 bars of 9.5 to 10.5: order lines inside that range are drawn (they never change the scale).
    void bars() {
        auto series = std::make_shared<BarSeries>();
        for (int k = 0; k < 60; ++k) series->bars.push_back(bar(1'800'000'000'000 + k * 300000LL, 10.0, 10.5, 9.5, 10.1, 1000, 300000));
        series->interval = Interval::M5;
        w->view()->set_series(series, false);
    }
    void paint() {
        if (!w->isVisible()) {
            w->show();
            spin(50);
        }
        bars();
        (void)w->view()->grab();
    }
    const OrderLine* line(const QString& ref) const {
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
    void mouse(QEvent::Type type, QPointF at) {
        const Qt::MouseButtons held = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::MouseButtons(Qt::LeftButton);
        QMouseEvent e(type, at, w->view()->mapToGlobal(at), type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, held, Qt::NoModifier);
        QApplication::sendEvent(w->view(), &e);
    }
    // The tag of an order's line, as last painted.
    QRectF tag(const QString& ref) {
        paint();
        const int i = line_index(ref);
        return i >= 0 ? w->view()->order_tag_rect(i) : QRectF();
    }
    // Drags an order's line by its tag `dy` px; returns the price the pointer ended on, on the order's ladder.
    double drag(const QString& ref, double dy) {
        const QRectF t = tag(ref);
        REQUIRE_FALSE(t.isEmpty());
        const QPointF from = t.center(), to = from + QPointF(0, dy);
        const auto at = w->view()->price_at(to.toPoint());
        REQUIRE(at);
        mouse(QEvent::MouseButtonPress, from);
        mouse(QEvent::MouseMove, from + QPointF(0, dy / 2));
        mouse(QEvent::MouseMove, to);
        mouse(QEvent::MouseButtonRelease, to);
        return ui::line_move(rig.order(ref).request, *at).line;
    }
    // The y of a price on the main pane (linear between two probes).
    double y_of(double price) {
        paint();
        const auto p0 = w->view()->price_at(QPoint(400, 100)), p1 = w->view()->price_at(QPoint(400, 300));
        REQUIRE((p0 && p1));
        return 100 + (price - *p0) * 200 / (*p1 - *p0);
    }
    // Drags an order's line by its tag to a price.
    double drag_to(const QString& ref, double price) {
        const QRectF t = tag(ref);
        REQUIRE_FALSE(t.isEmpty());
        return drag(ref, y_of(price) - t.center().y());
    }
    void key(Qt::Key k) {
        QKeyEvent e(QEvent::KeyPress, k, Qt::NoModifier);
        QApplication::sendEvent(w->view(), &e);
    }
    void button(QEvent::Type type, QPointF at, Qt::MouseButton b, Qt::MouseButtons held) {
        QMouseEvent e(type, at, w->view()->mapToGlobal(at), b, held, Qt::NoModifier);
        QApplication::sendEvent(w->view(), &e);
    }
    void click(const QString& ref) {
        const QRectF t = tag(ref);
        REQUIRE_FALSE(t.isEmpty());
        mouse(QEvent::MouseButtonPress, t.center());
        mouse(QEvent::MouseButtonRelease, t.center());
    }
    // A bracket working at the broker, its lines drawn: buy 10 at 9.90, target 10.40, stop 9.60.
    swa::orders::BracketSubmitResult working_bracket() {
        const auto r = send_bracket(rig, bracket_of(rig, 10, 9.90, 10.40, 9.60));
        REQUIRE(r.sent);
        REQUIRE(rig.spin_until([&] {
            for (const auto& ref : r.order_refs)
                if (rig.order(ref).state != OrderState::Working) return false;
            return true;
        }));
        REQUIRE(wait_until([&] { return w->view()->order_overlay().lines.size() == 3; }, 3000));
        return r;
    }
    void fill_entry(const swa::orders::BracketSubmitResult& r, double qty = 10, double price = 9.90) {
        rig.broker->fill(rig.order(r.order_refs[0]).broker_order_id, qty, price);
        REQUIRE(rig.spin_until([&] { return rig.order(r.order_refs[0]).filled() == Approx(qty); }));
        spin(30);
    }
    QString bracket_id(const swa::orders::BracketSubmitResult& r) { return rig.order(r.order_refs[0]).request.bracket_id; }
    double limit(const QString& ref) { return rig.order(ref).request.limit_price; }
    double stop(const QString& ref) { return rig.order(ref).request.stop_price; }
};

}  // namespace

// ================================================================ the pure parts
TEST_CASE("a dragged line's new prices: a limit's limit, a stop's stop, a stop-limit keeps its gap", "[chart][working]") {
    market::OrderRequest r;
    r.side = Side::Sell;
    r.type = OrderType::Limit;
    r.limit_price = 10.40;
    auto m = ui::line_move(r, 10.3349);
    CHECK(m.line == Approx(10.33));
    CHECK(m.limit == Approx(10.33));
    CHECK(std::isnan(m.stop));
    r.type = OrderType::Stop;
    r.stop_price = 9.60;
    m = ui::line_move(r, 9.651);
    CHECK(m.stop == Approx(9.65));
    CHECK(std::isnan(m.limit));
    r.type = OrderType::StopLimit;
    r.stop_price = 9.60;
    r.limit_price = 9.50;
    m = ui::line_move(r, 9.70);
    CHECK(m.stop == Approx(9.70));
    CHECK(m.limit == Approx(9.60));  // still 0.10 under its stop
    // Never at or below zero.
    CHECK(std::isnan(ui::line_move(r, -1).line));
    r.bracket_role = BracketRole::StopLoss;
    CHECK(ui::move_question(r, m, 2) == "Move the stop to <b>9.70</b> (limit 9.60)?");
    r.bracket_role = BracketRole::None;
    r.type = OrderType::Limit;
    r.side = Side::Buy;
    CHECK(ui::move_question(r, ui::line_move(r, 9.85), 2) == "Move the buy limit to <b>9.85</b>?");
}

TEST_CASE("the prompt's warnings each need their box ticked before Send modify, and Enter never sends", "[chart][working]") {
    ui::OrderMovePrompt p;
    int sends = 0, undos = 0;
    QObject::connect(&p, &ui::OrderMovePrompt::send, [&] { ++sends; });
    QObject::connect(&p, &ui::OrderMovePrompt::undo, [&] { ++undos; });
    p.set_question("Move the stop to <b>9.70</b>?");
    QVector<Issue> issues{Issue{Issue::Warning, "w.one", "First warning."}, Issue{Issue::Notice, "n.one", "A notice."}};
    p.set_issues(issues);
    auto* box = p.findChild<QCheckBox*>("order_move_ack_w.one");
    REQUIRE(box);
    CHECK_FALSE(p.ready());
    CHECK_FALSE(p.send_button()->isEnabled());
    p.send_button()->click();
    CHECK(sends == 0);
    box->setChecked(true);
    CHECK(p.ready());
    CHECK(p.acks() == QSet<QString>{"w.one"});
    // A recheck with the same warning keeps the tick; a new warning needs its own.
    issues.push_back(Issue{Issue::Warning, "w.two", "Second warning."});
    p.set_issues(issues);
    CHECK(p.findChild<QCheckBox*>("order_move_ack_w.one") == box);
    CHECK(box->isChecked());
    CHECK_FALSE(p.ready());
    p.findChild<QCheckBox*>("order_move_ack_w.two")->setChecked(true);
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(&p, &enter);
    CHECK(sends == 0);
    p.send_button()->click();
    CHECK(sends == 1);
    QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(&p, &esc);
    CHECK(undos == 1);
}

TEST_CASE("the drag switch asks by default, and only a clear off sends on release", "[chart][working][settings]") {
    TempStores s;
    CHECK(ui::drag_confirm(nullptr));
    CHECK(ui::drag_confirm(s.user.get()));
    s.user->set_setting(ui::kChartOrderDragConfirmKey, false);
    CHECK_FALSE(ui::drag_confirm(s.user.get()));
    s.user->set_setting(ui::kChartOrderDragConfirmKey, "garbage");
    CHECK(ui::drag_confirm(s.user.get()));
    s.user->set_setting(ui::kChartOrderDragConfirmKey, true);
    CHECK(ui::drag_confirm(s.user.get()));
}

TEST_CASE("Settings → Trading keeps the drag switch", "[chart][working][settings]") {
    WorkRig c;
    ui::TradingPage page(c.ctx);
    REQUIRE(page.order_drag_confirm());
    CHECK(page.order_drag_confirm()->isChecked());
    page.order_drag_confirm()->setChecked(false);
    page.save();
    CHECK_FALSE(ui::drag_confirm(c.s.user.get()));
    ui::TradingPage again(c.ctx);
    CHECK_FALSE(again.order_drag_confirm()->isChecked());
}

// ================================================================ the builder
TEST_CASE("an amend sent is drawn at its new price with the old one as a ghost; the filled entry is the open-position line",
          "[chart][working][orders]") {
    WorkRig c;
    const auto r = c.working_bracket();
    // Every leg has a grip on a broker that modifies legs; a held exit is HELD.
    for (const auto& ref : r.order_refs) CHECK(c.line(ref)->grip);
    CHECK(c.line(r.order_refs[1])->state == "HELD");
    // An amend the broker hasn't answered: drawn at its new price, the old as a ghost, no grip until it is answered.
    demo::DemoBroker::Faults hold;
    hold.hold_dispatch = true;
    c.rig.broker->set_faults(hold);
    REQUIRE(c.rig.send(*c.rig.svc->amend_draft(r.order_refs[1], 10, 10.30)).sent);
    REQUIRE(wait_until([&] { return c.line(r.order_refs[1]) && c.line(r.order_refs[1])->price == Approx(10.30); }, 2000));
    CHECK(c.line(r.order_refs[1])->was == Approx(10.40));
    CHECK(c.line(r.order_refs[1])->was_text == "old target 10.40");
    CHECK_FALSE(c.line(r.order_refs[1])->grip);
    CHECK(c.line(r.order_refs[1])->pnl.startsWith("+$4.00"));  // from the entry 9.90 at the new 10.30
    c.rig.broker->set_faults({});
    // The entry fills: its line goes, the open-position line takes its place at the average fill, and the exits work as OCO.
    c.fill_entry(r, 10, 9.88);
    const QString pos = "position:" + c.bracket_id(r);
    REQUIRE(wait_until([&] { return c.line(pos) != nullptr; }, 2000));
    CHECK(c.line(r.order_refs[0]) == nullptr);
    CHECK(c.line(pos)->role == OrderLineRole::Position);
    CHECK(c.line(pos)->price == Approx(9.88));
    CHECK(c.line(pos)->text == "BOUGHT 10 @ 9.88");
    CHECK_FALSE(c.line(pos)->grip);
    CHECK_FALSE(c.line(pos)->cancellable);
    CHECK(c.line(r.order_refs[2])->state == QString::fromUtf8("WORKING · OCO"));
    c.paint();
    const auto log = c.w->view()->render_log();  // the cached pass draws the order lines
    CHECK(std::any_of(log.cbegin(), log.cend(), [](const QString& s) { return s.startsWith("order line position role 4 9.88 app"); }));
}

TEST_CASE("a leg on a broker that can't modify bracket legs has no grip, and pressing it moves nothing", "[chart][working]") {
    demo::DemoBroker::Options o;
    o.replace_mode = true;  // Alpaca-like: bracket_leg_modify false
    WorkRig c(o);
    const auto r = c.working_bracket();
    for (const auto& ref : r.order_refs) CHECK_FALSE(c.line(ref)->grip);
    // A single order on the same broker can be dragged.
    const auto single = c.rig.send(c.rig.place(TradeRig::stock(), Side::Buy, 5, 9.80));
    REQUIRE(single.sent);
    REQUIRE(wait_until([&] { return c.line(single.order_ref) && c.line(single.order_ref)->grip; }, 3000));
    // A press on a leg's tag and a move: no drag, nothing sent; the release is a click (the bracket's card).
    const int before = c.rig.broker->dispatched();
    const QRectF t = c.tag(r.order_refs[1]);
    REQUIRE_FALSE(t.isEmpty());
    c.mouse(QEvent::MouseButtonPress, t.center());
    CHECK_FALSE(c.w->view()->dragging_order());
    c.mouse(QEvent::MouseMove, t.center() + QPointF(0, 30));
    c.mouse(QEvent::MouseButtonRelease, t.center() + QPointF(0, 30));
    spin(50);
    CHECK(c.w->moving_ref().isEmpty());
    CHECK(c.rig.broker->dispatched() == before);
    CHECK(c.limit(r.order_refs[1]) == Approx(10.40));
}

// ================================================================ dragging
TEST_CASE("dragging a working line with ask on: the prompt, then Send modify sends exactly that price", "[chart][working]") {
    WorkRig c;
    SECTION("a bracket's take profit") {
        const auto r = c.working_bracket();
        const QString tp = r.order_refs[1];
        const int before = c.rig.broker->dispatched();
        const double to = c.drag(tp, 30);
        REQUIRE(to < 10.40);
        REQUIRE(to > 9.90);
        // Not sent: the prompt asks; the line is at the new price, NOT SENT, with the old as a ghost.
        REQUIRE(c.w->move_prompt());
        CHECK(c.w->move_prompt()->isVisible());
        CHECK(c.w->move_prompt()->question()->text().startsWith("Move the target to"));
        CHECK(c.w->moving_ref() == tp);
        CHECK(c.line(tp)->price == Approx(to));
        CHECK(c.line(tp)->state == "NOT SENT");
        CHECK(c.line(tp)->was == Approx(10.40));
        CHECK(c.rig.broker->dispatched() == before);
        CHECK(c.limit(tp) == Approx(10.40));
        // Enter never sends.
        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(c.w->move_prompt(), &enter);
        CHECK(c.rig.broker->dispatched() == before);
        c.w->move_prompt()->send_button()->click();
        REQUIRE(wait_until([&] { return c.limit(tp) == Approx(to); }, 3000));
        CHECK(c.w->move_prompt() == nullptr);
        CHECK(c.w->moving_ref().isEmpty());
        REQUIRE(wait_until([&] { return c.w->chart_status() == "Modified."; }, 2000));
        // The other legs are unchanged, the bracket's quantity too.
        CHECK(c.limit(r.order_refs[0]) == Approx(9.90));
        CHECK(c.stop(r.order_refs[2]) == Approx(9.60));
        CHECK(c.rig.order(tp).request.quantity == 10);
        REQUIRE(wait_until([&] { return c.line(tp) && std::isnan(c.line(tp)->was) && c.line(tp)->grip; }, 2000));
    }
    SECTION("a single limit order") {
        const auto single = c.rig.send(c.rig.place(TradeRig::stock(), Side::Buy, 5, 9.80));
        REQUIRE(single.sent);
        REQUIRE(wait_until([&] { return c.line(single.order_ref) && c.line(single.order_ref)->grip; }, 3000));
        const double to = c.drag(single.order_ref, -20);
        REQUIRE(to > 9.80);
        REQUIRE(c.w->move_prompt());
        CHECK(c.w->move_prompt()->question()->text() == QString("Move the buy limit to <b>%1</b>?").arg(to, 0, 'f', 2));
        c.w->move_prompt()->send_button()->click();
        REQUIRE(wait_until([&] { return c.limit(single.order_ref) == Approx(to); }, 3000));
        CHECK(c.rig.order(single.order_ref).request.quantity == 5);
    }
}

TEST_CASE("Undo and Esc put a dragged line back and send nothing", "[chart][working]") {
    WorkRig c;
    const auto r = c.working_bracket();
    const QString sl = r.order_refs[2];
    const int before = c.rig.broker->dispatched();
    c.drag(sl, -20);
    REQUIRE(c.w->move_prompt());
    c.w->move_prompt()->undo_button()->click();
    CHECK(c.w->moving_ref().isEmpty());
    CHECK(c.w->move_prompt() == nullptr);
    CHECK(c.line(sl)->price == Approx(9.60));
    CHECK(std::isnan(c.line(sl)->was));
    CHECK(c.w->chart_status() == "Move undone. Nothing was sent.");
    // Esc does the same.
    c.drag(sl, -20);
    REQUIRE_FALSE(c.w->moving_ref().isEmpty());
    QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(c.w->view(), &esc);
    CHECK(c.w->moving_ref().isEmpty());
    CHECK(c.line(sl)->price == Approx(9.60));
    spin(50);
    CHECK(c.rig.broker->dispatched() == before);
    CHECK(c.stop(sl) == Approx(9.60));
    // A press and release in place is a click, not a move.
    c.click(sl);
    CHECK(c.w->moving_ref().isEmpty());
}

TEST_CASE("dragging a working line with ask off sends the modify on release", "[chart][working]") {
    WorkRig c;
    c.s.user->set_setting(ui::kChartOrderDragConfirmKey, false);
    SECTION("a bracket's stop loss") {
        const auto r = c.working_bracket();
        const QString sl = r.order_refs[2];
        const double to = c.drag(sl, -20);
        REQUIRE(to > 9.60);
        REQUIRE(to < 9.90);
        CHECK(c.w->move_prompt() == nullptr);
        REQUIRE(wait_until([&] { return c.stop(sl) == Approx(to); }, 3000));
        CHECK(c.rig.order(sl).request.type == OrderType::Stop);
    }
    SECTION("a single limit order") {
        const auto single = c.rig.send(c.rig.place(TradeRig::stock(), Side::Buy, 5, 9.80));
        REQUIRE(single.sent);
        REQUIRE(wait_until([&] { return c.line(single.order_ref) && c.line(single.order_ref)->grip; }, 3000));
        const double to = c.drag(single.order_ref, 20);
        CHECK(c.w->move_prompt() == nullptr);
        REQUIRE(wait_until([&] { return c.limit(single.order_ref) == Approx(to); }, 3000));
    }
    SECTION("a stop-limit stop loss: its limit moves with its stop") {
        const auto r = send_bracket(c.rig, bracket_of(c.rig, 10, 9.90, 10.40, 9.60, OrderType::StopLimit, 9.50), {"bracket.stoplimit"});
        REQUIRE(r.sent);
        REQUIRE(wait_until([&] { return c.line(r.order_refs[2]) && c.line(r.order_refs[2])->grip; }, 3000));
        const double to = c.drag(r.order_refs[2], -20);
        REQUIRE(wait_until([&] { return c.stop(r.order_refs[2]) == Approx(to); }, 3000));
        CHECK(c.limit(r.order_refs[2]) == Approx(to - 0.10));
    }
    SECTION("a move the service refuses: the line goes back at once, nothing sent") {
        const auto r = c.working_bracket();
        const int before = c.rig.broker->dispatched();
        // The target dragged below the entry breaks the bracket's order (stop < entry < target).
        const QRectF t = c.tag(r.order_refs[1]);
        const QRectF e = c.tag(r.order_refs[0]);
        REQUIRE_FALSE(t.isEmpty());
        REQUIRE_FALSE(e.isEmpty());
        c.drag(r.order_refs[1], e.center().y() - t.center().y() + 25);
        CHECK(c.w->moving_ref().isEmpty());
        CHECK(c.w->move_prompt() == nullptr);
        CHECK(c.w->chart_status().startsWith("Not modified: "));
        CHECK(c.line(r.order_refs[1])->price == Approx(10.40));
        spin(50);
        CHECK(c.rig.broker->dispatched() == before);
    }
}

TEST_CASE("a modify refused by the broker puts the line back, for a leg and for a single order", "[chart][working][errors]") {
    WorkRig c;
    c.s.user->set_setting(ui::kChartOrderDragConfirmKey, false);
    auto refused_later = [&](const QString& ref, double dy, double old_price) {
        demo::DemoBroker::Faults hold;
        hold.hold_dispatch = true;
        c.rig.broker->set_faults(hold);
        const double to = c.drag(ref, dy);
        // Sent and not answered: drawn at the new price, the old as a ghost.
        REQUIRE(wait_until([&] { return c.rig.order(ref).state == OrderState::PendingReplace; }, 2000));
        REQUIRE(wait_until([&] { return c.line(ref) && c.line(ref)->price == Approx(to); }, 2000));
        CHECK(c.line(ref)->was == Approx(old_price));
        // The broker's refusal.
        auto err = update_for(c.rig, ref, OrderState::Rejected, "error");
        err.message = "Order rejected (201)";
        publish(c.rig, err);
        REQUIRE(c.rig.order(ref).state == OrderState::Working);
        REQUIRE(wait_until([&] { return c.line(ref) && c.line(ref)->price == Approx(old_price); }, 2000));
        CHECK(std::isnan(c.line(ref)->was));
        CHECK(c.line(ref)->grip);
        REQUIRE(wait_until([&] { return c.w->chart_status().startsWith("Not modified: "); }, 2000));
        c.rig.broker->set_faults({});
    };
    SECTION("a bracket's leg") {
        const auto r = c.working_bracket();
        refused_later(r.order_refs[1], 30, 10.40);
        CHECK(c.limit(r.order_refs[1]) == Approx(10.40));
    }
    SECTION("a single order") {
        const auto single = c.rig.send(c.rig.place(TradeRig::stock(), Side::Buy, 5, 9.80));
        REQUIRE(single.sent);
        REQUIRE(wait_until([&] { return c.line(single.order_ref) && c.line(single.order_ref)->grip; }, 3000));
        refused_later(single.order_ref, -20, 9.80);
        CHECK(c.limit(single.order_ref) == Approx(9.80));
    }
    SECTION("a router that refuses before transmitting") {
        const auto single = c.rig.send(c.rig.place(TradeRig::stock(), Side::Buy, 5, 9.80));
        REQUIRE(single.sent);
        REQUIRE(wait_until([&] { return c.line(single.order_ref) && c.line(single.order_ref)->grip; }, 3000));
        demo::DemoBroker::Faults refuse;
        refuse.refuse_dispatch = true;
        c.rig.broker->set_faults(refuse);
        c.drag(single.order_ref, -20);
        REQUIRE(wait_until([&] { return c.w->chart_status().startsWith("Not modified"); }, 2000));
        REQUIRE(wait_until([&] { return c.line(single.order_ref) && c.line(single.order_ref)->price == Approx(9.80); }, 2000));
        CHECK(c.limit(single.order_ref) == Approx(9.80));
    }
}

TEST_CASE("a move ends with nothing sent when its order changes under the prompt", "[chart][working]") {
    WorkRig c;
    const auto r = c.working_bracket();
    const QString tp = r.order_refs[1];
    c.drag(tp, 30);
    REQUIRE(c.w->move_prompt());
    const int before = c.rig.broker->dispatched();
    // Modified elsewhere (the Orders panel, TWS) while the prompt is open.
    REQUIRE(c.rig.send(*c.rig.svc->amend_draft(tp, 10, 10.45)).sent);
    REQUIRE(wait_until([&] { return c.w->moving_ref().isEmpty(); }, 2000));
    CHECK(c.w->move_prompt() == nullptr);
    CHECK(c.w->chart_status() == "The order changed while it was being moved. Nothing was sent.");
    REQUIRE(wait_until([&] { return c.limit(tp) == Approx(10.45); }, 2000));
    CHECK(c.rig.broker->dispatched() == before + 1);  // only the other amend
}

TEST_CASE("a second line can't be moved while a move waits in the prompt", "[chart][working]") {
    WorkRig c;
    const auto r = c.working_bracket();
    c.drag(r.order_refs[1], 30);
    REQUIRE(c.w->moving_ref() == r.order_refs[1]);
    c.drag(r.order_refs[2], -20);
    CHECK(c.w->moving_ref() == r.order_refs[1]);
    CHECK(c.line(r.order_refs[2])->price == Approx(9.60));
    CHECK(c.w->chart_status() == "Send or undo the other move first.");
}

// ================================================================ the card, Cancel exits and Flatten
TEST_CASE("a click on a bracket's tag opens its card; Cancel exits cancels both exits once the entry has filled", "[chart][working]") {
    WorkRig c;
    const auto r = c.working_bracket();
    c.click(r.order_refs[2]);
    auto* card = c.w->bracket_card();
    REQUIRE(card);
    CHECK(card->bracket_id() == c.bracket_id(r));
    CHECK(card->text().contains(QString::fromUtf8("Bracket · DEMO1")));
    CHECK(card->text().contains("ENTRY WORKING"));
    CHECK_FALSE(card->cancel_exits_button()->isEnabled());  // before the entry fills
    CHECK_FALSE(card->flatten_button()->isEnabled());
    c.fill_entry(r);
    REQUIRE(wait_until([&] { return c.w->bracket_card() && c.w->bracket_card()->text().contains("ENTRY FILLED"); }, 2000));
    card = c.w->bracket_card();
    CHECK(card->text().contains("Bought 10 @ 9.90"));
    CHECK(card->flatten_button()->text() == "Flatten 10");
    REQUIRE(card->cancel_exits_button()->isEnabled());
    // Asked first; No sends nothing.
    c.answer = false;
    const int before = c.rig.broker->dispatched();
    card->cancel_exits_button()->click();
    CHECK(c.asked == 1);
    CHECK(c.asked_text.contains("stay open with no exit"));
    spin(50);
    CHECK(c.rig.broker->dispatched() == before);
    c.answer = true;
    c.w->bracket_card()->cancel_exits_button()->click();
    REQUIRE(c.rig.spin_until([&] {
        return c.rig.order(r.order_refs[1]).state == OrderState::Cancelled && c.rig.order(r.order_refs[2]).state == OrderState::Cancelled;
    }));
    CHECK(c.w->chart_status() == "Cancel sent for both exits.");
    c.rig.wait_position("DEMO1", 10);  // the position stays
    // The card stays while the bracket holds shares: Flatten closes them.
    REQUIRE(wait_until([&] { return c.w->bracket_card() && c.w->bracket_card()->text().contains("EXITS DONE"); }, 2000));
    CHECK(c.w->bracket_card()->flatten_button()->isEnabled());
}

TEST_CASE("the open-position line's tag opens the card, and the right-click menu has the bracket's actions", "[chart][working]") {
    WorkRig c;
    const auto r = c.working_bracket();
    c.fill_entry(r);
    const QString pos = "position:" + c.bracket_id(r);
    REQUIRE(wait_until([&] { return c.line(pos) != nullptr; }, 2000));
    c.click(pos);
    REQUIRE(c.w->bracket_card());
    QMenu m;
    c.w->fill_working_menu(&m, r.order_refs[1]);
    QAction *cancel = nullptr, *flatten = nullptr;
    for (auto* a : m.actions()) {
        if (a->objectName() == "bracket_cancel_exits") cancel = a;
        if (a->objectName() == "bracket_flatten") flatten = a;
    }
    REQUIRE((cancel && flatten));
    CHECK(cancel->isEnabled());
    CHECK(flatten->isEnabled());
    CHECK(flatten->text() == "Flatten 10");
    // An outside order or a single order has no bracket actions.
    QMenu none;
    c.w->fill_working_menu(&none, "ext:demo:x");
    CHECK(none.isEmpty());
}

TEST_CASE("Flatten cancels the exits, waits until both are done, then opens the ticket for what is held", "[chart][working][flatten]") {
    WorkRig c;
    const auto r = c.working_bracket();
    c.fill_entry(r);
    c.rig.wait_position("DEMO1", 10);
    // The states at the moment the ticket opens: no exit may still fill.
    QVector<OrderState> exits_then;
    c.ctx.open_ticket = [&](const ui::TicketRequest& t) {
        c.tickets.push_back(t);
        exits_then = {c.rig.order(r.order_refs[1]).state, c.rig.order(r.order_refs[2]).state};
    };
    c.w->flatten_bracket(c.bracket_id(r));
    CHECK(c.asked == 1);
    CHECK(c.asked_text.contains("Nothing is sold until you place that order"));
    REQUIRE(wait_until([&] { return !c.tickets.isEmpty(); }, 3000));
    CHECK_FALSE(c.w->flattening());
    REQUIRE(c.tickets.size() == 1);
    const auto& t = c.tickets.front();
    CHECK(t.side == ui::TicketRequest::Side::Sell);
    CHECK(t.quantity == Approx(10));
    CHECK(t.broker == "demo");
    CHECK(t.account == "DEMO001");
    CHECK(t.instrument.code == "DEMO1");
    CHECK(exits_then == QVector<OrderState>{OrderState::Cancelled, OrderState::Cancelled});
    // Flatten opened the ticket only: nothing was sold.
    CHECK(c.rig.svc->position("demo", "DEMO001", "DEMO1") == std::optional<double>(10));
}

TEST_CASE("Flatten never opens the close while an exit is still working, and stops with nothing sold", "[chart][working][flatten]") {
    WorkRig c;
    const auto r = c.working_bracket();
    c.fill_entry(r);
    c.rig.wait_position("DEMO1", 10);
    c.w->flatten_timeout_ms = 500;
    SECTION("the broker never confirms the cancels") {
        demo::DemoBroker::Faults f;
        f.drop_acks = true;
        c.rig.broker->set_faults(f);
        c.w->flatten_bracket(c.bracket_id(r));
        CHECK(c.w->flattening());
        REQUIRE(wait_until([&] { return !c.w->flattening(); }, 3000));
        CHECK(c.tickets.isEmpty());
        CHECK(c.w->chart_status().startsWith("Flatten stopped: "));
        CHECK(c.w->chart_status().contains("Nothing was sold"));
    }
    SECTION("the router refuses the cancels") {
        demo::DemoBroker::Faults f;
        f.refuse_dispatch = true;
        c.rig.broker->set_faults(f);
        c.w->flatten_bracket(c.bracket_id(r));
        REQUIRE(wait_until([&] { return !c.w->flattening(); }, 3000));
        CHECK(c.tickets.isEmpty());
        CHECK(c.w->chart_status().startsWith("Flatten stopped: "));
        CHECK(c.rig.order(r.order_refs[1]).state == OrderState::Working);
    }
    SECTION("No at the question: nothing at all") {
        c.answer = false;
        const int before = c.rig.broker->dispatched();
        c.w->flatten_bracket(c.bracket_id(r));
        CHECK_FALSE(c.w->flattening());
        spin(50);
        CHECK(c.rig.broker->dispatched() == before);
    }
    CHECK(c.rig.svc->position("demo", "DEMO001", "DEMO1") == std::optional<double>(10));
}

TEST_CASE("Flatten of a bracket whose exit filled while it waited closes only what is left", "[chart][working][flatten]") {
    WorkRig c;
    const auto r = c.working_bracket();
    c.fill_entry(r);
    c.rig.wait_position("DEMO1", 10);
    // The take profit fills 4 before Flatten: 6 are held.
    c.rig.broker->fill(c.rig.order(r.order_refs[1]).broker_order_id, 4, 10.40);
    REQUIRE(c.rig.spin_until([&] { return c.rig.order(r.order_refs[1]).filled() == Approx(4); }));
    c.rig.wait_position("DEMO1", 6);
    c.w->flatten_bracket(c.bracket_id(r));
    REQUIRE(wait_until([&] { return !c.tickets.isEmpty(); }, 3000));
    CHECK(c.tickets.front().quantity == Approx(6));
}

// ================================================================ the close warning (D6)
TEST_CASE("the close warning: 15 minutes before the close, from the calendar, early closes too", "[chart][working][close]") {
    TradeRig rig;
    const auto r = send_bracket(rig, bracket_of(rig, 10, 9.90, 10.40, 9.60));
    REQUIRE(r.sent);
    REQUIRE(rig.spin_until([&] { return rig.order(r.order_refs[2]).state == OrderState::Working; }));
    TempStores s;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    const auto close = ui::calendar_close(&cal);
    auto at = [&](Millis t) { return ui::expiring_brackets(rig.svc->orders(), t, close); };
    // Before the entry fills: nothing (the exits are held, there is no position to leave open).
    CHECK(at(et(2026, 12, 18, 15, 50)).isEmpty());
    rig.broker->fill(rig.order(r.order_refs[0]).broker_order_id, 10, 9.90);
    REQUIRE(rig.spin_until([&] { return rig.order(r.order_refs[0]).state == OrderState::Filled; }));
    // A regular Friday: from 15:45 to the 16:00 close.
    CHECK(at(et(2026, 12, 18, 15, 44)).isEmpty());
    const auto w = at(et(2026, 12, 18, 15, 45));
    REQUIRE(w.size() == 1);
    CHECK(w.front().text == "DEMO1 exits expire at 16:00 ET. The position stays open.");
    CHECK(w.front().bracket_id == rig.order(r.order_refs[0]).request.bracket_id);
    CHECK(at(et(2026, 12, 18, 15, 59)).size() == 1);
    CHECK(at(et(2026, 12, 18, 16, 0)).isEmpty());
    // Christmas Eve 2026 (a Thursday) closes at 13:00: the warning from 12:45, none at 15:45.
    const auto early = at(et(2026, 12, 24, 12, 45));
    REQUIRE(early.size() == 1);
    CHECK(early.front().text == "DEMO1 exits expire at 13:00 ET. The position stays open.");
    CHECK(at(et(2026, 12, 24, 15, 45)).isEmpty());
    // A weekend: none.
    CHECK(at(et(2026, 12, 19, 15, 45)).isEmpty());
    // The exits done: none.
    rig.svc->cancel(r.order_refs[1]);
    rig.svc->cancel(r.order_refs[2]);
    REQUIRE(rig.spin_until([&] { return rig.order(r.order_refs[2]).state == OrderState::Cancelled; }));
    CHECK(at(et(2026, 12, 18, 15, 50)).isEmpty());
}

TEST_CASE("the close warning shows under the stop loss's tag, on the card and in the Orders dock", "[chart][working][close]") {
    WorkRig c;
    const auto r = c.working_bracket();
    c.fill_entry(r);
    Millis now = et(2026, 12, 18, 15, 40);
    c.w->clock = [&] { return now; };
    c.w->session_close = ui::calendar_close(&c.cal);
    c.w->set_orders_account({});  // rebuilds the lines
    REQUIRE(c.line(r.order_refs[2]));
    CHECK(c.line(r.order_refs[2])->flag.isEmpty());
    now = et(2026, 12, 18, 15, 46);
    c.w->set_orders_account({});
    const QString text = "DEMO1 exits expire at 16:00 ET. The position stays open.";
    CHECK(c.line(r.order_refs[2])->flag == text);
    CHECK(c.line(r.order_refs[1])->flag.isEmpty());  // once per bracket
    c.click(r.order_refs[2]);
    REQUIRE(c.w->bracket_card());
    CHECK(c.w->bracket_card()->text().contains(text));
    // The Orders dock.
    ui::OrdersPanel panel(c.ctx);
    panel.clock = [&] { return now; };
    panel.session_close = ui::calendar_close(&c.cal);
    panel.refresh_close_banner();
    CHECK_FALSE(panel.close_banner()->isHidden());
    CHECK(panel.close_banner()->text() == text);
    now = et(2026, 12, 18, 16, 1);
    panel.refresh_close_banner();
    CHECK(panel.close_banner()->isHidden());
}

// ================================================================ review fixes
TEST_CASE("a move ended while the button is still down never comes back in the same drag", "[chart][working][errors]") {
    WorkRig c;
    c.s.user->set_setting(ui::kChartOrderDragConfirmKey, false);  // a release would send
    const auto r = c.working_bracket();
    const QString sl = r.order_refs[2];
    const QRectF t = c.tag(sl);
    REQUIRE_FALSE(t.isEmpty());
    const QPointF from = t.center();
    int menus = 0;
    QObject::connect(c.w->view(), &chart::ChartView::context_menu, [&](QPoint, QString) { ++menus; });
    const int before = c.rig.broker->dispatched();
    c.mouse(QEvent::MouseButtonPress, from);
    c.mouse(QEvent::MouseMove, from + QPointF(0, -10));
    c.mouse(QEvent::MouseMove, from + QPointF(0, -20));
    REQUIRE(c.w->moving_ref() == sl);
    SECTION("Esc") {
        c.key(Qt::Key_Escape);
        CHECK(c.w->chart_status() == "Move undone. Nothing was sent.");
    }
    SECTION("the right button") {
        c.button(QEvent::MouseButtonPress, from + QPointF(0, -20), Qt::RightButton, Qt::LeftButton | Qt::RightButton);
        CHECK(c.w->chart_status() == "Move undone. Nothing was sent.");
        QContextMenuEvent menu(QContextMenuEvent::Mouse, (from + QPointF(0, -20)).toPoint(), c.w->view()->mapToGlobal((from + QPointF(0, -20)).toPoint()));
        QApplication::sendEvent(c.w->view(), &menu);
        CHECK(menus == 0);  // the press that ended the drag opens no menu
        c.button(QEvent::MouseButtonRelease, from + QPointF(0, -20), Qt::RightButton, Qt::LeftButton);
    }
    SECTION("the order changed at the broker (TWS) during the drag") {
        c.rig.broker->change_outside(c.rig.order(sl).broker_order_id, OrderType::Stop, kNaN, 9.55);
        REQUIRE(c.rig.spin_until([&] { return c.stop(sl) == Approx(9.55); }));
        REQUIRE(wait_until([&] { return c.w->moving_ref().isEmpty(); }, 2000));
        CHECK(c.w->chart_status() == "The order changed while it was being moved. Nothing was sent.");
    }
    CHECK(c.w->moving_ref().isEmpty());
    CHECK_FALSE(c.w->view()->dragging_order());
    // The pointer keeps going and is let go: nothing moves, nothing is sent.
    c.mouse(QEvent::MouseMove, from + QPointF(0, -30));
    c.mouse(QEvent::MouseMove, from + QPointF(0, -40));
    CHECK(c.w->moving_ref().isEmpty());
    c.mouse(QEvent::MouseButtonRelease, from + QPointF(0, -40));
    spin(100);
    CHECK(c.rig.broker->dispatched() == before);
    CHECK(c.w->move_prompt() == nullptr);
}

TEST_CASE("a press that moves less than 4 px is a click, not a move", "[chart][working]") {
    WorkRig c;
    c.s.user->set_setting(ui::kChartOrderDragConfirmKey, false);
    const auto r = c.working_bracket();
    const int before = c.rig.broker->dispatched();
    const QRectF t = c.tag(r.order_refs[1]);
    REQUIRE_FALSE(t.isEmpty());
    c.mouse(QEvent::MouseButtonPress, t.center());
    c.mouse(QEvent::MouseMove, t.center() + QPointF(0, 3));
    CHECK(c.w->moving_ref().isEmpty());
    c.mouse(QEvent::MouseButtonRelease, t.center() + QPointF(0, 3));
    spin(50);
    CHECK(c.rig.broker->dispatched() == before);
    CHECK(c.w->bracket_card());  // the click opened the bracket's card
}

TEST_CASE("no line has a grip while a modify couldn't be sent from the chip's account", "[chart][working]") {
    WorkRig c;
    const auto r = c.working_bracket();
    REQUIRE(c.line(r.order_refs[2])->grip);
    SECTION("trading off for the account") { c.rig.svc->set_account_enabled("demo", "DEMO001", false); }
    SECTION("a live account without the owner's sign-off") { c.rig.broker->set_paper_flag(market::PaperFlag::Live); }
    REQUIRE(wait_until([&] { return c.line(r.order_refs[2]) && !c.line(r.order_refs[2])->grip; }, 2000));
    for (const auto& l : c.w->view()->order_overlay().lines) CHECK_FALSE(l.grip);
    const int before = c.rig.broker->dispatched();
    c.drag(r.order_refs[2], -20);
    CHECK(c.w->moving_ref().isEmpty());
    spin(50);
    CHECK(c.rig.broker->dispatched() == before);
}

TEST_CASE("a move through the market always gets the prompt, and Send modify sends only what the prompt showed",
          "[chart][working]") {
    WorkRig c;
    c.s.user->set_setting(ui::kChartOrderDragConfirmKey, false);  // the switch off: these still ask
    const auto r = c.working_bracket();
    c.fill_entry(r);  // the exits work at the broker (not held)
    const int before = c.rig.broker->dispatched();
    SECTION("a target dragged under the bid would fill at once") {
        c.drag_to(r.order_refs[1], 9.95);  // the bid is 10.00
        REQUIRE(c.w->move_prompt());
        auto labels = c.w->move_prompt()->findChildren<QLabel*>();
        CHECK(std::any_of(labels.cbegin(), labels.cend(), [](QLabel* l) { return l->text() == "The market is at 10.00: this order would fill at once."; }));
        CHECK(c.w->move_prompt()->account()->text().contains("PAPER"));
        CHECK(c.rig.broker->dispatched() == before);
        c.w->move_prompt()->send_button()->click();
        REQUIRE(wait_until([&] { return c.limit(r.order_refs[1]) < 10.0; }, 3000));
    }
    SECTION("a stop dragged over the bid is refused: it would trigger at once") {
        c.drag_to(r.order_refs[2], 10.02);
        CHECK(c.w->move_prompt() == nullptr);
        CHECK(c.w->chart_status().startsWith("Not modified: A sell stop at"));
        CHECK(c.line(r.order_refs[2])->price == Approx(9.60));
        spin(50);
        CHECK(c.rig.broker->dispatched() == before);
    }
    SECTION("the market moves through the new price while the prompt is open: asked again first") {
        c.s.user->set_setting(ui::kChartOrderDragConfirmKey, true);
        const double to = c.drag_to(r.order_refs[1], 10.20);
        REQUIRE(c.w->move_prompt());
        c.rig.bid = 10.30;
        c.rig.ask = 10.35;
        c.w->move_prompt()->send_button()->click();
        CHECK(c.w->chart_status() == "The checks changed. Read the prompt again before sending.");
        REQUIRE(c.w->move_prompt());
        auto labels = c.w->move_prompt()->findChildren<QLabel*>();
        CHECK(std::any_of(labels.cbegin(), labels.cend(), [](QLabel* l) { return l->text().endsWith("would fill at once."); }));
        spin(50);
        CHECK(c.rig.broker->dispatched() == before);
        c.w->move_prompt()->send_button()->click();  // read: now it goes
        REQUIRE(wait_until([&] { return c.limit(r.order_refs[1]) == Approx(to); }, 3000));
    }
}

TEST_CASE("a move left in the prompt expires, and a reconnect ends it", "[chart][working][errors]") {
    WorkRig c;
    const auto r = c.working_bracket();
    Millis now = et(2026, 12, 19, 12, 0);
    c.w->clock = [&] { return now; };
    c.drag(r.order_refs[1], 30);
    REQUIRE(c.w->move_prompt());
    const int before = c.rig.broker->dispatched();
    SECTION("after 30 s") {
        now += ui::kMovePromptMs + 1;
        c.w->move_prompt()->send_button()->click();
        CHECK(c.w->chart_status() == "The move waited too long to be sent. Nothing was sent. Drag the line again.");
    }
    SECTION("a new connection") {
        c.rig.broker->reconnect();
        spin(100);
        if (c.w->move_prompt()) c.w->move_prompt()->send_button()->click();
        CHECK((c.w->chart_status() == "The connection to the broker changed while the move waited. Nothing was sent." ||
               c.w->chart_status() == "The order changed while it was being moved. Nothing was sent."));
    }
    CHECK(c.w->moving_ref().isEmpty());
    CHECK(c.w->move_prompt() == nullptr);
    spin(50);
    CHECK(c.rig.broker->dispatched() == before);
    CHECK(c.limit(r.order_refs[1]) == Approx(10.40));
}

TEST_CASE("a move ends with nothing sent when its order fills under the prompt", "[chart][working]") {
    WorkRig c;
    const auto single = c.rig.send(c.rig.place(TradeRig::stock(), Side::Buy, 5, 9.80));
    REQUIRE(single.sent);
    REQUIRE(wait_until([&] { return c.line(single.order_ref) && c.line(single.order_ref)->grip; }, 3000));
    c.drag(single.order_ref, -20);
    REQUIRE(c.w->move_prompt());
    const int before = c.rig.broker->dispatched();
    c.rig.broker->fill(c.rig.order(single.order_ref).broker_order_id, 5, 9.80);
    REQUIRE(wait_until([&] { return c.w->moving_ref().isEmpty(); }, 2000));
    CHECK(c.w->move_prompt() == nullptr);
    CHECK(c.w->chart_status() == "The order changed while it was being moved. Nothing was sent.");
    CHECK(c.rig.broker->dispatched() == before);
}

TEST_CASE("Cancel exits waits for the entry: a partly filled entry still working keeps its exits", "[chart][working]") {
    WorkRig c;
    const auto r = c.working_bracket();
    c.fill_entry(r, 4, 9.90);  // 4 of 10: the entry still works
    c.click(r.order_refs[2]);
    REQUIRE(c.w->bracket_card());
    CHECK(c.w->bracket_card()->text().contains("PARTLY FILLED"));
    CHECK_FALSE(c.w->bracket_card()->cancel_exits_button()->isEnabled());
    CHECK(c.w->bracket_card()->cancel_exits_button()->toolTip().contains("Flatten cancels the entry too"));
    CHECK(c.w->bracket_card()->flatten_button()->isEnabled());
    QMenu m;
    c.w->fill_working_menu(&m, r.order_refs[1]);
    for (auto* a : m.actions())
        if (a->objectName() == "bracket_cancel_exits") CHECK_FALSE(a->isEnabled());
    const int before = c.rig.broker->dispatched();
    c.w->cancel_exits(c.bracket_id(r));
    CHECK(c.asked == 0);
    CHECK(c.w->chart_status().startsWith("Not cancelled: the entry is still working"));
    spin(50);
    CHECK(c.rig.broker->dispatched() == before);
    CHECK(c.rig.order(r.order_refs[1]).state == OrderState::Working);
}

TEST_CASE("the card's actions are safe when the card goes while their question is open", "[chart][working][errors]") {
    WorkRig c;
    const auto r = c.working_bracket();
    c.fill_entry(r);
    c.rig.wait_position("DEMO1", 10);
    c.click(r.order_refs[2]);
    REQUIRE(c.w->bracket_card());
    // While the question is open the target fills in full: the stop is cancelled (OCO), nothing is held, the card goes.
    c.w->ask = [&](const QString&, const QString&) {
        ++c.asked;
        c.rig.broker->fill(c.rig.order(r.order_refs[1]).broker_order_id, 10, 10.40);
        c.rig.spin_until([&] { return !ui::order_open(c.rig.order(r.order_refs[2])); });
        spin(100);
        return true;
    };
    SECTION("Cancel exits") { c.w->bracket_card()->cancel_exits_button()->click(); }
    SECTION("Flatten") { c.w->bracket_card()->flatten_button()->click(); }
    CHECK(c.asked == 1);
    REQUIRE(wait_until([&] { return c.w->bracket_card() == nullptr; }, 2000));
    spin(100);
    CHECK(c.tickets.isEmpty());
    CHECK_FALSE(c.w->flattening());
}

TEST_CASE("the card closes once nothing of its bracket is open or held, with Esc, and with the chart's symbol", "[chart][working]") {
    WorkRig c;
    const auto r = c.working_bracket();
    c.click(r.order_refs[2]);
    REQUIRE(c.w->bracket_card());
    c.key(Qt::Key_Escape);
    CHECK(c.w->bracket_card() == nullptr);
    c.click(r.order_refs[2]);
    REQUIRE(c.w->bracket_card());
    Instrument other = TradeRig::stock();
    other.code = "DEMO2";
    other.id = c.master.ensure(other);
    c.w->set_instrument(other);
    REQUIRE(wait_until([&] { return c.w->bracket_card() == nullptr; }, 2000));
    c.w->set_instrument(c.demo1);
    REQUIRE(wait_until([&] { return c.line(r.order_refs[2]) != nullptr; }, 2000));
    c.click(r.order_refs[2]);
    REQUIRE(c.w->bracket_card());
    c.rig.svc->cancel(r.order_refs[0]);  // the entry, unfilled: its exits go with it
    REQUIRE(c.rig.spin_until([&] {
        for (const auto& ref : r.order_refs)
            if (ui::order_open(c.rig.order(ref))) return false;
        return true;
    }, 3000));
    REQUIRE(wait_until([&] { return c.w->bracket_card() == nullptr; }, 2000));
}

TEST_CASE("Flatten sizes the close only from positions that include the bracket's last fill", "[chart][working][flatten]") {
    WorkRig c;
    const auto r = c.working_bracket();
    c.fill_entry(r);
    c.rig.wait_position("DEMO1", 10);
    c.rig.broker->publish_positions_incomplete();
    c.rig.wait_positions_incomplete();
    SECTION("they come: the ticket then") {
        c.w->flatten_bracket(c.bracket_id(r));
        REQUIRE(c.rig.spin_until([&] { return c.rig.order(r.order_refs[2]).state == OrderState::Cancelled; }));
        spin(100);
        CHECK(c.w->flattening());
        CHECK(c.tickets.isEmpty());
        c.rig.broker->set_position("DEMO1", 10, 9.90);  // a complete list again
        REQUIRE(wait_until([&] { return !c.tickets.isEmpty(); }, 3000));
        CHECK(c.tickets.front().quantity == Approx(10));
    }
    SECTION("they never come: it stops, saying the exits are gone") {
        c.w->flatten_timeout_ms = 500;
        c.w->flatten_bracket(c.bracket_id(r));
        REQUIRE(wait_until([&] { return !c.w->flattening(); }, 3000));
        CHECK(c.tickets.isEmpty());
        CHECK(c.w->chart_status().contains("positions don't include the bracket's last fill"));
        CHECK(c.w->chart_status().contains("The take profit and stop loss were cancelled: the position has no exit."));
    }
}

TEST_CASE("Flatten on a broker whose one cancel takes the group waits for the broker's word", "[chart][working][flatten]") {
    demo::DemoBroker::Options o;
    o.replace_mode = true;  // cancel_cancels_bracket, as Alpaca
    WorkRig c(o);
    const auto r = c.working_bracket();
    c.fill_entry(r);
    c.rig.wait_position("DEMO1", 10);
    c.w->flatten_timeout_ms = 600;
    demo::DemoBroker::Faults f;
    f.refuse_dispatch = true;
    c.rig.broker->set_faults(f);
    c.w->flatten_bracket(c.bracket_id(r));
    spin(150);
    CHECK(c.w->flattening());  // a refusal alone doesn't stop it here
    REQUIRE(wait_until([&] { return !c.w->flattening(); }, 3000));
    CHECK(c.tickets.isEmpty());
    CHECK(c.w->chart_status().startsWith("Flatten stopped: "));
    CHECK(c.w->chart_status().endsWith(")"));  // the refusal, named
}

TEST_CASE("a single order on a broker that replaces is drawn as its new order, the old price as a ghost", "[chart][working]") {
    demo::DemoBroker::Options o;
    o.replace_mode = true;
    WorkRig c(o);
    c.s.user->set_setting(ui::kChartOrderDragConfirmKey, false);
    const auto single = c.rig.send(c.rig.place(TradeRig::stock(), Side::Buy, 5, 9.80));
    REQUIRE(single.sent);
    REQUIRE(wait_until([&] { return c.line(single.order_ref) && c.line(single.order_ref)->grip; }, 3000));
    SECTION("while the broker hasn't answered") {
        demo::DemoBroker::Faults hold;
        hold.hold_dispatch = true;
        c.rig.broker->set_faults(hold);
        const double to = c.drag(single.order_ref, -20);
        REQUIRE(wait_until([&] { return c.line(single.order_ref) == nullptr && c.w->view()->order_overlay().lines.size() == 1; }, 2000));
        const auto& l = c.w->view()->order_overlay().lines.front();
        CHECK(l.price == Approx(to));
        CHECK(l.was == Approx(9.80));
        CHECK_FALSE(l.grip);
    }
    SECTION("answered") {
        const double to = c.drag(single.order_ref, -20);
        REQUIRE(wait_until([&] { return c.w->chart_status() == "Modified."; }, 3000));
        REQUIRE(c.w->view()->order_overlay().lines.size() == 1);
        CHECK(c.w->view()->order_overlay().lines.front().price == Approx(to));
        CHECK(c.w->view()->order_overlay().lines.front().order_ref != single.order_ref);
    }
}

// ================================================================ a picture
TEST_CASE("working brackets on the chart, as a picture", "[.screenshot][chart][working]") {
    // SWA_WORKING_SHOT=<png>: a filled bracket, its stop dragged with the prompt open, and its card; dark, then "-light".
    const QString path = qEnvironmentVariable("SWA_WORKING_SHOT");
    if (path.isEmpty()) return;
    for (const bool dark : {true, false}) {
        WorkRig c;
        c.w->view()->set_theme(dark ? chart::Theme::dark_theme() : chart::Theme::light_theme());
        const auto r = c.working_bracket();
        c.fill_entry(r);
        c.w->show();
        spin(200);
        c.click(r.order_refs[2]);
        c.drag(r.order_refs[2], -25);
        c.paint();
        spin(50);
        QString p = path;
        if (!dark) p.replace(".png", "-light.png");
        CHECK(c.w->grab().save(p));
    }
}
