// SPDX-License-Identifier: Apache-2.0
// SWA tests: the trading UI (docs/ib-alpaca-trading-plan.md, Phase 8 items 5 and 6) over the demo broker: the
// order ticket and its confirmation, the chain's double-click entry, the Orders panel, Settings → Trading and the
// main window's Orders window and Unknown segment. Synthetic only.
#include <DockAreaWidget.h>
#include <DockManager.h>
#include <DockWidget.h>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QHeaderView>
#include <QScrollArea>
#include <QScrollBar>
#include <QTabBar>
#include <QTableView>
#include <QToolButton>
#include <QToolTip>
#include <QHelpEvent>
#include <QStyle>
#include <QKeyEvent>
#include <QWheelEvent>
#include <QFontMetricsF>
#include <QLayout>
#include <QLineEdit>
#include <QDialog>
#include <QSplitter>

#include "demo/demo.hpp"
#include "demo/demo_broker.hpp"
#include "market/registry.hpp"
#include "market/symbology.hpp"
#include "options/options.hpp"
#include "test_support.hpp"
#include "trades/round_trips.hpp"
#include "trading/journal.hpp"
#include "trading/order_service.hpp"
#include "ui/dialogs.hpp"
#include "ui/main_window.hpp"
#include "ui/option_chain.hpp"
#include "ui/order_ticket.hpp"
#include "ui/orders_panel.hpp"
#include "ui/quick_trade.hpp"

using namespace swa;
using namespace swa_test;

namespace {

const Millis kNow = QDateTime(QDate(2026, 12, 8), QTime(15, 0), QTimeZone::UTC).toMSecsSinceEpoch();

bool wait_for(const std::function<bool()>& cond, int ms = 3000) {
    for (int waited = 0; waited < ms && !cond(); waited += 10) spin(10);
    return cond();
}

Instrument make_stock(market::InstrumentMaster& master, const QString& code) {
    Instrument in;
    in.code = code;
    in.name = code + " Synthetic Inc";
    in.synthetic = true;
    in.id = master.ensure(in);
    return in;
}

// One expiry of standard AAA options, strikes 90..110 by 5.
struct FakeChain final : market::IOptionChainProvider {
    QString id() const override { return "fake"; }
    QString feed() const override { return "test"; }
    void expiries(const Instrument&, quint64 gen, std::function<void(market::ChainSpec)> done) override {
        market::ChainSpec s;
        s.provider = id();
        s.feed = feed();
        s.generation = gen;
        s.expiries = {QDate(2026, 12, 18)};
        s.strikes = {90, 95, 100, 105, 110};
        s.roots = {{"AAA", 100, true}};
        done(s);
    }
    void contracts(const Instrument&, const QDate& expiry, const QString& root, quint64 gen,
                   std::function<void(market::ChainContracts)> done) override {
        market::ChainContracts r;
        r.generation = gen;
        for (double k : {90.0, 95.0, 100.0, 105.0, 110.0})
            for (QChar right : {QChar('C'), QChar('P')}) {
                market::ChainContract c;
                c.instrument.code = market::symbology::occ_compact({root, expiry, right, k});
                c.instrument.exchange = "USOPT";
                c.instrument.kind = InstrumentKind::Option;
                c.instrument.expiry = expiry;
                c.instrument.strike = k;
                c.instrument.right = right;
                c.instrument.multiplier = 100;
                c.instrument.option_root = root;
                c.instrument.synthetic = true;
                r.contracts.push_back(c);
            }
        done(r);
    }
};

// Money as the product formats it (the user's locale), so the expected strings follow the locale the tests run in.
QString cur(double v) { return QLocale().toCurrencyString(v, "$"); }
QString cur0(double v) { return "$" + QLocale().toString(v, 'f', 0); }

// Forwards to a demo broker but never answers a preview until the test does.
struct HoldPreviewRouter final : market::IOrderRouter {
    market::IOrderRouter& inner;
    std::function<void(market::OrderPreview)> held;
    int calls{0};
    quint64 bump{0};  // a new connection the broker's status doesn't show (the account stays on the login)
    bool hold_resolve{false};  // a slow contract lookup: the answer waits in resolve_held
    std::function<void(market::BrokerContract)> resolve_held;
    explicit HoldPreviewRouter(demo::DemoBroker& b) : inner(static_cast<market::IOrderRouter&>(b)) {}
    QString broker_id() const override { return inner.broker_id(); }
    market::BrokerCapabilities capabilities() const override { return inner.capabilities(); }
    void resolve(const Instrument& in, std::function<void(market::BrokerContract)> done) override {
        if (hold_resolve) resolve_held = std::move(done);
        else inner.resolve(in, std::move(done));
    }
    void preview(const market::OrderRequest&, std::function<void(market::OrderPreview)> done) override {
        held = std::move(done);
        ++calls;
    }
    quint64 connection_generation() const override { return inner.connection_generation() + bump; }
    QString trading_blocked() const override { return inner.trading_blocked(); }
    void dispatch(const market::OrderOp& op, std::function<void(market::DispatchResult)> done) override { inner.dispatch(op, std::move(done)); }
    void reconcile(std::function<void(market::ReconcileResult)> done) override { inner.reconcile(std::move(done)); }
};

// Stock sales that open a short position are refused by default (0013): for a test that sells what isn't held.
void allow_short_stock(orders::OrderService& svc) {
    auto l = svc.limits();
    l.allow_short_stock = true;
    svc.set_limits(l);
}

struct TradeUi {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal{*s.market, SWA_TEST_TZDATA};
    market::InstrumentMaster master{*s.market};
    history::HistoryService hist{*s.market, cal, master, hub};
    history::QuoteService quotes{hub, cal};
    indicators::IndicatorHost host{hist, master, cal, SWA_TEST_TZDATA};
    QTemporaryDir tmp;
    scripting::BuildService builds{tmp.path() + "/sdk", tmp.path() + "/builds"};
    FakeChain fake;
    options::OptionChainService chain{hub, master, cal, nullptr, [] { return kNow; }};
    std::unique_ptr<demo::DemoBroker> broker;
    std::unique_ptr<orders::OrderJournal> journal;
    std::unique_ptr<orders::OrderService> svc;
    std::unique_ptr<HoldPreviewRouter> hold;
    std::unique_ptr<ui::OrderTicket> ticket;
    ui::AppContext ctx;
    Instrument aaa;
    double bid{10.00}, ask{10.05};

    explicit TradeUi(demo::DemoBroker::Options o = {}, bool with_router = true, bool hold_preview = false) {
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
        ctx.option_capacity = [] { return 100; };
        chain.set_provider(&fake);
        aaa = make_stock(master, "AAA");
        o.fill_interval_ms = 0;
        broker = std::make_unique<demo::DemoBroker>(hub, o);
        broker->set_quote_fn([this](const Instrument&) -> std::optional<std::pair<double, double>> { return std::pair{bid, ask}; });
        broker->start();
        journal = std::make_unique<orders::OrderJournal>(*s.user);
        svc = std::make_unique<orders::OrderService>(hub, *journal, s.user.get());
        orders::OrderService::Env env;
        env.quote = [this](const Instrument&) -> std::optional<market::MarketQuote> {
            market::MarketQuote q;
            q.bid = bid;
            q.ask = ask;
            q.last = (bid + ask) / 2;
            q.bid_time = q.ask_time = q.last_time = QDateTime::currentMSecsSinceEpoch();
            q.stream = true;
            q.provider = "test";
            return q;
        };
        env.regular_session = [](const Instrument&, Millis) { return std::optional<bool>(true); };
        svc->set_env(env);
        if (with_router) {
            if (hold_preview) {
                hold = std::make_unique<HoldPreviewRouter>(*broker);
                svc->add_router(hold.get());
            } else {
                svc->add_router(broker.get());
            }
            ctx.orders = svc.get();
            svc->set_account_enabled(o.id, o.account, true);
            ticket = std::make_unique<ui::OrderTicket>(ctx);
            ctx.open_ticket = [this](const ui::TicketRequest& r) {
                if (r.amend_ref.isEmpty()) ticket->open(r);
                else ticket->open_amend(r.amend_ref);
            };
        }
        // Ready: the service has the account's paper/live flag from the broker.
        if (with_router) REQUIRE(wait_for([this, o] { return svc->paper_of(o.id, o.account) == market::PaperFlag::Paper; }));
        else spin(30);  // nothing to wait for: no router, no service state
    }
    ~TradeUi() {
        ticket.reset();
        svc.reset();
        broker->stop();
    }
    void open(ui::TicketRequest::Side side, double qty, double price = kNaN) {
        ui::TicketRequest r;
        r.instrument = aaa;
        r.side = side;
        r.quantity = qty;
        r.price = price;
        ctx.open_ticket(r);
        REQUIRE(wait_for([this] { return ticket->contract_resolved(); }));
        spin(20);
    }
    // Presses Submit and answers the confirmation dialog.
    void submit(bool place) {
        ticket->on_confirm_dialog = [place](ui::OrderConfirmDialog* d) {
            QTimer::singleShot(0, d, [d, place] {
                if (place) d->place_button()->click();
                else d->reject();
            });
        };
        REQUIRE(ticket->submit_button()->isEnabled());
        ticket->submit_button()->click();
    }
    const orders::TrackedOrder* only_order() const { return svc->orders().size() == 1 ? &svc->orders().front() : nullptr; }
};

}  // namespace

TEST_CASE("the ladder spin box steps across a tier boundary", "[trading][ui]") {
    ui::LadderSpinBox b;
    market::TickLadder l;
    l.tiers = {{0, 0.01}, {3, 0.05}};
    b.set_ladder(l);
    b.setValue(2.99);
    b.stepBy(1);
    CHECK(b.value() == Catch::Approx(3.00));
    b.stepBy(1);
    CHECK(b.value() == Catch::Approx(3.05));
    b.stepBy(-1);
    CHECK(b.value() == Catch::Approx(3.00));
    b.stepBy(-1);
    CHECK(b.value() == Catch::Approx(2.99));
    l.tiers = {{0, 0.0001}, {1, 0.01}};
    b.set_ladder(l);
    CHECK(b.decimals() == 4);
}

TEST_CASE("the order ticket shows the quantity and the limit price", "[trading][ui]") {
    TradeUi t;
    t.open(ui::TicketRequest::Side::Buy, 25, 10.02);
    for (QWidget* box : {static_cast<QWidget*>(t.ticket->quantity_box()), static_cast<QWidget*>(t.ticket->limit_box())}) {
        const auto* edit = box->findChild<QLineEdit*>();
        REQUIRE(edit);
        CHECK(edit->width() >= edit->fontMetrics().horizontalAdvance(edit->text()));
    }
}

TEST_CASE("trading entry points are hidden without an order router", "[trading][ui]") {
    TradeUi u({}, false);
    CHECK_FALSE(ui::trading_available(u.ctx));
    auto win = std::make_unique<ui::MainWindow>(u.ctx);
    CHECK_FALSE(win->orders_dock());
    CHECK_FALSE(win->unknown_label());
    CHECK_FALSE(u.ctx.open_ticket);
    win.reset();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

TEST_CASE("double-clicking Bid or Ask in the chain opens no ticket: the ticket is on the right-click menu (D1)", "[trading][ui][quicktrade]") {
    TradeUi u;
    REQUIRE(ui::trading_available(u.ctx));
    ui::OptionChainPanel p(u.ctx);
    p.resize(1400, 500);
    p.show();
    p.follow(u.aaa);
    REQUIRE(wait_for([&] { return u.chain.rows().size() == 5; }));
    auto* m = p.model();
    const int row = 2;  // strike 100
    for (int c = 0; c < m->columnCount(); ++c) {
        if (c == m->strike_column()) continue;
        const auto f = m->field_at(c);
        if (f != ui::ChainField::Bid && f != ui::ChainField::Ask) continue;
        Q_EMIT p.view()->doubleClicked(m->index(row, c));
    }
    CHECK_FALSE(u.ticket->isVisible());
    CHECK(u.svc->orders().empty());
}

// No watchlist shows AAA here, so only the price holds of the chain and the ticket bring it to QuoteService.
static hub::TradeEvent print(const Instrument& in, double price) {
    hub::TradeEvent e;
    e.instrument = in.id;
    e.price = price;
    e.updates = hub::TradeUpdatesLast;
    e.time = QDateTime::currentMSecsSinceEpoch();
    e.provider = "test";
    return e;
}

TEST_CASE("the option chain centres on a stock's price though no watchlist shows the stock", "[trading][ui]") {
    TradeUi u;
    ui::OptionChainPanel p(u.ctx);
    p.resize(1000, 500);
    p.show();
    p.follow(u.aaa);
    REQUIRE(wait_for([&] { return u.chain.rows().size() == 5; }));
    u.hub.publish(hub::TradeTopic{u.aaa.id}, print(u.aaa, 104));  // strikes 90..110 by 5: nearest 105
    REQUIRE(wait_for([&] { return u.chain.underlying_last() == 104; }));
    CHECK(u.chain.centre_strike() == 105);
}

TEST_CASE("the order ticket holds a stock's price while it is open and lets go when it closes", "[trading][ui]") {
    TradeUi u;
    REQUIRE(ui::trading_available(u.ctx));
    u.open(ui::TicketRequest::Side::Buy, 3);
    REQUIRE(u.ticket->isVisible());
    u.hub.publish(hub::TradeTopic{u.aaa.id}, print(u.aaa, 117));
    REQUIRE(wait_for([&] {
        const auto s = u.quotes.snapshot(u.aaa.id);
        return s && s->last == 117;
    }));
    u.ticket->close();
    CHECK_FALSE(u.quotes.snapshot(u.aaa.id));  // no holder left: the snapshot is gone
}

TEST_CASE("a demo order goes from the ticket through preview and confirmation to a fill, then closes", "[trading][ui]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 3);
    CHECK(u.ticket->limit_box()->value() == Catch::Approx(10.05));  // no price given: a buy starts at the ask
    CHECK(u.ticket->preview_button()->isVisible());
    CHECK(u.ticket->position_button()->text().contains("opens"));
    // The checks come from OrderService, with passes listed.
    const auto& issues = u.ticket->issues();
    CHECK(std::any_of(issues.begin(), issues.end(), [](const orders::Issue& i) { return i.level == orders::Issue::Pass; }));
    CHECK_FALSE(orders::blocks(issues, {}));

    u.ticket->preview_button()->click();
    REQUIRE(wait_for([&] { return !u.ticket->preview_label()->text().startsWith("Asking"); }));
    CHECK(u.ticket->preview_label()->text().contains("Commission"));  // the notional is in the card above
    CHECK(u.broker->dispatched() == 0);  // a preview is not an order

    SECTION("no order goes out without the confirmation") {
        u.submit(false);
        CHECK(u.broker->dispatched() == 0);
        CHECK(u.svc->orders().empty());
        CHECK(u.ticket->status_label()->text().contains("Not sent"));
    }
    SECTION("placed, filled, and closed from the ticket") {
        u.submit(true);
        REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
        CHECK(u.broker->dispatched() == 1);
        CHECK(u.ticket->status_label()->text().contains("sent"));
        u.broker->tick();
        REQUIRE(wait_for([&] { return u.only_order()->state == market::OrderState::Filled; }));
        REQUIRE(wait_for([&] { return u.svc->position("demo", "DEMO001", "AAA") == std::optional<double>(3); }));
        // Close position: the portfolio's entry point opens a Sell for the whole position in its account.
        ui::TicketRequest r;
        r.instrument = u.aaa;
        r.side = ui::TicketRequest::Side::Sell;
        r.quantity = 3;
        r.broker = "demo";
        r.account = "DEMO001";
        u.ctx.open_ticket(r);
        REQUIRE(wait_for([&] { return u.ticket->contract_resolved(); }));
        spin(20);
        CHECK(u.ticket->position_button()->text().contains("closes"));
        CHECK(u.ticket->limit_box()->value() == Catch::Approx(10.00));  // a sell starts at the bid
        u.submit(true);
        REQUIRE(wait_for([&] { return u.svc->orders().size() == 2; }));
        u.broker->tick();
        REQUIRE(wait_for([&] { return u.svc->position("demo", "DEMO001", "AAA") == std::optional<double>(0); }));
    }
}

TEST_CASE("the ticket shows the router's refusal instead of 'sent'", "[trading][ui]") {
    SECTION("refused while it was handed over") {
        TradeUi u;
        demo::DemoBroker::Faults f;
        f.refuse_dispatch = true;
        u.broker->set_faults(f);
        u.open(ui::TicketRequest::Side::Buy, 3);
        u.submit(true);
        REQUIRE(u.only_order());
        CHECK(u.only_order()->state == market::OrderState::Rejected);
        CHECK(u.ticket->status_label()->text().contains("Not transmitted"));
        CHECK_FALSE(u.ticket->status_label()->text().contains("Order sent"));
    }
    SECTION("an amend on a broker that replaces, refused after it was handed over") {
        demo::DemoBroker::Options o;
        o.replace_mode = true;
        TradeUi u(o);
        u.svc->set_ack_timeout_ms(500);  // the op's deadline is 400 ms after the hand-over
        u.open(ui::TicketRequest::Side::Buy, 2, 9.50);
        u.submit(true);
        REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
        const QString old_ref = u.only_order()->order_ref;
        demo::DemoBroker::Faults slow;
        slow.delay_dispatch_ms = 450;  // the router reaches the write after the deadline: refused, later
        u.broker->set_faults(slow);
        ui::TicketRequest r;
        r.amend_ref = old_ref;
        u.ctx.open_ticket(r);
        REQUIRE(u.ticket->amending());
        u.ticket->limit_box()->setValue(9.60);
        spin(20);
        u.submit(true);
        CHECK(u.ticket->status_label()->text().contains("Modification sent"));
        CHECK(u.ticket->last_order_ref() != old_ref);  // the replacement order
        // The refusal names the replacement, which the ticket follows: it reaches the ticket, not only the Orders panel.
        REQUIRE(wait_for([&] { return u.ticket->status_label()->text().contains("Not transmitted"); }));
        CHECK(u.svc->order(old_ref)->state == market::OrderState::Working);
    }
}

TEST_CASE("the Orders panel offers Cancel only once the broker has identified the order", "[trading][ui]") {
    TradeUi u;
    ui::OrdersPanel p(u.ctx);
    p.resize(900, 400);
    p.show();
    p.account_combo()->setCurrentIndex(p.account_combo()->findData("demo/DEMO001"));
    demo::DemoBroker::Faults hold;
    hold.hold_dispatch = true;  // handed over, never written: no broker id yet
    u.broker->set_faults(hold);
    u.open(ui::TicketRequest::Side::Buy, 2, 9.50);
    u.submit(true);
    REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Submitting; }));
    REQUIRE(wait_for([&] { return p.model()->rowCount() == 1; }));
    p.select_row(0);
    CHECK_FALSE(p.cancel_button()->isEnabled());
    CHECK_FALSE(p.cancel_all_button()->isEnabled());
}

TEST_CASE("the ticket acknowledges the duplicate warning in its status line and lists refusals in Submit's tooltip", "[trading][ui]") {
    TradeUi u;
    SECTION("a refusal blocks Submit and its text is the tooltip, not a line on screen") {
        u.open(ui::TicketRequest::Side::Buy, 600);  // above the 500-share limit
        CHECK_FALSE(u.ticket->submit_button()->isEnabled());
        CHECK(u.ticket->submit_button()->toolTip().contains("500"));
        CHECK(u.ticket->findChild<QLabel*>("issue:limit.quantity") == nullptr);
        CHECK(u.ticket->status_text() == "✓ Trading enabled for paper account");  // refusals aren't shown in the line
        // Back under the limit: Submit is on and the tooltip no longer lists the refusal.
        u.ticket->quantity_box()->setValue(1);
        spin(20);
        CHECK(u.ticket->submit_button()->isEnabled());
        CHECK_FALSE(u.ticket->submit_button()->toolTip().contains("500"));
    }
    SECTION("the duplicate guard shows in the status line with a Send again box, even right after Order sent") {
        u.open(ui::TicketRequest::Side::Buy, 1, 9.50);  // works, doesn't fill
        u.submit(true);
        REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
        CHECK(u.ticket->quantity_box()->value() == 0);  // a sent order's quantity doesn't carry over
        u.ticket->quantity_box()->setValue(1);          // the same order entered again
        spin(20);
        auto* ack = u.ticket->ack_box("duplicate");
        REQUIRE(ack);
        CHECK(ack->text() == "Send again");
        CHECK(ack->isVisibleTo(u.ticket.get()));
        CHECK(u.ticket->status_text().contains("The same order was just sent"));
        CHECK_FALSE(u.ticket->submit_button()->isEnabled());
        CHECK(u.ticket->submit_button()->toolTip().contains("same order was just sent"));
        ack->setChecked(true);
        spin(20);
        CHECK(u.ticket->submit_button()->isEnabled());
        CHECK_FALSE(u.ticket->submit_button()->toolTip().contains("same order was just sent"));
        CHECK(u.ticket->status_text().contains("The same order was just sent"));  // still the line until a field changes
        // The outcome comes back once the warning is gone (the quantity changes: it is another order).
        u.ticket->quantity_box()->setValue(2);
        spin(20);
        CHECK(u.ticket->status_text() == "✓ Trading enabled for paper account");
    }
}

TEST_CASE("the status line says the trading state, derived from the issues", "[trading][ui]") {
    TradeUi u;
    QString opened;
    int calls = 0;
    u.ctx.open_settings = [&](const QString& page) {
        ++calls;
        opened = page;
        // What a modal Settings does meanwhile: the account is switched on, the ticket revalidates, deferred deletions run.
        u.svc->set_account_enabled("demo", "DEMO001", true);
        u.ticket->revalidate();
        spin(20);
    };
    SECTION("paper account, trading on") {
        u.open(ui::TicketRequest::Side::Buy, 1);
        CHECK(u.ticket->status_text() == "✓ Trading enabled for paper account");
        CHECK(u.ticket->badge_label()->text() == "PAPER");
    }
    SECTION("live account, trading on") {
        u.broker->set_paper_flag(market::PaperFlag::Live);
        u.svc->set_live_signed_off(true);
        REQUIRE(wait_for([&] { return u.svc->paper_of("demo", "DEMO001") == market::PaperFlag::Live; }));
        u.open(ui::TicketRequest::Side::Buy, 1);
        CHECK(u.ticket->status_text() == "Trading enabled for LIVE account");
        CHECK(u.ticket->status_label()->text().contains("LIVE"));
        CHECK(u.ticket->badge_label()->text() == "LIVE");
    }
    SECTION("not enabled: a link to Settings → Trading, opened after the click returns") {
        u.svc->set_account_enabled("demo", "DEMO001", false);
        u.open(ui::TicketRequest::Side::Buy, 1);
        CHECK(u.ticket->status_text() == "Trading not enabled for this account");
        CHECK_FALSE(u.ticket->submit_button()->isEnabled());
        CHECK(u.ticket->submit_button()->toolTip().contains("Trading is off"));
        Q_EMIT u.ticket->status_label()->linkActivated("trading");
        CHECK(calls == 0);  // not from inside the signal
        REQUIRE(wait_for([&] { return calls == 1; }));
        CHECK(opened == "trading");
        spin(20);
        CHECK(u.ticket->status_text() == "✓ Trading enabled for paper account");  // rebuilt safely while Settings was open
    }
    SECTION("a contract that can't be traded here stays on the line through field changes") {
        Instrument opt;
        opt.code = market::symbology::occ_compact({"DEMO21", QDate(2026, 12, 18), QChar('C'), 100.0});
        opt.exchange = "USOPT";
        opt.kind = InstrumentKind::Option;
        opt.expiry = QDate(2026, 12, 18);
        opt.strike = 100;
        opt.right = 'C';
        opt.multiplier = 100;
        opt.option_root = "DEMO21";
        opt.synthetic = true;
        opt.id = u.master.ensure(opt);
        ui::TicketRequest r;
        r.instrument = opt;
        r.price = 1.0;
        u.ctx.open_ticket(r);
        REQUIRE(wait_for([&] { return u.ticket->contract_resolved(); }));
        spin(20);
        CHECK(u.ticket->status_text().startsWith("This contract can't be traded here"));
        u.ticket->quantity_box()->setValue(3);
        spin(20);
        CHECK(u.ticket->status_text().startsWith("This contract can't be traded here"));
    }
}

TEST_CASE("a warning's acknowledgement survives a revalidation that changes its text", "[trading][ui]") {
    TradeUi u;
    qint64 skew = 0;
    orders::OrderService::Env env;
    env.now = [&] { return QDateTime::currentMSecsSinceEpoch() + skew; };
    env.quote = [&](const Instrument&) -> std::optional<market::MarketQuote> {
        market::MarketQuote q;
        q.bid = u.bid;
        q.ask = u.ask;
        q.last = (u.bid + u.ask) / 2;
        q.bid_time = q.ask_time = q.last_time = QDateTime::currentMSecsSinceEpoch();
        q.stream = true;
        q.provider = "test";
        return q;
    };
    env.regular_session = [](const Instrument&, Millis) { return std::optional<bool>(true); };
    u.svc->set_env(env);
    u.open(ui::TicketRequest::Side::Buy, 1, 9.50);
    u.submit(true);
    REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
    u.ticket->quantity_box()->setValue(1);  // the same order entered again (a sent order's quantity is cleared)
    spin(20);
    QPointer<QCheckBox> ack = u.ticket->ack_box("duplicate");
    REQUIRE(ack);
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());
    ack->setChecked(true);
    spin(20);
    REQUIRE(u.ticket->submit_button()->isEnabled());
    const QString before = ack->text();

    skew += 2000;  // the warning's wording may carry the order's age: it changes, the box must not be rebuilt
    u.ticket->revalidate();
    spin(20);  // deferred deletions would run here
    INFO("text before: " << before.toStdString() << ", after: " << ack->text().toStdString());
    REQUIRE(ack);
    CHECK(u.ticket->ack_box("duplicate") == ack.data());
    CHECK(ack->isChecked());
    CHECK(u.ticket->submit_button()->isEnabled());
    CHECK(u.ticket->findChildren<QCheckBox*>("ack:duplicate").size() == 1);

    skew += 5000;  // past the 5 s window: the warning goes, and so does the acknowledgement
    u.ticket->revalidate();
    spin(20);
    CHECK(u.ticket->ack_box("duplicate") == nullptr);
    CHECK(u.ticket->submit_button()->isEnabled());
}

TEST_CASE("capabilities drive the ticket: a replacing broker has no preview", "[trading][ui]") {
    demo::DemoBroker::Options o;
    o.replace_mode = true;
    TradeUi u(o);
    u.open(ui::TicketRequest::Side::Buy, 1);
    CHECK_FALSE(u.ticket->preview_button()->isVisible());
    const auto caps = u.broker->capabilities();
    // The ticket offers every type the broker takes (0014, 2026-12-24).
    CHECK(u.ticket->type_box()->count() == caps.order_types.size());
    for (const auto t : caps.order_types) CHECK(u.ticket->type_box()->findData(int(t)) >= 0);
    CHECK(u.ticket->tif_box()->count() == caps.tifs.size());
}

TEST_CASE("an account that leaves the login clears the ticket's account instead of moving to another", "[trading][ui]") {
    TradeUi u;
    allow_short_stock(*u.svc);
    // A second, LIVE, enabled account at another broker: the one a silent fallback would pick.
    demo::DemoBroker::Options lo;
    lo.id = "demolive";
    lo.account = "LIVE0042";
    lo.fill_interval_ms = 0;
    demo::DemoBroker live(u.hub, lo);
    live.set_paper_flag(market::PaperFlag::Live);
    live.start();
    u.svc->add_router(&live);
    u.svc->set_account_enabled(lo.id, lo.account, true);
    REQUIRE(wait_for([&] { return u.svc->paper_of(lo.id, lo.account) == market::PaperFlag::Live; }));

    u.open(ui::TicketRequest::Side::Sell, 7, 9.75);
    REQUIRE(u.ticket->account_box()->currentData().toString() == "demo/DEMO001");
    REQUIRE(u.ticket->account_box()->count() == 2);
    CHECK_FALSE(u.ticket->account_lost());
    CHECK(u.ticket->submit_button()->isEnabled());

    // The chosen account leaves the login (the broker disconnects).
    u.broker->stop();
    REQUIRE(wait_for([&] { return u.ticket->account_lost(); }));
    spin(20);
    CHECK(u.ticket->account_box()->currentIndex() == -1);
    CHECK(u.ticket->account_box()->count() == 1);  // only the live account is still listed, and it is not chosen
    CHECK(u.ticket->draft().request.account.isEmpty());
    CHECK(u.ticket->draft().request.broker.isEmpty());
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());
    CHECK_FALSE(u.ticket->preview_button()->isEnabled());
    // Side, quantity and price are kept; the issue list says why and what to do.
    CHECK(u.ticket->side() == market::Side::Sell);
    CHECK(u.ticket->quantity_box()->value() == Catch::Approx(7));
    CHECK(u.ticket->limit_box()->value() == Catch::Approx(9.75));
    const auto& issues = u.ticket->issues();
    REQUIRE(issues.size() == 1);
    CHECK(issues.front().level == orders::Issue::Refusal);
    CHECK(issues.front().code == "ticket.account.gone");
    CHECK(u.ticket->status_text() == "Choose an account");
    CHECK(u.ticket->submit_button()->toolTip().contains("no longer available"));
    CHECK_FALSE(u.ticket->badge_label()->isVisibleTo(u.ticket.get()));
    // Pressing Submit does nothing: no confirmation is shown.
    bool dialog = false;
    u.ticket->on_confirm_dialog = [&](ui::OrderConfirmDialog*) { dialog = true; };
    u.ticket->submit_button()->click();
    CHECK_FALSE(dialog);

    // It stays cleared when the account comes back and when other things change.
    u.broker->start();
    REQUIRE(wait_for([&] { return u.ticket->account_box()->count() == 2; }));
    spin(20);
    CHECK(u.ticket->account_box()->currentIndex() == -1);
    CHECK(u.ticket->account_lost());
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());

    // An explicit choice re-enables it.
    const int idx = u.ticket->account_box()->findData("demo/DEMO001");
    REQUIRE(idx >= 0);
    u.ticket->account_box()->setCurrentIndex(idx);
    REQUIRE(wait_for([&] { return u.ticket->contract_resolved(); }));
    spin(20);
    CHECK_FALSE(u.ticket->account_lost());
    CHECK(u.ticket->draft().request.account == "DEMO001");
    CHECK(u.ticket->submit_button()->isEnabled());
    CHECK(u.ticket->preview_button()->isEnabled());
    CHECK(u.ticket->status_text() == "✓ Trading enabled for paper account");
    live.stop();
}

TEST_CASE("the confirmation names the broker and the masked account under the PAPER or LIVE badge", "[trading][ui]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 1, 10.00);
    QString banner;
    u.ticket->on_confirm_dialog = [&](ui::OrderConfirmDialog* d) {
        if (auto* l = d->findChild<QLabel*>("confirm_banner")) banner = l->text();
        QTimer::singleShot(0, d, [d] { d->reject(); });
    };
    REQUIRE(u.ticket->submit_button()->isEnabled());
    u.ticket->submit_button()->click();
    CHECK(banner.startsWith("PAPER"));
    CHECK(banner.contains(base::mask_account("DEMO001")));
    CHECK_FALSE(banner.contains("DEMO001"));
    CHECK(banner.contains("demo"));  // the broker (its id when no registry names it)
}

TEST_CASE("the confirmation shows a limit far through the market as a caution line, and a normal limit shows none",
          "[trading][ui]") {
    TradeUi u;
    auto cautions = [&](double limit) {
        u.open(ui::TicketRequest::Side::Buy, 1, limit);
        QStringList found;
        bool shown = false;
        u.ticket->on_confirm_dialog = [&](ui::OrderConfirmDialog* d) {
            shown = true;
            for (auto* l : d->findChildren<QLabel*>("confirm_caution")) found << l->text();
            QTimer::singleShot(0, d, [d] { d->reject(); });
        };
        REQUIRE(u.ticket->submit_button()->isEnabled());
        u.ticket->submit_button()->click();
        CHECK(shown);
        return found;
    };
    CHECK(cautions(10.00).isEmpty());
    // 11.00 against the 10.05 ask is 9.5% through: a notice on the ticket (tooltip only), a caution line here.
    const auto through = cautions(11.00);
    REQUIRE(through.size() == 1);
    CHECK(through.first().contains("through the market"));
    CHECK(u.ticket->submit_button()->toolTip().contains("through the market"));
}

TEST_CASE("the Orders panel shows a stop with its price, and Modify opens the ticket on it", "[trading][ui][stop]") {
    TradeUi u;
    ui::OrdersPanel p(u.ctx);
    p.resize(900, 400);
    p.show();
    orders::Draft d;
    d.request.broker = u.broker->broker_id();
    d.request.account = demo::DemoBroker::Options{}.account;
    d.request.instrument = u.aaa;
    u.broker->resolve(d.request.instrument, [&](market::BrokerContract c) { d.request.contract = c; });
    d.request.side = market::Side::Buy;
    d.request.quantity = 2;
    d.request.type = market::OrderType::Stop;
    d.request.stop_price = 11.00;
    auto c = u.svc->confirm(d, {});
    REQUIRE(c);
    REQUIRE(u.svc->submit(*c).sent);
    REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
    REQUIRE(wait_for([&] { return p.model()->rowCount() == 1; }));
    CHECK(p.model()->cell_text(0, "Type") == "STP 11.00");
    CHECK(p.model()->cell_text(0, "Limit").isEmpty());
    p.select_row(0);
    CHECK(p.cancel_button()->isEnabled());
    REQUIRE(p.amend_button()->isEnabled());
    p.amend_selected();
    REQUIRE(u.ticket->amending());
    CHECK(u.ticket->draft().request.type == market::OrderType::Stop);
    CHECK(u.ticket->type_box()->currentText() == "Stop");
    CHECK_FALSE(u.ticket->type_box()->isEnabled());
    CHECK(u.ticket->stop_box()->value() == Catch::Approx(11.00));
    CHECK_FALSE(u.ticket->limit_field()->isEnabled());
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());  // nothing changed yet
    u.ticket->stop_box()->setValue(11.20);
    u.submit(true);
    REQUIRE(wait_for([&] { return p.model()->cell_text(0, "Type") == "STP 11.20"; }));
    CHECK(u.only_order()->request.quantity == Catch::Approx(2));
}

namespace {

void choose_type(TradeUi& u, market::OrderType t) {
    const int k = u.ticket->type_box()->findData(int(t));
    REQUIRE(k >= 0);
    u.ticket->type_box()->setCurrentIndex(k);
}

// What the confirmation says when the action button is pressed; nothing is placed.
struct Confirmed {
    QString text;
    QStringList cautions;
};
Confirmed confirm_text(TradeUi& u) {
    Confirmed out;
    u.ticket->on_confirm_dialog = [&](ui::OrderConfirmDialog* d) {
        for (auto* l : d->findChildren<QLabel*>()) out.text += l->text() + "\n";
        for (auto* l : d->findChildren<QLabel*>("confirm_caution")) out.cautions << l->text();
        QTimer::singleShot(0, d, [d] { d->reject(); });
    };
    REQUIRE(u.ticket->submit_button()->isEnabled());
    u.ticket->submit_button()->click();
    REQUIRE_FALSE(out.text.isEmpty());
    return out;
}

Instrument make_option(TradeUi& u) {
    Instrument opt;
    opt.code = market::symbology::occ_compact({"AAA", QDate(2099, 12, 18), QChar('C'), 100.0});
    opt.exchange = "USOPT";
    opt.kind = InstrumentKind::Option;
    opt.expiry = QDate(2099, 12, 18);
    opt.strike = 100;
    opt.right = 'C';
    opt.multiplier = 100;
    opt.option_root = "AAA";
    opt.synthetic = true;
    opt.id = u.master.ensure(opt);
    return opt;
}

}  // namespace

TEST_CASE("the ticket shows the price fields its order type uses", "[trading][ui][stop]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 1, 10.00);
    CHECK_FALSE(u.ticket->stop_field()->isVisible());
    const int short_height = u.ticket->height();
    choose_type(u, market::OrderType::Stop);
    CHECK(u.ticket->stop_field()->isVisible());
    CHECK(u.ticket->stop_box()->text().isEmpty());  // the owner chooses the trigger
    CHECK_FALSE(u.ticket->limit_field()->isEnabled());
    CHECK(u.ticket->height() > short_height);
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());
    CHECK(u.ticket->submit_button()->toolTip().contains("Enter a stop price above zero"));
    choose_type(u, market::OrderType::StopLimit);
    CHECK(u.ticket->stop_field()->isVisible());
    CHECK(u.ticket->limit_box()->isEnabled());
    CHECK(u.ticket->limit_box()->text().isEmpty());
    CHECK_FALSE(u.ticket->bid_button()->isEnabled());
    CHECK_FALSE(u.ticket->mid_button()->isEnabled());
    CHECK_FALSE(u.ticket->ask_button()->isEnabled());
    choose_type(u, market::OrderType::Market);
    CHECK_FALSE(u.ticket->stop_field()->isVisible());
    CHECK_FALSE(u.ticket->limit_field()->isEnabled());
    choose_type(u, market::OrderType::Limit);
    CHECK_FALSE(u.ticket->stop_field()->isVisible());
    CHECK(u.ticket->bid_button()->isEnabled());
    CHECK(u.ticket->height() == short_height);
}

TEST_CASE("changing the order type never carries a price over to another meaning", "[trading][ui][stop]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Sell, 1, 10.20);
    choose_type(u, market::OrderType::StopLimit);
    u.ticket->stop_box()->setValue(9.50);
    CHECK(u.ticket->limit_box()->value() == Catch::Approx(9.40));  // ten ticks past the stop
    auto r = u.ticket->draft().request;
    CHECK(r.type == market::OrderType::StopLimit);
    CHECK(r.stop_price == Catch::Approx(9.50));
    CHECK(r.limit_price == Catch::Approx(9.40));
    // A Limit order at 9.40 would sell at once: the limit order's own price comes back.
    choose_type(u, market::OrderType::Limit);
    r = u.ticket->draft().request;
    CHECK(r.type == market::OrderType::Limit);
    CHECK(r.limit_price == Catch::Approx(10.20));
    CHECK(std::isnan(r.stop_price));
    choose_type(u, market::OrderType::Stop);
    r = u.ticket->draft().request;
    CHECK(r.stop_price == Catch::Approx(9.50));
    CHECK(std::isnan(r.limit_price));
    choose_type(u, market::OrderType::Market);
    r = u.ticket->draft().request;
    CHECK(std::isnan(r.stop_price));
    CHECK(std::isnan(r.limit_price));
    // The next ticket starts as a limit order without a stop.
    choose_type(u, market::OrderType::StopLimit);
    u.open(ui::TicketRequest::Side::Buy, 1, 10.00);
    r = u.ticket->draft().request;
    CHECK(r.type == market::OrderType::Limit);
    CHECK(r.limit_price == Catch::Approx(10.00));
    CHECK(u.ticket->stop_box()->value() == 0);
}

TEST_CASE("a followed Bid waits while the type is Stop limit and goes on when it is Limit again", "[trading][ui][stop]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 1, 9.00);
    u.ticket->bid_button()->click();
    CHECK(u.ticket->limit_box()->value() == Catch::Approx(10.00));
    choose_type(u, market::OrderType::StopLimit);
    u.ticket->stop_box()->setValue(11.00);
    u.bid = 10.01;
    REQUIRE(wait_for([&] { return u.ticket->bid_value()->text() == "10.01"; }));
    CHECK(u.ticket->limit_box()->value() == Catch::Approx(11.10));  // the bid moved, the stop didn't
    choose_type(u, market::OrderType::Limit);
    CHECK(u.ticket->limit_box()->value() == Catch::Approx(10.01));
}

TEST_CASE("a stop-limit's limit follows its stop and side until it is changed by hand", "[trading][ui][stop]") {
    TradeUi u;
    allow_short_stock(*u.svc);
    u.s.user->set_setting("bracket_stop_limit_ticks", 5);
    u.open(ui::TicketRequest::Side::Buy, 1, 10.00);
    choose_type(u, market::OrderType::StopLimit);
    u.ticket->stop_box()->setValue(11.00);
    CHECK(u.ticket->limit_box()->value() == Catch::Approx(11.05));
    u.ticket->sell_button()->click();
    u.ticket->stop_box()->setValue(9.00);
    CHECK(u.ticket->limit_box()->value() == Catch::Approx(8.95));
    CHECK(u.ticket->submit_button()->isEnabled());
    u.ticket->limit_box()->setValue(8.50);
    u.ticket->stop_box()->setValue(9.10);
    CHECK(u.ticket->limit_box()->value() == Catch::Approx(8.50));
    // A stop too low for the ticks leaves the limit to the owner instead of a price of nothing.
    choose_type(u, market::OrderType::Stop);
    choose_type(u, market::OrderType::StopLimit);
    u.ticket->stop_box()->setValue(0.0003);  // a tick is 0.0001 below a dollar
    CHECK(u.ticket->limit_box()->text().isEmpty());
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());
}

TEST_CASE("a stop is taken as it is typed, so the action button is on for the click", "[trading][ui][stop]") {
    TradeUi u;
    allow_short_stock(*u.svc);
    u.open(ui::TicketRequest::Side::Sell, 1, 10.00);
    choose_type(u, market::OrderType::StopLimit);
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());
    auto* edit = u.ticket->stop_box()->findChild<QLineEdit*>();
    REQUIRE(edit);
    edit->setFocus();
    for (const QChar c : QLocale().toString(9.5, 'f', 2)) {
        QKeyEvent press(QEvent::KeyPress, 0, Qt::NoModifier, QString(c));
        qApp->sendEvent(edit, &press);
    }
    CHECK(u.ticket->stop_box()->value() == Catch::Approx(9.50));
    CHECK(u.ticket->limit_box()->value() == Catch::Approx(9.40));
    CHECK(u.ticket->submit_button()->isEnabled());
}

TEST_CASE("the ticket refuses a stop on the wrong side of the market and a limit on the wrong side of the stop", "[trading][ui][stop]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Sell, 1, 10.00);
    choose_type(u, market::OrderType::Stop);
    u.ticket->stop_box()->setValue(10.50);
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());
    CHECK(u.ticket->submit_button()->toolTip().contains("trigger at once"));
    u.ticket->buy_button()->click();
    CHECK(u.ticket->submit_button()->isEnabled());
    u.ticket->stop_box()->setValue(9.50);
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());
    choose_type(u, market::OrderType::StopLimit);
    u.ticket->stop_box()->setValue(10.50);
    CHECK(u.ticket->submit_button()->isEnabled());
    u.ticket->limit_box()->setValue(10.40);
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());
    CHECK(u.ticket->submit_button()->toolTip().contains("can't be below its stop"));
}

TEST_CASE("the confirmation values a stop at its stop and says what a stop can do", "[trading][ui][stop]") {
    TradeUi u;
    allow_short_stock(*u.svc);
    u.open(ui::TicketRequest::Side::Sell, 10, 10.00);
    choose_type(u, market::OrderType::Stop);
    u.ticket->stop_box()->setValue(8.00);
    CHECK(u.ticket->notional_label()->text().contains(cur(80)));
    auto c = confirm_text(u);
    CHECK(c.text.contains("Stop 8.00 · DAY"));
    CHECK(c.text.contains(cur(80)));
    CHECK_FALSE(c.text.contains(cur(100)));  // not the market's price
    REQUIRE(c.cautions.size() == 1);
    CHECK(c.cautions.first().contains("can fill below 8.00"));
    choose_type(u, market::OrderType::StopLimit);
    c = confirm_text(u);
    CHECK(c.text.contains("Stop 8.00, limit 7.90 · DAY"));
    CHECK(c.text.contains(cur(79)));
    REQUIRE(c.cautions.size() == 1);
    CHECK(c.cautions.first().contains("may not fill if the price gaps below its limit of 7.90"));
    CHECK(u.svc->orders().empty());
}

TEST_CASE("the confirmation says when no quote checked the stop", "[trading][ui][stop]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 1, 10.00);
    orders::OrderService::Env env;
    env.quote = [](const Instrument&) -> std::optional<market::MarketQuote> { return std::nullopt; };
    env.regular_session = [](const Instrument&, Millis) { return std::optional<bool>(true); };
    u.svc->set_env(env);
    choose_type(u, market::OrderType::Stop);
    u.ticket->stop_box()->setValue(11.00);
    const auto c = confirm_text(u);
    CHECK(c.cautions.join("\n").contains("No quote to check the stop price against"));
}

TEST_CASE("stop orders go from the ticket to the broker, for a stock and an option", "[trading][ui][stop]") {
    const bool option = GENERATE(false, true);
    const auto side = GENERATE(ui::TicketRequest::Side::Buy, ui::TicketRequest::Side::Sell);
    const auto type = GENERATE(market::OrderType::Stop, market::OrderType::StopLimit);
    const bool buy = side == ui::TicketRequest::Side::Buy;
    CAPTURE(option, buy, int(type));
    TradeUi u;
    allow_short_stock(*u.svc);
    if (option) {
        // 0.50 on a contract of 100: inside the default value limit.
        u.bid = 0.50;
        u.ask = 0.55;
        u.aaa = make_option(u);
    }
    u.open(side, 1);
    choose_type(u, type);
    const double stop = option ? (buy ? 0.90 : 0.30) : (buy ? 11.00 : 9.00);
    const double limit = option ? (buy ? 1.00 : 0.20) : (buy ? 11.50 : 8.50);
    u.ticket->stop_box()->setValue(stop);
    if (type == market::OrderType::StopLimit) u.ticket->limit_box()->setValue(limit);
    // An option sold with none held can leave the account short: that warning is the ticket's, acknowledged here.
    const auto issues = u.ticket->issues();
    for (const auto& i : issues)
        if (i.level == orders::Issue::Warning) {
            INFO(i.code.toStdString());
            REQUIRE(u.ticket->ack_box(i.code));
            u.ticket->ack_box(i.code)->setChecked(true);
        }
    spin(20);  // the order is checked again after the box
    INFO(u.ticket->submit_button()->toolTip().toStdString());
    u.submit(true);
    REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
    const auto& r = u.only_order()->request;
    CHECK(r.type == type);
    CHECK(r.side == (buy ? market::Side::Buy : market::Side::Sell));
    CHECK(r.stop_price == Catch::Approx(stop));
    if (type == market::OrderType::StopLimit) CHECK(r.limit_price == Catch::Approx(limit));
    else CHECK(std::isnan(r.limit_price));
}

TEST_CASE("modifying a stop-limit changes one price and leaves the other", "[trading][ui][stop]") {
    TradeUi u;
    allow_short_stock(*u.svc);
    u.open(ui::TicketRequest::Side::Sell, 3, 10.00);
    choose_type(u, market::OrderType::StopLimit);
    u.ticket->stop_box()->setValue(9.00);
    u.submit(true);
    REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
    ui::TicketRequest r;
    r.amend_ref = u.only_order()->order_ref;
    u.ctx.open_ticket(r);
    REQUIRE(u.ticket->amending());
    CHECK(u.ticket->stop_field()->isVisible());
    CHECK(u.ticket->stop_box()->value() == Catch::Approx(9.00));
    CHECK(u.ticket->limit_box()->value() == Catch::Approx(8.90));
    CHECK_FALSE(u.ticket->bid_button()->isEnabled());
    u.ticket->stop_box()->setValue(9.20);
    CHECK(u.ticket->limit_box()->value() == Catch::Approx(8.90));
    u.submit(true);
    REQUIRE(wait_for([&] { return u.only_order()->request.stop_price == Catch::Approx(9.20) && !u.only_order()->pending_amend; }));
    CHECK(u.only_order()->request.limit_price == Catch::Approx(8.90));
    u.ticket->limit_box()->setValue(8.70);
    CHECK(u.ticket->stop_box()->value() == Catch::Approx(9.20));
    u.submit(true);
    REQUIRE(wait_for([&] { return u.only_order()->request.limit_price == Catch::Approx(8.70) && !u.only_order()->pending_amend; }));
    CHECK(u.only_order()->request.stop_price == Catch::Approx(9.20));
    CHECK(u.only_order()->request.type == market::OrderType::StopLimit);
}

TEST_CASE("the stop of a stop-limit the market has reached can't be changed, its limit can", "[trading][ui][stop]") {
    TradeUi u;
    allow_short_stock(*u.svc);
    u.open(ui::TicketRequest::Side::Sell, 1, 10.00);
    choose_type(u, market::OrderType::StopLimit);
    u.ticket->stop_box()->setValue(9.00);
    u.submit(true);
    REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
    ui::TicketRequest r;
    r.amend_ref = u.only_order()->order_ref;
    u.ctx.open_ticket(r);
    // Not reached: the change is offered, with what the app can't see said in the confirmation.
    u.ticket->stop_box()->setValue(8.95);
    CHECK(confirm_text(u).cautions.join("\n").contains("already touched the old stop (9.00)"));
    // The bid gaps through the stop and the limit: it rests as a limit order at 8.90.
    u.bid = 8.80;
    u.ask = 8.85;
    u.ticket->stop_box()->setValue(8.50);
    u.ticket->limit_box()->setValue(8.40);
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());
    CHECK(u.ticket->submit_button()->toolTip().contains("has reached this order's stop"));
    u.ticket->stop_box()->setValue(9.00);
    u.ticket->limit_box()->setValue(8.85);
    CHECK(u.ticket->submit_button()->isEnabled());
    CHECK(confirm_text(u).cautions.size() == 1);  // the stop is unchanged
}

TEST_CASE("an emptied stop box holds no price", "[trading][ui][stop]") {
    TradeUi u;
    allow_short_stock(*u.svc);
    u.open(ui::TicketRequest::Side::Sell, 1, 10.00);
    choose_type(u, market::OrderType::StopLimit);
    auto* edit = u.ticket->stop_box()->findChild<QLineEdit*>();
    REQUIRE(edit);
    for (const QChar c : QLocale().toString(9.5, 'f', 2)) {
        QKeyEvent press(QEvent::KeyPress, 0, Qt::NoModifier, QString(c));
        qApp->sendEvent(edit, &press);
    }
    REQUIRE(u.ticket->submit_button()->isEnabled());
    for (int i = 0; i < 4; ++i) {
        QKeyEvent back(QEvent::KeyPress, Qt::Key_Backspace, Qt::NoModifier);
        qApp->sendEvent(edit, &back);
    }
    CHECK(edit->text().isEmpty());
    CHECK(u.ticket->stop_box()->value() == 0);
    CHECK(u.ticket->limit_box()->value() == 0);
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());
}

TEST_CASE("a finer tick rule that arrives while a price is typed keeps the text", "[trading][ui][stop]") {
    const bool tracking = GENERATE(false, true);
    ui::LadderSpinBox b;
    b.setKeyboardTracking(tracking);
    b.set_blank_at_minimum(tracking);
    auto* edit = b.findChild<QLineEdit*>();
    REQUIRE(edit);
    edit->clear();
    auto type = [&](const QString& t) {
        for (const QChar c : t) {
            QKeyEvent press(QEvent::KeyPress, 0, Qt::NoModifier, QString(c));
            qApp->sendEvent(edit, &press);
        }
    };
    type("12");
    market::TickLadder l;
    l.tiers = {{0, 0.0001}, {1, 0.01}};
    b.set_ladder(l);
    CHECK(b.decimals() == 4);
    type(QString(QLocale().decimalPoint()) + "50");
    b.interpretText();
    CHECK(b.value() == Catch::Approx(12.50));
}

TEST_CASE("an open Modify ticket takes a price changed elsewhere, and keeps the owner's own", "[trading][ui][stop]") {
    TradeUi u;
    allow_short_stock(*u.svc);
    u.open(ui::TicketRequest::Side::Sell, 2, 10.00);
    choose_type(u, market::OrderType::StopLimit);
    u.ticket->stop_box()->setValue(9.00);
    u.submit(true);
    REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
    const QString ref = u.only_order()->order_ref;
    ui::TicketRequest r;
    r.amend_ref = ref;
    u.ctx.open_ticket(r);
    u.ticket->limit_box()->setValue(8.70);  // the owner's, not sent yet
    const auto d = u.svc->amend_draft(ref, 2, 8.80, 9.30);  // as a drag on the chart
    REQUIRE(d);
    const auto c = u.svc->confirm(*d, {});
    REQUIRE(c);
    REQUIRE(u.svc->submit(*c).sent);
    REQUIRE(wait_for([&] { return u.only_order()->request.stop_price == Catch::Approx(9.30) && !u.only_order()->pending_amend; }));
    REQUIRE(wait_for([&] { return u.ticket->stop_box()->value() == Catch::Approx(9.30); }));
    CHECK(u.ticket->limit_box()->value() == Catch::Approx(8.70));
    CHECK(u.ticket->draft().request.stop_price == Catch::Approx(9.30));
}

TEST_CASE("a new ticket after a Modify of a stop-limit starts as a limit order", "[trading][ui][stop]") {
    TradeUi u;
    allow_short_stock(*u.svc);
    u.open(ui::TicketRequest::Side::Sell, 1, 10.00);
    choose_type(u, market::OrderType::StopLimit);
    u.ticket->stop_box()->setValue(9.00);
    u.submit(true);
    REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
    ui::TicketRequest r;
    r.amend_ref = u.only_order()->order_ref;
    SECTION("with the broker there") {
        u.ctx.open_ticket(r);
        u.open(ui::TicketRequest::Side::Buy, 1, 9.80);
        const auto q = u.ticket->draft().request;
        CHECK(q.type == market::OrderType::Limit);
        CHECK(q.limit_price == Catch::Approx(9.80));
        CHECK(std::isnan(q.stop_price));
        CHECK_FALSE(u.ticket->stop_field()->isVisible());
    }
    SECTION("the Modify ticket names its type while the broker is away") {
        u.broker->stop();
        spin(30);
        u.ctx.open_ticket(r);
        CHECK(u.ticket->type_box()->currentText() == "Stop limit");
        CHECK(u.ticket->stop_field()->isVisible());
        CHECK_FALSE(u.ticket->submit_button()->isEnabled());
    }
}

TEST_CASE("a live stop from the ticket needs a fresh quote", "[trading][ui][stop]") {
    TradeUi u;
    allow_short_stock(*u.svc);
    u.broker->set_paper_flag(market::PaperFlag::Live);
    u.svc->set_live_signed_off(true);
    REQUIRE(wait_for([&] { return u.svc->paper_of("demo", "DEMO001") == market::PaperFlag::Live; }));
    u.open(ui::TicketRequest::Side::Sell, 1, 10.00);
    choose_type(u, market::OrderType::Stop);
    u.ticket->stop_box()->setValue(9.00);
    CHECK(u.ticket->submit_button()->isEnabled());
    orders::OrderService::Env env;
    env.quote = [](const Instrument&) -> std::optional<market::MarketQuote> { return std::nullopt; };
    env.regular_session = [](const Instrument&, Millis) { return std::optional<bool>(true); };
    u.svc->set_env(env);
    u.ticket->revalidate();
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());
    CHECK(u.ticket->submit_button()->toolTip().contains("needs a fresh real-time quote"));
}

TEST_CASE("a bracket's stop isn't modified in the ticket", "[trading][ui][stop]") {
    TradeUi u;
    orders::TrackedOrder o;
    o.request.type = market::OrderType::Stop;
    CHECK(ui::ticket_modifies(o));
    o.request.bracket_id = "b1";
    CHECK_FALSE(ui::ticket_modifies(o));
    o.request.type = market::OrderType::StopLimit;
    CHECK_FALSE(ui::ticket_modifies(o));
    o.request.type = market::OrderType::Limit;  // its take profit is, as before
    CHECK(ui::ticket_modifies(o));

    ui::OrdersPanel p(u.ctx);
    p.resize(900, 400);
    p.show();
    orders::BracketDraft b;
    b.entry.broker = u.broker->broker_id();
    b.entry.account = demo::DemoBroker::Options{}.account;
    b.entry.instrument = u.aaa;
    u.broker->resolve(b.entry.instrument, [&](market::BrokerContract c) { b.entry.contract = c; });
    b.entry.side = market::Side::Buy;
    b.entry.quantity = 1;
    b.entry.type = market::OrderType::Limit;
    b.entry.limit_price = 9.50;
    b.target_price = 11.00;
    b.stop_price = 9.00;
    QVector<orders::Issue> issues;
    auto c = u.svc->confirm_bracket(b, {}, &issues);
    REQUIRE(c);
    REQUIRE(u.svc->submit_bracket(*c).sent);
    REQUIRE(wait_for([&] { return p.model()->rowCount() == 3; }));
    int stops = 0;
    for (int row = 0; row < 3; ++row) {
        const auto* x = p.model()->order(row);
        REQUIRE(x);
        if (!market::has_stop(x->request.type)) continue;
        ++stops;
        p.select_row(row);
        CHECK_FALSE(p.amend_button()->isEnabled());
        u.ticket->open_amend(x->order_ref);
        CHECK_FALSE(u.ticket->amending());
    }
    CHECK(stops == 1);
}

TEST_CASE("a stop stays a stop when its account leaves the login", "[trading][ui][stop]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Sell, 1, 10.00);
    choose_type(u, market::OrderType::Stop);
    u.ticket->stop_box()->setValue(9.00);
    u.broker->stop();
    REQUIRE(wait_for([&] { return u.ticket->account_lost(); }));
    CHECK(u.ticket->draft().request.type == market::OrderType::Stop);
    CHECK(u.ticket->stop_field()->isVisible());
    CHECK(u.ticket->stop_box()->value() == Catch::Approx(9.00));
}

TEST_CASE("the Orders panel lists, amends, cancels and resolves orders", "[trading][ui]") {
    TradeUi u;
    ui::OrdersPanel p(u.ctx);
    p.ask = [](const QString&, const QString&) { return true; };
    p.resize(900, 400);
    p.show();
    u.open(ui::TicketRequest::Side::Buy, 2, 9.50);
    u.submit(true);
    REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
    REQUIRE(wait_for([&] { return p.model()->rowCount() == 1; }));
    CHECK(p.model()->cell_text(0, "Symbol") == "AAA");
    CHECK(p.model()->cell_text(0, "Limit") == "9.50");
    CHECK(p.model()->cell_text(0, "Source") == "this app");
    p.select_row(0);
    CHECK(p.amend_button()->isEnabled());
    CHECK(p.amend_button()->text() == "Modify…");
    CHECK(p.cancel_button()->isEnabled());

    SECTION("amend through the ticket") {
        p.amend_selected();
        REQUIRE(u.ticket->amending());
        CHECK_FALSE(u.ticket->account_box()->isEnabled());
        u.ticket->limit_box()->setValue(9.60);
        spin(20);
        u.submit(true);
        REQUIRE(wait_for([&] { return u.only_order()->request.limit_price == Catch::Approx(9.60); }));
        REQUIRE(wait_for([&] { return p.model()->cell_text(0, "Limit") == "9.60"; }));
    }
    SECTION("cancel, and the Cancelled tab") {
        p.cancel_selected();
        REQUIRE(wait_for([&] { return u.only_order()->state == market::OrderState::Cancelled; }));
        REQUIRE(wait_for([&] { return p.model()->rowCount() == 0; }));
        p.show_tab(ui::OrdersModel::Closed);
        CHECK(p.model()->rowCount() == 1);
    }
    SECTION("cancel all in the selected account") {
        p.account_combo()->setCurrentIndex(p.account_combo()->findData("demo/DEMO001"));
        CHECK(p.cancel_all_button()->isEnabled());
        p.cancel_all();
        REQUIRE(wait_for([&] { return u.only_order()->state == market::OrderState::Cancelled; }));
    }
    SECTION("an Unknown order: banner, tab, mark resolved") {
        u.svc->set_ack_timeout_ms(50);
        demo::DemoBroker::Faults f;
        f.drop_acks = true;
        u.broker->set_faults(f);
        u.bid = 20;  // a different order: no duplicate guard
        u.ask = 20.05;
        u.open(ui::TicketRequest::Side::Buy, 1, 19.00);
        u.submit(true);
        REQUIRE(wait_for([&] { return u.svc->unknown_count() == 1; }));
        CHECK(p.banner()->isVisible());
        p.show_tab(ui::OrdersModel::Unknown);
        REQUIRE(p.model()->rowCount() == 1);
        CHECK(p.model()->tool_tip(0, "Status").contains("can't prove"));
        CHECK(p.check_button()->isVisible());
        p.select_row(0);
        CHECK(p.resolve_button()->isEnabled());
        p.mark_resolved_selected();
        REQUIRE(wait_for([&] { return u.svc->unknown_count() == 0; }));
        CHECK_FALSE(p.banner()->isVisible());
        CHECK(p.model()->rowCount() == 0);
    }
}

TEST_CASE("the ticket says that the broker rejected the order it sent, and why", "[trading][ui][sent]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 2, 9.50);
    u.submit(true);
    REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
    CHECK(u.ticket->status_text() == "Order sent. Follow it in the Orders panel.");
    market::OrderUpdate up;
    up.handle = {"demo", u.only_order()->order_ref, u.only_order()->broker_order_id};
    up.account = "DEMO001";
    up.state = market::OrderState::Rejected;
    up.message = "Synthetic reason.";
    up.source = "order_status";
    up.time = QDateTime::currentMSecsSinceEpoch();
    u.hub.publish(market::OrdersTopic{"demo"}, up);
    REQUIRE(wait_for([&] { return u.only_order()->state == market::OrderState::Rejected; }));
    CHECK(u.ticket->status_text() == "Rejected by the broker: BUY 2 AAA. Synthetic reason.");
}

TEST_CASE("Cancel all working counts and enables on the app's own orders only", "[trading][ui]") {
    TradeUi u;
    ui::OrdersPanel p(u.ctx);
    QString asked;
    p.ask = [&](const QString&, const QString& text) {
        asked = text;
        return false;  // look at the question, send nothing
    };
    p.resize(900, 400);
    p.show();
    p.account_combo()->setCurrentIndex(p.account_combo()->findData("demo/DEMO001"));

    auto outside = [&](const QString& id, double price) {
        market::OrderUpdate o;
        o.handle = {"demo", {}, id};
        o.state = market::OrderState::Working;
        o.account = "DEMO001";
        o.perm_ref = "p" + id;
        o.app_owned = false;
        o.details = market::OrderDetails{"ZZZ", market::Side::Sell, 3, market::OrderType::Limit, price, market::Tif::Day};
        u.hub.publish(market::OrdersTopic{"demo"}, o);
    };
    outside("900", 12.0);
    outside("901", 13.0);
    REQUIRE(wait_for([&] { return p.model()->rowCount() == 2; }));
    CHECK_FALSE(p.cancel_all_button()->isEnabled());  // two working orders, none the app's
    p.cancel_all();
    CHECK(asked.isEmpty());  // nothing to cancel: no question, no cancels
    CHECK(u.broker->dispatched() == 0);

    u.open(ui::TicketRequest::Side::Buy, 2, 9.50);
    u.submit(true);
    REQUIRE(wait_for([&] { return u.svc->orders().size() == 3; }));
    REQUIRE(wait_for([&] {
        const auto* o = u.svc->order(u.ticket->last_order_ref());
        return o && o->state == market::OrderState::Working;
    }));
    REQUIRE(wait_for([&] { return p.model()->rowCount() == 3; }));
    CHECK(p.cancel_all_button()->isEnabled());
    p.cancel_all();
    CHECK(asked.contains("1 working order in"));  // not "3 working orders"
    CHECK_FALSE(asked.contains("3 working"));
    CHECK(u.svc->order(u.ticket->last_order_ref())->state == market::OrderState::Working);  // declined: untouched
}

TEST_CASE("Settings → Trading switches accounts and keeps the limits", "[trading][ui]") {
    TradeUi u;
    ui::TradingPage page(u.ctx);
    auto* box = page.account_box("demo", "DEMO001");
    REQUIRE(box);
    CHECK(box->isEnabled());
    CHECK(box->isChecked());
    box->setChecked(false);
    page.max_shares()->setValue(250);
    page.save();
    CHECK_FALSE(u.svc->account_enabled("demo", "DEMO001"));
    CHECK(u.svc->limits().max_shares == 250);

    SECTION("a live account stays unavailable until live trading is signed off") {
        u.broker->set_paper_flag(market::PaperFlag::Live);
        spin(30);
        ui::TradingPage live(u.ctx);
        REQUIRE(live.account_box("demo", "DEMO001"));
        CHECK_FALSE(live.account_box("demo", "DEMO001")->isEnabled());
        u.svc->set_live_signed_off(true);
        ui::TradingPage signed_off(u.ctx);
        CHECK(signed_off.account_box("demo", "DEMO001")->isEnabled());
    }
}

TEST_CASE("Settings → Trading saves the order settings whatever the fee estimate fields hold", "[trading][ui]") {
    // A replace-mode demo router doesn't report commissions, though its registry entry does: the router wins, so its fee
    // rows show beside the order settings (the trade history's estimates, D6).
    demo::DemoBroker::Options o;
    o.replace_mode = true;
    TradeUi u(o);
    market::BrokerRegistry brokers;
    brokers.add(swa::demo::registry_entry());
    u.ctx.brokers = &brokers;
    ui::TradingPage page(u.ctx);
    REQUIRE(page.fee_per_contract("demo"));
    page.fee_per_contract("demo")->setText("abc");  // refused: stays unset
    page.fee_per_share("demo")->setText("0.005");
    auto* box = page.account_box("demo", "DEMO001");
    REQUIRE(box);
    box->setChecked(false);
    page.max_shares()->setValue(250);
    page.save();
    CHECK_FALSE(u.svc->account_enabled("demo", "DEMO001"));
    CHECK(u.svc->limits().max_shares == 250);
    CHECK(u.ctx.user->setting(trades::fee_setting_key("demo", false)).toString().isEmpty());
    CHECK(u.ctx.user->setting(trades::fee_setting_key("demo", true)).toString() == "0.005");
    // With the router's commissions reported (not replace mode), the registry entry agrees: no fee rows.
    TradeUi plain;
    plain.ctx.brokers = &brokers;
    ui::TradingPage reported(plain.ctx);
    CHECK_FALSE(reported.fee_per_contract("demo"));
}

TEST_CASE("the main window has an Orders window and an Unknown segment when trading is available", "[trading][ui]") {
    TradeUi u;
    u.ctx.open_ticket = nullptr;  // the main window provides its own
    auto win = std::make_unique<ui::MainWindow>(u.ctx);
    REQUIRE(win->orders_dock());
    REQUIRE(win->unknown_label());
    CHECK(u.ctx.open_ticket);
    CHECK_FALSE(win->unknown_label()->isVisible());
    ui::TicketRequest r;
    r.instrument = u.aaa;
    u.ctx.open_ticket(r);
    REQUIRE(win->ticket());
    CHECK(win->ticket()->isVisible());
    win->open_orders(ui::OrdersModel::Unknown);
    CHECK_FALSE(win->orders_dock()->isClosed());
    CHECK(win->orders_panel()->tabs()->currentIndex() == ui::OrdersModel::Unknown);
    win.reset();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    CHECK_FALSE(u.ctx.open_ticket);
}

TEST_CASE("Orders docked beside the option chain stays beside it after a restart and through layout presets", "[trading][ui][options]") {
    TradeUi u;
    u.ctx.open_ticket = nullptr;  // the main window provides its own
    std::unique_ptr<ui::MainWindow> win;
    auto make = [&] {  // a restart: a new main window from the saved workspace
        win.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        win = std::make_unique<ui::MainWindow>(u.ctx);
        win->resize(1600, 1000);
        win->show();
        win->restore_workspace();
        spin(80);
    };
    make();
    win->open_option_chain();
    spin(80);
    REQUIRE(win->orders_dock());
    REQUIRE_FALSE(win->chain_dock()->isFloating());
    // Orders docked by hand to the right of the chain, which sits below the charts.
    auto* orders = win->orders_dock();
    orders->dockManager()->addDockWidget(ads::RightDockWidgetArea, orders, win->chain_dock()->dockAreaWidget());
    orders->toggleView(true);
    spin(80);
    auto beside = [&](const char* when) {
        INFO(when);
        auto* chain = win->chain_dock();
        auto* o = win->orders_dock();
        REQUIRE(chain->dockAreaWidget());
        REQUIRE(o->dockAreaWidget());
        CHECK_FALSE(chain->isClosed());
        CHECK_FALSE(o->isClosed());
        auto* row = qobject_cast<QSplitter*>(chain->dockAreaWidget()->parentWidget());
        REQUIRE(row);
        CHECK(row->orientation() == Qt::Horizontal);
        CHECK(o->dockAreaWidget()->parentWidget() == row);  // beside the chain, not above or below it
        CHECK(row->indexOf(chain->dockAreaWidget()) < row->indexOf(o->dockAreaWidget()));  // on its right
        // The row is the bottom of the chart column.
        auto* column = qobject_cast<QSplitter*>(row->parentWidget());
        REQUIRE(column);
        CHECK(column->orientation() == Qt::Vertical);
        CHECK(column->indexOf(row) == column->count() - 1);
        CHECK(column->isAncestorOf(win->chart_dock(win->chart_windows()[0])));
        CHECK_FALSE(column->isAncestorOf(win->watchlist()));
    };
    beside("docked by hand");
    win->save_workspace();
    make();
    beside("after a restart");
    win->apply_layout_preset("2x2");
    spin(80);
    beside("after the 2x2 layout");
    win->save_workspace();
    make();
    beside("after the 2x2 layout and a restart");
    // Every chart closed, then a new one: the chain and Orders go below it together.
    for (auto* w : win->chart_windows()) win->chart_dock(w)->closeDockWidget();
    spin(80);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    REQUIRE(win->chart_windows().isEmpty());
    REQUIRE(win->new_chart_window());
    spin(80);
    beside("first chart after closing all");
    win.reset();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

TEST_CASE("the Orders panel's tab counts follow the orders", "[trading][ui]") {
    TradeUi u;
    ui::OrdersPanel p(u.ctx);
    p.resize(900, 400);
    p.show();
    u.open(ui::TicketRequest::Side::Buy, 2, 9.50);
    u.submit(true);
    const QString first = u.ticket->last_order_ref();
    u.bid = 20;  // a different order: no duplicate warning
    u.ask = 20.05;
    u.open(ui::TicketRequest::Side::Buy, 1, 19.00);
    u.submit(true);
    REQUIRE(wait_for([&] { return p.tabs()->tabText(ui::OrdersModel::Working) == "Working (2)"; }));
    CHECK(p.tabs()->tabText(ui::OrdersModel::Closed) == "Cancelled/Rejected");
    REQUIRE(u.svc->cancel(first).sent);
    REQUIRE(wait_for([&] { return p.tabs()->tabText(ui::OrdersModel::Working) == "Working (1)"; }));
    CHECK(p.tabs()->tabText(ui::OrdersModel::Closed) == "Cancelled/Rejected (1)");
}

TEST_CASE("the Orders panel lists an outside Unknown order without the banner or Mark resolved", "[trading][ui][outside]") {
    TradeUi u;
    ui::OrdersPanel p(u.ctx);
    p.resize(900, 400);
    p.show();
    market::OrderUpdate o;  // an order entered in TWS that TWS isn't working (Inactive)
    o.handle = {"demo", {}, "902"};
    o.state = market::OrderState::Unknown;
    o.broker_status = "Inactive";
    o.account = "DEMO001";
    o.perm_ref = "p902";
    o.app_owned = false;
    o.details = market::OrderDetails{"DEMO1", market::Side::Buy, 3, market::OrderType::Limit, 8.0, market::Tif::Day};
    u.hub.publish(market::OrdersTopic{"demo"}, o);
    REQUIRE(wait_for([&] { return u.svc->order("ext:demo:p902") != nullptr; }));
    p.show_tab(ui::OrdersModel::Unknown);
    REQUIRE(wait_for([&] { return p.model()->rowCount() == 1; }));
    CHECK(p.model()->cell_text(0, "Source") == "outside the app");
    CHECK_FALSE(p.banner()->isVisible());
    p.select_row(0);
    CHECK_FALSE(p.resolve_button()->isEnabled());
}

// ---------------------------------------------------------------- the redesigned ticket (decision 0014)
TEST_CASE("the side is a Buy/Sell segmented control and the action button is named and coloured by side", "[trading][ui]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 1);
    CHECK(u.ticket->buy_button()->isChecked());
    CHECK(u.ticket->submit_button()->text() == "Buy…");
    CHECK((u.ticket->submit_button()->styleSheet().contains("#1fa457", Qt::CaseInsensitive) ||
           u.ticket->submit_button()->styleSheet().contains("#1e8e3e", Qt::CaseInsensitive)));
    u.ticket->sell_button()->click();
    CHECK(u.ticket->side() == market::Side::Sell);
    CHECK_FALSE(u.ticket->buy_button()->isChecked());  // exclusive
    CHECK(u.ticket->submit_button()->text() == "Sell…");
    CHECK((u.ticket->submit_button()->styleSheet().contains("#d6453f", Qt::CaseInsensitive) ||
           u.ticket->submit_button()->styleSheet().contains("#c5221f", Qt::CaseInsensitive)));
    CHECK(u.ticket->draft().request.side == market::Side::Sell);
    CHECK(u.ticket->position_button()->text().contains("opens"));
    CHECK(u.ticket->position_button()->text().startsWith("Pos: 0"));
}

TEST_CASE("the limit field and its Bid/Mid/Ask buttons are disabled for a Market order, and its arrows step", "[trading][ui]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 1, 10.00);
    REQUIRE(u.ticket->type_box()->findData(int(market::OrderType::Market)) >= 0);
    CHECK(u.ticket->limit_box()->isEnabled());
    CHECK(u.ticket->bid_button()->isEnabled());
    auto arrow = [&](bool up) {
        const auto tbs = u.ticket->limit_field()->findChildren<QToolButton*>("arrow");
        REQUIRE(tbs.size() == 2);
        return up ? tbs[0] : tbs[1];
    };
    arrow(true)->click();
    CHECK(u.ticket->limit_box()->value() == Catch::Approx(10.01));
    arrow(false)->click();
    CHECK(u.ticket->limit_box()->value() == Catch::Approx(10.00));
    u.ticket->bid_button()->click();
    CHECK(u.ticket->limit_box()->value() == Catch::Approx(10.00));
    u.ticket->ask_button()->click();
    CHECK(u.ticket->limit_box()->value() == Catch::Approx(10.05));
    u.ticket->type_box()->setCurrentIndex(u.ticket->type_box()->findData(int(market::OrderType::Market)));
    CHECK_FALSE(u.ticket->limit_field()->isEnabled());
    CHECK_FALSE(u.ticket->limit_box()->isEnabled());
    CHECK_FALSE(u.ticket->bid_button()->isEnabled());
    CHECK_FALSE(u.ticket->mid_button()->isEnabled());
    CHECK_FALSE(u.ticket->ask_button()->isEnabled());
    CHECK(u.ticket->draft().request.type == market::OrderType::Market);
}

TEST_CASE("the quantity buttons come from Settings, one set for shares and one for options", "[trading][ui]") {
    TradeUi u;
    auto texts = [&] {
        QStringList t;
        for (auto* b : u.ticket->qty_buttons()) t << b->text();
        return t.join(",");
    };
    u.open(ui::TicketRequest::Side::Buy, 1);
    CHECK(texts() == "1,5,10,100");  // the defaults for shares
    u.ticket->qty_buttons()[3]->click();
    CHECK(u.ticket->quantity_box()->value() == Catch::Approx(100));
    u.s.user->set_setting("trading_qty_buttons_shares", "2, 4, 6, 8");
    u.open(ui::TicketRequest::Side::Buy, 1);
    CHECK(texts() == "2,4,6,8");
    // An open ticket follows a saved setting: on reload (the main window calls it after Settings), and when shown again.
    u.s.user->set_setting("trading_qty_buttons_shares", "3, 4, 5, 6");
    u.ticket->reload_settings();
    CHECK(texts() == "3,4,5,6");
    u.s.user->set_setting("trading_qty_buttons_shares", "2, 4, 6, 8");
    u.ticket->hide();
    u.ticket->show();
    CHECK(texts() == "2,4,6,8");
    // A value above the limits only sets the quantity; the check still refuses it.
    u.s.user->set_setting("trading_qty_buttons_shares", "1, 5, 10, 1000");
    u.open(ui::TicketRequest::Side::Buy, 1);
    u.ticket->qty_buttons()[3]->click();
    CHECK(u.ticket->quantity_box()->value() == Catch::Approx(1000));
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());

    Instrument opt;
    opt.code = market::symbology::occ_compact({"AAA", QDate(2026, 12, 18), QChar('C'), 100.0});
    opt.exchange = "USOPT";
    opt.kind = InstrumentKind::Option;
    opt.expiry = QDate(2026, 12, 18);
    opt.strike = 100;
    opt.right = 'C';
    opt.multiplier = 100;
    opt.option_root = "AAA";
    opt.synthetic = true;
    opt.id = u.master.ensure(opt);
    ui::TicketRequest r;
    r.instrument = opt;
    r.price = 1.0;
    u.ctx.open_ticket(r);
    CHECK(texts() == "1,2,5,10");  // the defaults for options
    u.s.user->set_setting("trading_qty_buttons_options", "3, 6, 9, 12");
    u.ctx.open_ticket(r);
    CHECK(texts() == "3,6,9,12");
    u.s.user->set_setting("trading_qty_buttons_options", "nonsense");  // an invalid stored value falls back to the defaults
    u.ctx.open_ticket(r);
    CHECK(texts() == "1,2,5,10");
}

TEST_CASE("the ticket refuses a short stock sale until the setting allows it", "[trading][ui][short]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Sell, 1, 11.00);
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());
    allow_short_stock(*u.svc);
    u.ticket->limit_box()->setValue(11.01);  // checked again, as a new quote or any change does
    CHECK(u.ticket->submit_button()->isEnabled());
    u.submit(true);
    REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
}

TEST_CASE("Settings → Trading shows and saves whether short stock orders are allowed", "[trading][ui][short]") {
    TradeUi u;
    for (const bool on : {true, false}) {
        ui::TradingPage page(u.ctx);
        page.allow_short_stock()->setChecked(on);
        page.save();
        CHECK(u.svc->limits().allow_short_stock == on);
        CHECK(store::get_setting(*u.ctx.user, store::keys::trading_allow_short_stock) == on);
        ui::TradingPage again(u.ctx);
        CHECK(again.allow_short_stock()->isChecked() == on);
        again.save();  // saved with nothing changed: kept
        CHECK(u.svc->limits().allow_short_stock == on);
    }
}

TEST_CASE("Settings → Trading stores the quantity buttons and keeps the old values when the input is invalid", "[trading][ui]") {
    TradeUi u;
    ui::TradingPage page(u.ctx);
    CHECK(page.qty_buttons_shares()->text() == "1, 5, 10, 100");
    CHECK(page.qty_buttons_options()->text() == "1, 2, 5, 10");
    page.qty_buttons_shares()->setText("2 4 6 8");
    page.qty_buttons_options()->setText("1, 2, 3");  // three: refused
    page.save();
    CHECK(u.s.user->setting("trading_qty_buttons_shares", "").toString() == "2, 4, 6, 8");
    CHECK(page.qty_buttons_shares()->text() == "2, 4, 6, 8");
    CHECK(page.qty_buttons_options()->text() == "1, 2, 5, 10");  // back to what was stored (the default)
    page.qty_buttons_shares()->setText("1, 0, 5, 10");  // zero: refused
    page.save();
    CHECK(page.qty_buttons_shares()->text() == "2, 4, 6, 8");
    CHECK(ui::parse_qty_buttons("1,2,3,4,5").isEmpty());
    CHECK(ui::parse_qty_buttons("1, 2.5, 3, 4").isEmpty());
    CHECK(ui::parse_qty_buttons("-1, 2, 3, 4").isEmpty());
    CHECK(ui::parse_qty_buttons("7;8;9;10") == QVector<int>{7, 8, 9, 10});
}

TEST_CASE("the notional card shows the estimate and the limit, and Preview fills only its second line", "[trading][ui]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 3, 10.00);
    CHECK(u.ticket->notional_label()->text() == "Est. Notional: " + cur(30.0));
    CHECK(u.ticket->max_notional_label()->text() == "Max Allowed: " + cur0(10000));
    const int h = u.ticket->preview_label()->height();
    CHECK(u.ticket->preview_label()->text().isEmpty());
    u.ticket->quantity_box()->setValue(5);
    CHECK(u.ticket->notional_label()->text() == "Est. Notional: " + cur(50.0));
    u.ticket->preview_button()->click();
    REQUIRE(wait_for([&] { return !u.ticket->preview_label()->text().startsWith("Asking"); }));
    CHECK(u.ticket->preview_label()->text().contains("Commission"));
    CHECK(u.ticket->preview_label()->height() == h);  // the card does not change height
    // A changed field makes the preview's figures old: they are cleared (and an answer still on its way is dropped).
    u.ticket->quantity_box()->setValue(6);
    CHECK(u.ticket->preview_label()->text().isEmpty());
    u.ticket->preview_button()->click();
    REQUIRE(wait_for([&] { return u.ticket->preview_label()->text().contains("Commission"); }));
    u.ticket->quantity_box()->setValue(7);
    spin(100);
    CHECK(u.ticket->preview_label()->text().isEmpty());
    // A Market order is estimated from the quote.
    u.ticket->type_box()->setCurrentIndex(u.ticket->type_box()->findData(int(market::OrderType::Market)));
    CHECK(u.ticket->notional_label()->text() == "Est. Notional: " + cur(70.35));
}

TEST_CASE("the header shows the last price and only its age, and marks an old quote", "[trading][ui]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 1);
    CHECK(u.ticket->contract_label()->text() == "AAA");
    CHECK(u.ticket->price_label()->text() == "10.025");  // the test quote's last: (bid + ask) / 2
    CHECK(u.ticket->age_label()->text().startsWith("Last · "));
    CHECK(u.ticket->bid_value()->text() == "10.00");
    CHECK(u.ticket->mid_value()->text() == "10.025");
    CHECK(u.ticket->ask_value()->text() == "10.05");
    CHECK(u.ticket->quote_label()->text().contains("test"));
    CHECK(u.ticket->price_label()->toolTip().isEmpty());
    // The same quote 50 hours old: past the service's display freshness.
    orders::OrderService::Env env;
    env.quote = [&](const Instrument&) -> std::optional<market::MarketQuote> {
        market::MarketQuote q;
        q.bid = u.bid;
        q.ask = u.ask;
        q.last = 10.03;
        q.bid_time = q.ask_time = q.last_time = QDateTime::currentMSecsSinceEpoch() - 50LL * 3600 * 1000;
        q.provider = "demo";
        return q;
    };
    env.regular_session = [](const Instrument&, Millis) { return std::optional<bool>(true); };
    u.svc->set_env(env);
    u.ticket->revalidate();
    REQUIRE(wait_for([&] { return u.ticket->age_label()->text() == "Last · 50 h"; }, 3000));  // the ticket's own timer refreshes it
    CHECK(u.ticket->price_label()->toolTip() == "Quote is 50 h old (snapshot), not live");
    CHECK(u.ticket->quote_label()->text() == "demo · snapshot");
}

TEST_CASE("an option's name keeps its strike and C/P in the header: it shrinks, then wraps, and is never cut", "[trading][ui]") {
    TradeUi u;
    Instrument opt;
    opt.code = market::symbology::occ_compact({"GOOGL", QDate(2026, 12, 18), QChar('P'), 1234.5});
    opt.exchange = "USOPT";
    opt.kind = InstrumentKind::Option;
    opt.expiry = QDate(2026, 12, 18);
    opt.strike = 1234.5;
    opt.right = 'P';
    opt.multiplier = 100;
    opt.option_root = "GOOGL";
    opt.synthetic = true;
    opt.id = u.master.ensure(opt);
    ui::TicketRequest r;
    r.instrument = opt;
    r.price = 1.0;
    u.ctx.open_ticket(r);
    auto* fl = static_cast<ui::FitLabel*>(u.ticket->contract_label());
    const QString name = opt.display_name();
    CHECK(fl->text() == name);
    CHECK(name.contains("1234.5"));
    CHECK(name.endsWith("P"));
    const qreal base = u.ticket->font().pointSizeF();
    for (int w : {420, 300, 200, 120}) {
        const QFont f = fl->fitted_font(w);
        INFO("width " << w);
        CHECK(f.pointSizeF() >= base - 0.01);  // never below the widget's base size
        // Everything is drawn: the lines at this width need no more height than the label asks for.
        CHECK(fl->heightForWidth(w) >= QFontMetrics(f).height() * fl->line_count(w));
    }
    CHECK(fl->line_count(420) == 1);
    CHECK(fl->line_count(120) > 1);  // too narrow even at the base size: it wraps instead of cutting
    CHECK(fl->fitted_font(120).pointSizeF() == Catch::Approx(base));
    // The ticket stays as wide as it was while the name changes.
    u.ticket->show();
    const int w = u.ticket->width();
    spin(30);
    CHECK(u.ticket->width() == w);
}

TEST_CASE("the position pill fits its longest wording", "[trading][ui]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Sell, 5);
    const QFontMetrics fm(u.ticket->position_button()->font());
    CHECK(u.ticket->position_button()->minimumWidth() >= fm.horizontalAdvance("(closes and reverses)"));
}

TEST_CASE("Submit's tooltip on a disabled button is delivered as a tooltip event", "[trading][ui]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 600);  // above the 500-share limit: Submit is disabled
    REQUIRE_FALSE(u.ticket->submit_button()->isEnabled());
    const QString tip = u.ticket->submit_button()->toolTip();
    REQUIRE(tip.contains("500"));
    // QWidget::event answers a QEvent::ToolTip with the widget's tooltip whether or not it is enabled.
    QHelpEvent he(QEvent::ToolTip, QPoint(5, 5), u.ticket->submit_button()->mapToGlobal(QPoint(5, 5)));
    QApplication::sendEvent(u.ticket->submit_button(), &he);
    CHECK(QToolTip::isVisible());
    CHECK(QToolTip::text() == tip);
    QToolTip::hideText();
}

TEST_CASE("an amend is the Modify ticket", "[trading][ui]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 4, 9.50);
    u.submit(true);
    REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
    const QString ref = u.only_order()->order_ref;
    ui::TicketRequest r;
    r.amend_ref = ref;
    u.ctx.open_ticket(r);
    REQUIRE(u.ticket->amending());
    CHECK(u.ticket->windowTitle() == "Modify order");
    CHECK(u.ticket->submit_button()->text() == "Modify…");
    CHECK_FALSE(u.ticket->account_box()->isEnabled());
    CHECK_FALSE(u.ticket->buy_button()->isEnabled());
    CHECK_FALSE(u.ticket->sell_button()->isEnabled());
    CHECK_FALSE(u.ticket->type_box()->isEnabled());
    CHECK_FALSE(u.ticket->tif_box()->isEnabled());
    CHECK_FALSE(u.ticket->preview_button()->isVisible());
    CHECK(u.ticket->quantity_box()->value() == Catch::Approx(4));
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());  // nothing changed yet
    CHECK(u.ticket->submit_button()->toolTip().contains("Nothing to change"));
    u.ticket->limit_box()->setValue(9.60);
    spin(20);
    QString title, place, banner;
    u.ticket->on_confirm_dialog = [&](ui::OrderConfirmDialog* d) {
        title = d->windowTitle();
        place = d->place_button()->text();
        QTimer::singleShot(0, d, [d] { d->reject(); });
    };
    REQUIRE(u.ticket->submit_button()->isEnabled());
    u.ticket->submit_button()->click();
    CHECK(title == "Confirm the modification");
    CHECK(place == "Modify order");
    // A new order's dialog says Place order.
    u.open(ui::TicketRequest::Side::Buy, 1, 10.00);
    CHECK(u.ticket->windowTitle() == "Order ticket");
    u.ticket->submit_button()->click();
    CHECK(title == "Confirm the order");
    CHECK(place == "Place order");
}

TEST_CASE("the ticket's stylesheet follows the palette: dark and light both build", "[trading][ui]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 1);
    const QPalette original = qApp->palette();
    QPalette light;
    light.setColor(QPalette::Window, QColor(240, 240, 240));
    light.setColor(QPalette::WindowText, Qt::black);
    light.setColor(QPalette::Base, Qt::white);
    light.setColor(QPalette::Button, QColor(225, 225, 225));
    qApp->setPalette(light);
    spin(20);
    const QString light_css = u.ticket->styleSheet();
    QPalette dark;
    dark.setColor(QPalette::Window, QColor(30, 34, 45));
    dark.setColor(QPalette::WindowText, QColor(209, 212, 220));
    dark.setColor(QPalette::Base, QColor(24, 27, 36));
    dark.setColor(QPalette::Button, QColor(42, 46, 57));
    qApp->setPalette(dark);
    spin(20);
    CHECK(u.ticket->styleSheet() != light_css);
    qApp->setPalette(original);
}

// Hidden: writes the review screenshots (run: swa_tests "[.screens]").
TEST_CASE("ticket screenshots for review", "[.screens]") {
    const QString dir = qEnvironmentVariable("SWA_SCREEN_DIR");
    if (dir.isEmpty()) {
        WARN("SWA_SCREEN_DIR is not set: no screenshots written");
        return;
    }
    const QPalette original = qApp->palette();
    auto dark = [] {
        QPalette p;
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
        p.setColor(QPalette::Disabled, QPalette::Text, QColor(100, 100, 110));
        p.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(100, 100, 110));
        return p;
    };
    auto shot = [&](QWidget* w, const QString& name) {
        spin(60);
        w->grab().save(dir + "/" + name);
    };
    {
        TradeUi u;
        qApp->setPalette(dark());
        u.ticket->setPalette(dark());
        u.open(ui::TicketRequest::Side::Buy, 1, 10.03);
        shot(u.ticket.get(), "ticket-dark-paper-buy.png");
        u.ticket->preview_button()->click();
        spin(50);
        shot(u.ticket.get(), "ticket-dark-preview.png");
        // dark, refusal
        u.ticket->quantity_box()->setValue(600);
        shot(u.ticket.get(), "ticket-dark-refusal.png");
        u.ticket->quantity_box()->setValue(1);
        // dark, duplicate warning
        u.open(ui::TicketRequest::Side::Buy, 1, 9.50);
        u.submit(true);
        REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
        shot(u.ticket.get(), "ticket-dark-sent.png");
        u.ticket->quantity_box()->setValue(2);
        u.ticket->quantity_box()->setValue(1);
        shot(u.ticket.get(), "ticket-dark-duplicate.png");
        // dark, amend
        ui::TicketRequest r;
        r.amend_ref = u.only_order()->order_ref;
        u.ctx.open_ticket(r);
        u.ticket->limit_box()->setValue(9.60);
        shot(u.ticket.get(), "ticket-dark-amend.png");
        // the stop types: new, and the confirmation
        u.open(ui::TicketRequest::Side::Sell, 1, 10.03);
        choose_type(u, market::OrderType::Market);
        shot(u.ticket.get(), "ticket-dark-market.png");
        choose_type(u, market::OrderType::Stop);
        shot(u.ticket.get(), "ticket-dark-stop-empty.png");
        choose_type(u, market::OrderType::StopLimit);
        u.ticket->stop_box()->setValue(9.50);
        shot(u.ticket.get(), "ticket-dark-stop-limit.png");
        u.ticket->on_confirm_dialog = [&](ui::OrderConfirmDialog* d) {
            spin(60);
            d->grab().save(dir + "/ticket-confirm-stop-limit.png");
            QTimer::singleShot(0, d, [d] { d->reject(); });
        };
        u.ticket->submit_button()->click();
        choose_type(u, market::OrderType::Limit);
        shot(u.ticket.get(), "ticket-dark-stop-back-to-limit.png");
        // the confirmation (paper buy)
        u.open(ui::TicketRequest::Side::Buy, 2, 10.03);
        u.ticket->on_confirm_dialog = [&](ui::OrderConfirmDialog* d) {
            spin(60);
            d->grab().save(dir + "/ticket-confirm-paper-buy.png");
            QTimer::singleShot(0, d, [d] { d->reject(); });
        };
        u.ticket->submit_button()->click();
    }
    {
        TradeUi u;
        u.broker->set_paper_flag(market::PaperFlag::Live);
        u.svc->set_live_signed_off(true);
        REQUIRE(wait_for([&] { return u.svc->paper_of("demo", "DEMO001") == market::PaperFlag::Live; }));
        qApp->setPalette(dark());
        u.ticket->setPalette(dark());
        u.open(ui::TicketRequest::Side::Sell, 2, 10.00);
        shot(u.ticket.get(), "ticket-dark-live-sell.png");
        u.ticket->on_confirm_dialog = [&](ui::OrderConfirmDialog* d) {
            spin(60);
            d->grab().save(dir + "/ticket-confirm-live-sell.png");
            QTimer::singleShot(0, d, [d] { d->reject(); });
        };
        u.ticket->submit_button()->click();
    }
    {
        TradeUi u;
        qApp->setPalette(qApp->style()->standardPalette());
        u.ticket->setPalette(qApp->style()->standardPalette());
        u.open(ui::TicketRequest::Side::Buy, 1, 10.03);
        shot(u.ticket.get(), "ticket-light-paper-buy.png");
    }
    qApp->setPalette(original);
}

TEST_CASE("a live bid/ask with only an old last trade is a live quote; the tooltip names the trade's age", "[trading][ui]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 1);
    orders::OrderService::Env env;
    env.quote = [&](const Instrument&) -> std::optional<market::MarketQuote> {
        market::MarketQuote q;
        q.bid = u.bid;
        q.ask = u.ask;
        q.last = 10.03;
        q.bid_time = q.ask_time = QDateTime::currentMSecsSinceEpoch();
        q.last_time = QDateTime::currentMSecsSinceEpoch() - 18LL * 3600 * 1000;
        q.stream = true;
        q.provider = "test";
        return q;
    };
    env.regular_session = [](const Instrument&, Millis) { return std::optional<bool>(true); };
    u.svc->set_env(env);
    REQUIRE(wait_for([&] { return u.ticket->age_label()->text() == "Last · 18 h"; }));
    CHECK(u.ticket->price_label()->toolTip() == "Last trade was 18 h ago");
    CHECK_FALSE(u.ticket->price_label()->toolTip().contains("not live"));
}

TEST_CASE("every other refusal shows its own text in the status line; only a switched-off account links to Settings", "[trading][ui]") {
    TradeUi u;
    u.broker->set_paper_flag(market::PaperFlag::Live);  // live, and the owner has not signed off
    REQUIRE(wait_for([&] { return u.svc->paper_of("demo", "DEMO001") == market::PaperFlag::Live; }));
    u.open(ui::TicketRequest::Side::Buy, 1);
    CHECK(u.ticket->status_text().startsWith("Live trading is not available yet"));
    CHECK_FALSE(u.ticket->status_text().contains("Trading not enabled"));
    CHECK_FALSE(u.ticket->status_label()->text().contains("href"));
}

TEST_CASE("an instrument the symbol list doesn't know gets its own text, not 'No broker can trade'", "[trading][ui]") {
    TradeUi u;
    ui::TicketRequest r;
    r.instrument = Instrument{};  // id 0
    u.ctx.open_ticket(r);
    spin(30);
    CHECK(u.ticket->status_text().startsWith("This instrument isn't in the symbol list"));
    CHECK_FALSE(u.ticket->status_text().contains("No broker"));
}

TEST_CASE("the limit box shows the precision of the tier at its price and never hides the value", "[trading][ui]") {
    ui::LadderSpinBox b;
    market::TickLadder l;
    l.tiers = {{0, 0.0001}, {1, 0.01}};
    b.set_ladder(l);
    CHECK(b.decimals() == 4);  // so a sub-cent price can still be typed
    b.setValue(10.0);
    CHECK(b.text() == QLocale().toString(10.0, 'f', 2));
    b.setValue(10.03);
    CHECK(b.text() == QLocale().toString(10.03, 'f', 2));
    b.setValue(10.035);  // between ticks: digits are added, not rounded away
    CHECK(b.text() == QLocale().toString(10.035, 'f', 3));
    b.setValue(0.5);
    CHECK(b.text() == QLocale().toString(0.5, 'f', 4));
    b.setValue(0.1234);
    CHECK(b.text() == QLocale().toString(0.1234, 'f', 4));
    market::TickLadder five;
    five.tiers = {{0, 0.01}, {3, 0.05}};
    b.set_ladder(five);
    b.setValue(3.05);
    CHECK(b.text() == QLocale().toString(3.05, 'f', 2));
}

// ---------------------------------------------------------------- the account a ticket acts for (safety review)
// Types into a spin box as the owner does, without committing (no Enter, no focus change).
static void type_into(QAbstractSpinBox* box, const QString& text) {
    auto* le = box->findChild<QLineEdit*>();
    REQUIRE(le);
    box->setFocus();
    le->selectAll();
    for (QChar ch : text) {
        QKeyEvent press(QEvent::KeyPress, Qt::Key_unknown, Qt::NoModifier, QString(ch));
        QApplication::sendEvent(box, &press);
        QKeyEvent rel(QEvent::KeyRelease, Qt::Key_unknown, Qt::NoModifier, QString(ch));
        QApplication::sendEvent(box, &rel);
    }
}

TEST_CASE("a quantity being typed survives a broker's status publish, in a new and in a Modify ticket", "[trading][ui]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 4, 9.50);
    u.submit(true);
    REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
    const QString ref = u.only_order()->order_ref;
    for (bool modify : {false, true}) {
        CAPTURE(modify);
        if (modify) {
            ui::TicketRequest r;
            r.amend_ref = ref;
            u.ctx.open_ticket(r);
            REQUIRE(u.ticket->amending());
        } else {
            u.open(ui::TicketRequest::Side::Buy, 4, 9.40);
        }
        spin(50);
        auto* q = u.ticket->quantity_box();
        type_into(q, "250");
        REQUIRE(q->findChild<QLineEdit*>()->text() == "250");
        u.broker->set_paper_flag(market::PaperFlag::Paper);  // the broker republishes its status (IB: line usage changed)
        spin(100);
        CHECK(q->findChild<QLineEdit*>()->text() == "250");  // the keystrokes are kept, not reset to the stored value
    }
}

TEST_CASE("the arrows step from the price or quantity being typed, not from the one before it", "[trading][ui]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 4, 9.50);
    u.submit(true);
    REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
    ui::TicketRequest r;
    r.amend_ref = u.only_order()->order_ref;
    u.ctx.open_ticket(r);
    REQUIRE(u.ticket->amending());
    spin(50);
    auto* limit = u.ticket->limit_box();
    auto* text = limit->findChild<QLineEdit*>();
    const auto arrows = u.ticket->limit_field()->findChildren<QToolButton*>("arrow");
    REQUIRE(arrows.size() == 2);
    // The arrow buttons take no focus, so the typed text is still uncommitted when one is pressed.
    type_into(limit, "9.40");
    REQUIRE(text->text() == "9.40");
    arrows[0]->click();
    CHECK(limit->value() == Catch::Approx(9.41));
    CHECK(text->text() == "9.41");
    type_into(limit, "9.30");
    arrows[1]->click();
    CHECK(limit->value() == Catch::Approx(9.29));
    CHECK(text->text() == "9.29");
    // A step that lands on the value held before the typing still replaces the text.
    type_into(limit, "9.30");
    arrows[1]->click();
    CHECK(limit->value() == Catch::Approx(9.29));
    CHECK(text->text() == "9.29");
    // The Up and Down keys do the same.
    type_into(limit, "9.20");
    QKeyEvent up(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier);
    QApplication::sendEvent(limit, &up);
    CHECK(limit->value() == Catch::Approx(9.21));
    CHECK(u.ticket->draft().request.limit_price == Catch::Approx(9.21));  // what Modify would send
    auto* q = u.ticket->quantity_box();
    type_into(q, "250");
    const auto q_arrows = q->parentWidget()->findChildren<QToolButton*>("arrow");
    REQUIRE(q_arrows.size() == 2);
    q_arrows[0]->click();
    CHECK(q->value() == Catch::Approx(251));
    // From an empty price (0) a typed one can be stepped down too.
    u.open(ui::TicketRequest::Side::Buy, 1);
    limit->setValue(0);
    CHECK_FALSE(arrows[1]->isEnabled());
    type_into(limit, "9.40");
    CHECK(arrows[1]->isEnabled());
    arrows[1]->click();
    CHECK(limit->value() == Catch::Approx(9.39));
}

TEST_CASE("Modify turns on as a price or quantity is typed, and an emptied box holds nothing", "[trading][ui]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 4, 9.50);
    u.submit(true);
    REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
    ui::TicketRequest r;
    r.amend_ref = u.only_order()->order_ref;
    auto backspace = [](QAbstractSpinBox* box, int n) {
        box->setFocus();
        box->findChild<QLineEdit*>()->end(false);
        for (int i = 0; i < n; ++i) {
            QKeyEvent press(QEvent::KeyPress, Qt::Key_Backspace, Qt::NoModifier);
            QApplication::sendEvent(box, &press);
        }
    };
    auto* limit = u.ticket->limit_box();
    auto* qty = u.ticket->quantity_box();
    u.ctx.open_ticket(r);
    REQUIRE(u.ticket->amending());
    spin(50);
    REQUIRE_FALSE(u.ticket->submit_button()->isEnabled());
    // Nothing but typing: a button that is off can't take the focus that would commit the text.
    type_into(limit, "9.40");
    CHECK(limit->findChild<QLineEdit*>()->text() == "9.40");
    CHECK(u.ticket->draft().request.limit_price == Catch::Approx(9.40));
    CHECK(u.ticket->submit_button()->isEnabled());
    type_into(limit, "9.50");  // the order's own price again
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());
    // Deleted key by key, the box doesn't keep the 9 that was left last.
    backspace(limit, 4);
    CHECK(limit->findChild<QLineEdit*>()->text().isEmpty());
    CHECK(limit->value() == 0);
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());
    CHECK_FALSE(u.ticket->limit_field()->findChildren<QToolButton*>("arrow")[0]->isEnabled());  // no step from nothing
    type_into(limit, "9.50");
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());
    type_into(qty, "3");
    CHECK(u.ticket->submit_button()->isEnabled());
    CHECK(u.ticket->draft().request.quantity == Catch::Approx(3));
    backspace(qty, 1);
    CHECK(qty->value() == 0);
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());
    // The 0 left in the box is replaced by what is typed next.
    QKeyEvent five(QEvent::KeyPress, Qt::Key_5, Qt::NoModifier, "5");
    QApplication::sendEvent(qty, &five);
    CHECK(qty->findChild<QLineEdit*>()->text() == "5");
    CHECK(u.ticket->draft().request.quantity == Catch::Approx(5));
}

TEST_CASE("a Modify ticket keeps the order's own LIVE account while its broker is away and a paper broker is connected", "[trading][ui]") {
    TradeUi u;  // demo / DEMO001
    u.broker->set_paper_flag(market::PaperFlag::Live);
    u.svc->set_live_signed_off(true);
    REQUIRE(wait_for([&] { return u.svc->paper_of("demo", "DEMO001") == market::PaperFlag::Live; }));
    demo::DemoBroker::Options po;
    po.id = "demo2";
    po.account = "PAPER77";
    po.fill_interval_ms = 0;
    demo::DemoBroker paper(u.hub, po);
    paper.set_quote_fn([&](const Instrument&) -> std::optional<std::pair<double, double>> { return std::pair{u.bid, u.ask}; });
    paper.start();
    u.svc->add_router(&paper);
    u.svc->set_account_enabled(po.id, po.account, true);
    REQUIRE(wait_for([&] { return u.svc->paper_of("demo2", "PAPER77") == market::PaperFlag::Paper; }));

    ui::TicketRequest r0;
    r0.instrument = u.aaa;
    r0.side = ui::TicketRequest::Side::Buy;
    r0.quantity = 4;
    r0.price = 9.50;
    r0.broker = "demo";
    r0.account = "DEMO001";
    u.ctx.open_ticket(r0);
    REQUIRE(wait_for([&] { return u.ticket->contract_resolved(); }));
    spin(20);
    REQUIRE(u.ticket->badge_label()->text() == "LIVE");
    u.submit(true);
    REQUIRE(wait_for([&] { return !u.svc->orders().empty() && u.svc->orders().front().state == market::OrderState::Working; }));
    const QString ref = u.svc->orders().front().order_ref;

    u.broker->stop();  // the live broker is away (a nightly reset)
    REQUIRE(wait_for([&] {
        for (const auto& a : u.svc->accounts())
            if (a.broker == "demo") return !a.on_login;
        return false;
    }));
    ui::TicketRequest r;
    r.amend_ref = ref;
    u.ctx.open_ticket(r);
    spin(50);
    // The combo holds the order's own account (not the paper one), the badge says what the order is, and nothing can be sent.
    CHECK(u.ticket->account_box()->currentData().toString() == "demo/DEMO001");
    CHECK(u.ticket->badge_label()->text() != "PAPER");
    CHECK_FALSE(u.ticket->status_text().contains("paper"));
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());

    u.broker->start();
    REQUIRE(wait_for([&] { return u.svc->paper_of("demo", "DEMO001") == market::PaperFlag::Live; }));
    REQUIRE(wait_for([&] { return u.ticket->submit_button()->isEnabled() || u.ticket->status_text().contains("LIVE"); }));
    u.ticket->limit_box()->setValue(9.60);
    REQUIRE(wait_for([&] { return u.ticket->status_text() == "Trading enabled for LIVE account"; }));
    CHECK(u.ticket->badge_label()->text() == "LIVE");
    CHECK(u.ticket->border_colour() == QColor("#c5221f"));
    CHECK(u.ticket->draft().request.account == "DEMO001");
    CHECK(u.ticket->account_box()->currentData().toString() == "demo/DEMO001");
    paper.stop();
}

TEST_CASE("a ticket opened for an account that isn't listed opens on none, never on another", "[trading][ui]") {
    TradeUi u;  // demo / DEMO001 (paper)
    demo::DemoBroker::Options lo;
    lo.id = "live";
    lo.account = "U1234567";
    lo.fill_interval_ms = 0;
    demo::DemoBroker live(u.hub, lo);
    live.set_paper_flag(market::PaperFlag::Live);
    live.start();
    u.svc->add_router(&live);
    u.svc->set_live_signed_off(true);
    u.svc->set_account_enabled(lo.id, lo.account, true);
    REQUIRE(wait_for([&] { return u.svc->paper_of(lo.id, lo.account) == market::PaperFlag::Live; }));
    u.broker->stop();  // the paper account's broker is reconnecting
    REQUIRE(wait_for([&] {
        for (const auto& a : u.svc->accounts())
            if (a.broker == "demo") return !a.on_login;
        return false;
    }));
    ui::TicketRequest r;  // Portfolio → Close position… on the paper account
    r.instrument = u.aaa;
    r.side = ui::TicketRequest::Side::Sell;
    r.quantity = 3;
    r.broker = "demo";
    r.account = "DEMO001";
    u.ctx.open_ticket(r);
    spin(50);
    CHECK(u.ticket->account_lost());
    CHECK(u.ticket->account_box()->currentIndex() == -1);
    CHECK(u.ticket->status_text() == "Choose an account");
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());
    CHECK_FALSE(u.ticket->badge_label()->isVisibleTo(u.ticket.get()));
    CHECK(u.ticket->draft().request.account.isEmpty());
    // A request that names no account still starts on the first enabled one.
    r.broker.clear();
    r.account.clear();
    u.ctx.open_ticket(r);
    spin(50);
    CHECK_FALSE(u.ticket->account_lost());
    CHECK(u.ticket->account_box()->currentData().toString() == "live/U1234567");
    live.stop();
}

// ---------------------------------------------------------------- the preview's late answer
TEST_CASE("a preview answer that arrives after the draft changed is dropped", "[trading][ui]") {
    TradeUi u({}, true, true);
    u.open(ui::TicketRequest::Side::Buy, 3, 10.00);
    u.ticket->preview_button()->click();
    REQUIRE(u.hold->calls == 1);
    CHECK(u.ticket->preview_label()->text().startsWith("Asking"));
    u.ticket->quantity_box()->setValue(4);  // the draft changed before the broker answered
    CHECK(u.ticket->preview_label()->text().isEmpty());
    market::OrderPreview p;
    p.ok = true;
    p.commission_min = p.commission_max = 1.0;
    u.hold->held(p);  // the answer for the old draft
    CHECK(u.ticket->preview_label()->text().isEmpty());
    // An answer for the current draft is shown.
    u.ticket->preview_button()->click();
    REQUIRE(u.hold->calls == 2);
    u.hold->held(p);
    CHECK(u.ticket->preview_label()->text().contains("Commission"));
}

// ---------------------------------------------------------------- the confirmation dialog itself
namespace {
orders::Confirmation make_confirmation(market::PaperFlag paper, market::Side side, Millis expires, const Instrument& in) {
    orders::Confirmation c;
    c.draft.kind = market::OrderOp::Place;
    c.draft.request.broker = "demo";
    c.draft.request.account = "DEMO001";
    c.draft.request.instrument = in;
    c.draft.request.side = side;
    c.draft.request.quantity = 2;
    c.draft.request.type = market::OrderType::Limit;
    c.draft.request.limit_price = 303.10;
    c.draft.request.tif = market::Tif::Day;
    c.account = "DEMO001";
    c.paper = paper;
    c.expires_at = expires;
    return c;
}
}  // namespace

TEST_CASE("the confirmation: Cancel is the default, so Enter never places an order", "[trading][ui]") {
    Millis now = 1000000;
    Instrument in;
    in.code = "AAA";
    in.id = 1;
    ui::OrderConfirmDialog dlg(make_confirmation(market::PaperFlag::Paper, market::Side::Buy, now + 30000, in), {"Demo", "$606.20", ""},
                               [&] { return now; });
    dlg.show();
    QPushButton* cancel = nullptr;
    for (auto* b : dlg.findChildren<QPushButton*>())
        if (b->text() == "Cancel") cancel = b;
    REQUIRE(cancel);
    CHECK(cancel->isDefault());
    CHECK_FALSE(dlg.place_button()->isDefault());
    CHECK_FALSE(dlg.place_button()->autoDefault());
    QKeyEvent press(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(&dlg, &press);
    CHECK(dlg.result() == QDialog::Rejected);  // Enter pressed Cancel
}

TEST_CASE("the confirmation's Place button is disabled once the confirmation expired", "[trading][ui]") {
    Millis now = 1000000;
    Instrument in;
    in.code = "AAA";
    in.id = 1;
    ui::OrderConfirmDialog dlg(make_confirmation(market::PaperFlag::Paper, market::Side::Buy, now + 30000, in), {"Demo", "", ""},
                               [&] { return now; });
    dlg.show();
    CHECK(dlg.place_button()->isEnabled());
    CHECK(dlg.countdown()->text().startsWith("Expires in"));
    now += 31000;
    REQUIRE(wait_for([&] { return !dlg.place_button()->isEnabled(); }));
    CHECK(dlg.expired());
    CHECK(dlg.countdown()->text().contains("expired"));
    dlg.place_button()->click();  // does nothing: disabled
    CHECK(dlg.result() != QDialog::Accepted);
}

TEST_CASE("the confirmation's strip is LIVE red or PAPER blue and its lines come from the confirmation", "[trading][ui]") {
    Millis now = 1000000;
    Instrument in;
    in.code = "AAA";
    in.id = 1;
    auto strip = [&](market::PaperFlag paper, market::Side side) {
        ui::OrderConfirmDialog dlg(make_confirmation(paper, side, now + 30000, in), {"Demo", "$606.20", "bid 303.05 · ask 303.15 (2 s)"},
                                   [&] { return now; });
        const auto* banner = dlg.findChild<QLabel*>("confirm_banner");
        const auto* head = dlg.findChild<QLabel*>("confirm_summary");
        REQUIRE(banner);
        REQUIRE(head);
        QStringList texts;
        for (auto* l : dlg.findChildren<QLabel*>()) texts << l->text();
        return std::tuple{banner->styleSheet(), banner->text(), head->text(), texts.join("|")};
    };
    auto [live_css, live_text, live_head, live_all] = strip(market::PaperFlag::Live, market::Side::Sell);
    CHECK(live_css.contains("#c5221f"));
    CHECK(live_text.startsWith("LIVE"));
    CHECK(live_head.contains("SELL"));
    CHECK(live_head.contains("2 AAA"));
    auto [paper_css, paper_text, paper_head, paper_all] = strip(market::PaperFlag::Paper, market::Side::Buy);
    CHECK(paper_css.contains("#1a73e8"));
    CHECK(paper_text.startsWith("PAPER"));
    CHECK(paper_head.contains("BUY"));
    CHECK(paper_all.contains("Limit 303.10 · DAY"));  // the TIF is the draft's
    CHECK(paper_all.contains("$606.20"));
    CHECK(paper_all.contains("bid 303.05"));
}

TEST_CASE("the confirmation shows the confirmed order even if the ticket's fields change while it is open", "[trading][ui]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 1, 10.00);
    QString head, rows;
    u.ticket->on_confirm_dialog = [&](ui::OrderConfirmDialog* d) {
        u.ticket->quantity_box()->setValue(7);  // the ticket changes behind the open dialog
        u.ticket->sell_button()->click();
        u.ticket->limit_box()->setValue(11.00);
        head = d->findChild<QLabel*>("confirm_summary")->text();
        for (auto* l : d->findChildren<QLabel*>()) rows += l->text() + "|";
        QTimer::singleShot(0, d, [d] { d->place_button()->click(); });
    };
    u.ticket->submit_button()->click();
    CHECK(head.contains("BUY"));
    CHECK(head.contains("1 AAA"));
    CHECK(rows.contains("Limit 10.00"));
    REQUIRE(wait_for([&] { return u.only_order() != nullptr; }));
    CHECK(u.only_order()->request.quantity == Catch::Approx(1));  // what was confirmed is what is sent
    CHECK(u.only_order()->request.side == market::Side::Buy);
    CHECK(u.only_order()->request.limit_price == Catch::Approx(10.00));
}

TEST_CASE("the confirmation shows the cautions it is given, and none without them", "[trading][ui]") {
    Millis now = 1000000;
    Instrument in;
    in.code = "AAA";
    in.id = 1;
    ui::ConfirmDetails details{"Demo", "$606.20", ""};
    details.cautions << "Spread 0.40 (14.0% of the mid)";
    ui::OrderConfirmDialog with(make_confirmation(market::PaperFlag::Paper, market::Side::Buy, now + 30000, in), details,
                                [&] { return now; });
    const auto lines = with.findChildren<QLabel*>("confirm_caution");
    REQUIRE(lines.size() == 1);
    CHECK(lines.first()->text().contains("14.0% of the mid"));
    ui::OrderConfirmDialog without(make_confirmation(market::PaperFlag::Paper, market::Side::Buy, now + 30000, in),
                                   {"Demo", "$606.20", ""}, [&] { return now; });
    CHECK(without.findChildren<QLabel*>("confirm_caution").isEmpty());
}

TEST_CASE("after a new order is sent the ticket's quantity is cleared; a modification keeps its fields", "[trading][ui]") {
    // Seen on paper (2026-12-14): after 10 puts were sold to close, the ticket still said Sell 10, which would now open a
    // short, and showed "short put not secured by cash" as if about the order just sent.
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 3, 9.50);  // works, doesn't fill
    u.submit(true);
    REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
    CHECK(u.ticket->quantity_box()->value() == 0);
    CHECK(u.ticket->status_text().contains("Order sent"));
    CHECK_FALSE(u.ticket->submit_button()->isEnabled());  // nothing to send until a quantity is entered
}

TEST_CASE("Bid/Mid/Ask are toggles: the limit price follows the one that is on until the price is changed by hand", "[trading][ui]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 1, 9.50);
    auto* limit = u.ticket->limit_box();
    CHECK_FALSE(u.ticket->bid_button()->isChecked());
    u.ticket->bid_button()->click();
    CHECK(u.ticket->bid_button()->isChecked());
    CHECK(limit->value() == Catch::Approx(10.00));
    u.bid = 10.20;
    u.ask = 10.30;
    REQUIRE(wait_for([&] { return limit->value() == Catch::Approx(10.20); }, 3000));  // the ticket's own timer

    u.ticket->ask_button()->click();  // one at a time
    CHECK_FALSE(u.ticket->bid_button()->isChecked());
    CHECK(limit->value() == Catch::Approx(10.30));
    u.ticket->ask_button()->click();  // off again: the price stays
    CHECK_FALSE(u.ticket->ask_button()->isChecked());
    CHECK(limit->value() == Catch::Approx(10.30));

    u.ticket->bid_button()->click();
    limit->stepBy(1);  // the arrows
    CHECK_FALSE(u.ticket->bid_button()->isChecked());
    CHECK(limit->value() == Catch::Approx(10.21));
    u.ticket->bid_button()->click();
    limit->setValue(9.60);
    CHECK_FALSE(u.ticket->bid_button()->isChecked());
    u.ticket->bid_button()->click();
    Q_EMIT limit->findChild<QLineEdit*>()->textEdited("9.");  // typing, before the value is committed
    CHECK_FALSE(u.ticket->bid_button()->isChecked());

    u.ticket->mid_button()->click();
    u.open(ui::TicketRequest::Side::Buy, 1, 9.50);  // a reopened ticket starts with all off
    CHECK_FALSE(u.ticket->mid_button()->isChecked());
    CHECK(limit->value() == Catch::Approx(9.50));
}

TEST_CASE("clicking a non-zero position fills the quantity", "[trading][ui]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 3);
    CHECK_FALSE(u.ticket->position_button()->isEnabled());  // Pos: 0
    u.ticket->on_confirm_dialog = [](ui::OrderConfirmDialog* d) { QTimer::singleShot(0, d, [d] { d->place_button()->click(); }); };
    u.ticket->submit_button()->click();
    REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
    u.broker->tick();  // fills it; the pill follows with no field touched
    REQUIRE(wait_for([&] { return u.ticket->position_button()->isEnabled(); }, 3000));
    CHECK(u.ticket->quantity_box()->value() == 0);
    u.ticket->position_button()->click();
    CHECK(u.ticket->quantity_box()->value() == Catch::Approx(3));
}

// ---------------------------------------------------------------- the shared order form (docs/quick-trade-plan.md, Q0)

TEST_CASE("the ticket sends the confirmed price though its followed price moves while the dialog is open", "[trading][ui][orderform]") {
    TradeUi u;
    u.open(ui::TicketRequest::Side::Buy, 1, 9.50);
    u.ticket->ask_button()->click();  // follow the ask: 10.05
    REQUIRE(u.ticket->limit_box()->value() == Catch::Approx(10.05));
    double shown_while_open = 0;
    u.ticket->on_confirm_dialog = [&](ui::OrderConfirmDialog* d) {
        QTimer::singleShot(0, d, [&, d] {  // inside the dialog's event loop
            REQUIRE(d->isVisible());
            u.bid = 10.25;  // the market moves behind the open dialog
            u.ask = 10.30;
            wait_for([&] { return u.ticket->limit_box()->value() == Catch::Approx(10.30); }, 3000);
            shown_while_open = u.ticket->limit_box()->value();
            QTimer::singleShot(0, d, [d] { d->place_button()->click(); });
        });
    };
    u.ticket->submit_button()->click();
    CHECK(shown_while_open == Catch::Approx(10.30));  // the ticket kept following
    REQUIRE(wait_for([&] { return u.only_order() != nullptr; }));
    CHECK(u.only_order()->request.limit_price == Catch::Approx(10.05));  // what was confirmed is what is sent
}

// Q0 closed a race main had: open_amend set the contract without retiring a lookup still on its way, so a slow broker's
// answer for the instrument the ticket was opened on before could replace a Modify ticket's contract and tick ladder.
TEST_CASE("a late contract answer for an earlier instrument never lands in a Modify ticket", "[trading][ui][orderform]") {
    TradeUi u({}, true, true);
    u.open(ui::TicketRequest::Side::Buy, 2, 9.00);
    u.submit(true);
    REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
    const QString ref = u.only_order()->order_ref;
    const market::BrokerContract mine = u.only_order()->request.contract;
    REQUIRE_FALSE(mine.ref.isEmpty());
    // The next lookup is slow.
    u.hold->hold_resolve = true;
    ui::TicketRequest r;
    r.instrument = make_stock(u.master, "BBB");
    r.side = ui::TicketRequest::Side::Buy;
    u.ticket->open(r);
    REQUIRE(u.hold->resolve_held);
    u.ticket->open_amend(ref);  // before the answer
    REQUIRE(u.ticket->form()->contract());
    CHECK(u.ticket->form()->contract()->ref == mine.ref);
    auto done = std::move(u.hold->resolve_held);
    market::BrokerContract late;
    late.ref = "late-BBB";
    late.tradable = true;
    late.ladder.tiers = {{0, 0.25}};
    done(late);
    spin(30);
    REQUIRE(u.ticket->form()->contract());
    CHECK(u.ticket->form()->contract()->ref == mine.ref);  // the late answer was for BBB: dropped
    CHECK(u.ticket->form()->instrument().id == u.aaa.id);
    CHECK(u.ticket->limit_box()->ladder().tiers.size() == mine.ladder.tiers.size());
}

TEST_CASE("a followed mid goes on the ladder: passive for the ticket, nearest for Quick Trade, a tie down", "[trading][ui][orderform]") {
    market::TickLadder l;
    l.tiers = {{0, 0.05}};
    market::MarketQuote q;
    q.bid = 18.80;
    q.ask = 19.85;  // mid 19.325: between 19.30 and 19.35, exactly halfway
    using ui::Follow;
    using ui::MidRounding;
    CHECK(ui::followed_price(q, Follow::Mid, market::Side::Buy, l, MidRounding::Passive) == Catch::Approx(19.30));
    CHECK(ui::followed_price(q, Follow::Mid, market::Side::Sell, l, MidRounding::Passive) == Catch::Approx(19.35));
    CHECK(ui::followed_price(q, Follow::Mid, market::Side::Buy, l, MidRounding::Nearest) == Catch::Approx(19.30));
    CHECK(ui::followed_price(q, Follow::Mid, market::Side::Sell, l, MidRounding::Nearest) == Catch::Approx(19.30));
    q.ask = 19.90;  // mid 19.35: on the ladder
    CHECK(ui::followed_price(q, Follow::Mid, market::Side::Buy, l, MidRounding::Nearest) == Catch::Approx(19.35));
    q.ask = 19.87;  // mid 19.335: nearer 19.35
    CHECK(ui::followed_price(q, Follow::Mid, market::Side::Buy, l, MidRounding::Nearest) == Catch::Approx(19.35));
    CHECK(ui::followed_price(q, Follow::Bid, market::Side::Buy, l, MidRounding::Nearest) == Catch::Approx(18.80));
    CHECK(ui::followed_price(q, Follow::Ask, market::Side::Sell, l, MidRounding::Nearest) == Catch::Approx(19.87));
    q.bid = kNaN;
    CHECK(std::isnan(ui::followed_price(q, Follow::Mid, market::Side::Buy, l, MidRounding::Nearest)));
    CHECK(std::isnan(ui::followed_price(q, Follow::Bid, market::Side::Buy, l, MidRounding::Nearest)));
    CHECK(ui::followed_price(q, Follow::Ask, market::Side::Buy, l, MidRounding::Nearest) == Catch::Approx(19.87));
}

TEST_CASE("a followed price is live only with its own sides, positive, not crossed, streamed, not delayed and fresh", "[trading][ui][orderform]") {
    using ui::Follow;
    const Millis now = 1'000'000'000;
    market::MarketQuote q;
    q.bid = 1.10;
    q.ask = 1.20;
    q.bid_time = q.ask_time = now - 1000;
    q.stream = true;
    CHECK(ui::follow_problem(q, Follow::Bid, now, 15000).isEmpty());
    CHECK(ui::follow_problem(q, Follow::Mid, now, 15000).isEmpty());
    CHECK(ui::follow_problem(q, Follow::None, now, 15000).isEmpty());
    CHECK(ui::follow_problem(std::nullopt, Follow::Ask, now, 15000) == "No quote yet");
    auto one_sided = q;
    one_sided.ask = kNaN;
    CHECK(ui::follow_problem(one_sided, Follow::Bid, now, 15000).isEmpty());
    CHECK(ui::follow_problem(one_sided, Follow::Ask, now, 15000) == "No ask");
    CHECK(ui::follow_problem(one_sided, Follow::Mid, now, 15000) == "No ask");
    auto zero = q;
    zero.bid = 0;
    CHECK(ui::follow_problem(zero, Follow::Bid, now, 15000) == "No bid");
    auto crossed = q;
    crossed.bid = 1.30;
    CHECK(ui::follow_problem(crossed, Follow::Ask, now, 15000) == "Quote is crossed");
    auto old = q;
    old.ask_time = now - 42000;  // only the ask is old
    CHECK(ui::follow_problem(old, Follow::Bid, now, 15000).isEmpty());
    CHECK(ui::follow_problem(old, Follow::Ask, now, 15000) == "Quote 42 s old, not live");
    CHECK(ui::follow_problem(old, Follow::Mid, now, 15000) == "Quote 42 s old, not live");
    // Delayed data can look fresh (IB stamps it with the local clock); a snapshot isn't the market now.
    auto delayed = q;
    delayed.delayed = true;
    CHECK(ui::follow_problem(delayed, Follow::Ask, now, 15000) == "Quote is delayed, not live");
    auto snapshot = q;
    snapshot.stream = false;
    CHECK(ui::follow_problem(snapshot, Follow::Bid, now, 15000) == "Quote is a snapshot, not live");
}

// ---------------------------------------------------------------- Quick Trade (docs/quick-trade-plan.md, Q1)

namespace {

// Two expiries of AAA, so a test can change the chain's expiry with a contract loaded.
struct TwoExpiryChain final : market::IOptionChainProvider {
    QString id() const override { return "fake2"; }
    QString feed() const override { return "test"; }
    void expiries(const Instrument&, quint64 gen, std::function<void(market::ChainSpec)> done) override {
        market::ChainSpec s;
        s.provider = id();
        s.feed = feed();
        s.generation = gen;
        s.expiries = {QDate(2026, 12, 18), QDate(2027, 1, 15)};
        s.strikes = {90, 95, 100, 105, 110};
        s.roots = {{"AAA", 100, true}};
        done(s);
    }
    void contracts(const Instrument& u, const QDate& expiry, const QString& root, quint64 gen,
                   std::function<void(market::ChainContracts)> done) override {
        FakeChain one;
        one.contracts(u, expiry, root, gen, std::move(done));
    }
};

// The quote OrderService reads, set by the test (bid, ask and their times).
struct TestQuote {
    double bid{10.00}, ask{10.05};
    Millis bid_time{0}, ask_time{0};  // 0: now
    bool stream{true}, delayed{false};
    bool none{false};  // no quote at all
};

// A mouse click through QApplication, so the focus-on-click rule applies as for the owner's click.
void mouse_click(QWidget* w) {
    const QPointF at(w->width() / 2.0, w->height() / 2.0);
    QMouseEvent press(QEvent::MouseButtonPress, at, w->mapToGlobal(at), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(w, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, at, w->mapToGlobal(at), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(w, &release);
}

struct ChainUi {
    TradeUi u;
    TwoExpiryChain two;
    std::unique_ptr<ui::OptionChainPanel> p;
    TestQuote q;                          // every instrument's quote, but those in `own`
    std::map<InstrumentId, TestQuote> own;  // an instrument's own quote
    Millis clock_offset{0};  // OrderService's clock, ahead of the wall clock by this much (a confirmation that expired)
    int dialogs{0};          // confirmations shown
    // `wrapped`: the service trades through TradeUi's HoldPreviewRouter, so a test can move the connection generation.
    explicit ChainUi(bool two_expiries = false, bool wrapped = false) : u({}, true, wrapped) {
        if (two_expiries) u.chain.set_provider(&two);
        orders::OrderService::Env env;
        env.now = [this] { return QDateTime::currentMSecsSinceEpoch() + clock_offset; };
        env.quote = [this](const Instrument& in) -> std::optional<market::MarketQuote> {
            market::MarketQuote m;
            const Millis now = QDateTime::currentMSecsSinceEpoch();
            const auto it = own.find(in.id);
            const TestQuote& q = it != own.end() ? it->second : this->q;
            if (q.none) return std::nullopt;
            m.bid = q.bid;
            m.ask = q.ask;
            m.last = (q.bid + q.ask) / 2;
            m.bid_time = q.bid_time ? q.bid_time : now;
            m.ask_time = q.ask_time ? q.ask_time : now;
            m.last_time = now;
            m.stream = q.stream;
            m.delayed = q.delayed;
            m.provider = "test";
            return m;
        };
        env.regular_session = [](const Instrument&, Millis) { return std::optional<bool>(true); };
        u.svc->set_env(env);
        u.broker->set_quote_fn([this](const Instrument&) -> std::optional<std::pair<double, double>> { return std::pair{q.bid, q.ask}; });
        p = std::make_unique<ui::OptionChainPanel>(u.ctx);
        p->resize(1500, 500);
        p->show();
        p->follow(u.aaa);
        REQUIRE(wait_for([&] { return u.chain.rows().size() == 5; }));
    }
    ui::QuickTradePanel* qt() const { return p->quick_trade(); }
    int column(bool call, ui::ChainField f) const {
        auto* m = p->model();
        for (int c = 0; c < m->columnCount(); ++c)
            if (c != m->strike_column() && m->is_call_column(c) == call && m->field_at(c) == f) return c;
        return -1;
    }
    Instrument contract(int row, bool call) const { return call ? u.chain.rows()[row].call : u.chain.rows()[row].put; }
    void click(int row, bool call, ui::ChainField f) {
        const int c = column(call, f);
        REQUIRE(c >= 0);
        Q_EMIT p->view()->clicked(p->model()->index(row, c));
        spin(20);
    }
    void click_strike(int row) {
        Q_EMIT p->view()->clicked(p->model()->index(row, p->model()->strike_column()));
        spin(20);
    }
    // Loads the call at the 100 strike following the ask, and waits for its contract.
    void load_call_ask() {
        click(2, true, ui::ChainField::Ask);
        REQUIRE(wait_for([&] { return qt()->form()->contract().has_value(); }));
        spin(20);
    }
    // The confirmation's answer, from inside its event loop (where the owner's click and a hub delivery arrive): `during`
    // runs while it is open, then Place (or Cancel). If `during` closed it, the answer never comes (the dialog is deleted
    // as send() returns, and its timer with it). in_exec counts the `during` calls made while it was open.
    int in_exec{0};
    void answer(bool place, std::function<void(ui::OrderConfirmDialog*)> during = {}) {
        qt()->on_confirm_dialog = [this, place, during](ui::OrderConfirmDialog* d) {
            ++dialogs;
            QTimer::singleShot(0, d, [this, d, place, during] {
                if (d->isVisible()) ++in_exec;
                if (during) during(d);
                QTimer::singleShot(0, d, [d, place] {
                    if (!d->isVisible()) return;  // closed by the change: no answer
                    if (place) d->place_button()->click();
                    else d->reject();
                });
            });
        };
    }
    std::size_t orders() const { return u.svc->orders().size(); }
    const orders::TrackedOrder* last_order() const { return u.svc->orders().empty() ? nullptr : &u.svc->orders().back(); }
};

}  // namespace

TEST_CASE("a click in the chain loads Quick Trade: Bid follows the bid, Ask the ask, any other cell the mid", "[trading][ui][quicktrade]") {
    ChainUi c;
    auto* qt = c.qt();
    REQUIRE(qt);
    REQUIRE(qt->isVisible());
    CHECK_FALSE(qt->loaded());
    CHECK(qt->quote_label()->text().contains("Click a call or a put"));
    const Instrument call = c.contract(2, true), put = c.contract(2, false);

    c.click(2, true, ui::ChainField::Ask);
    REQUIRE(qt->loaded());
    CHECK(qt->instrument().id == call.id);
    CHECK(qt->follow_mode() == ui::Follow::Ask);
    CHECK(qt->following());
    REQUIRE(wait_for([&] { return qt->form()->contract().has_value(); }));
    CHECK(qt->price_box()->value() == Catch::Approx(10.05));
    CHECK(qt->contract_label()->text().contains("AAA 100"));
    CHECK(qt->contract_label()->text().contains("CALL"));
    CHECK(qt->expiry_label()->text() == "18 Dec 2026");
    CHECK(qt->quote_label()->text() == "Bid 10.00 · Ask 10.05");
    CHECK(qt->price_mode_box()->currentText() == "↑ Ask");
    CHECK(c.p->model()->marked() == call.id);  // the chain tints the loaded contract
    CHECK(qt->cost_label()->text() == cur(1005));  // 1 × 10.05 × 100
    CHECK(qt->held_label()->text() == "0 contracts");
    CHECK(qt->badge_label()->text() == "PAPER");
    CHECK(qt->account_box()->currentText().contains("DE"));
    CHECK_FALSE(qt->live_edge());

    c.click(2, false, ui::ChainField::Bid);
    CHECK(qt->instrument().id == put.id);
    CHECK(qt->follow_mode() == ui::Follow::Bid);
    CHECK(qt->price_box()->value() == Catch::Approx(10.00));
    CHECK(qt->contract_label()->text().contains("PUT"));
    CHECK(c.p->model()->marked() == put.id);

    // Last is "any other cell": the mid, 10.025 between 10.00 and 10.05, to the nearest tick with a tie down (D3).
    c.click(2, true, ui::ChainField::Last);
    CHECK(qt->instrument().id == call.id);
    CHECK(qt->follow_mode() == ui::Follow::Mid);
    CHECK(qt->price_box()->value() == Catch::Approx(10.00));

    c.click_strike(1);  // the Strike column loads nothing
    CHECK(qt->instrument().id == call.id);
    CHECK(qt->follow_mode() == ui::Follow::Mid);
}

TEST_CASE("Quick Trade's price mode: the followed item again, or a price by hand, turns following off", "[trading][ui][quicktrade]") {
    ChainUi c;
    auto* qt = c.qt();
    c.click(2, true, ui::ChainField::Ask);
    REQUIRE(wait_for([&] { return qt->form()->contract().has_value(); }));
    auto* box = qt->price_mode_box();
    const int ask = box->findData(int(ui::Follow::Ask)), bid = box->findData(int(ui::Follow::Bid));
    Q_EMIT box->activated(ask);  // the followed item again
    CHECK_FALSE(qt->following());
    CHECK(box->currentText() == "Ask");  // the arrow is gone; the price stays
    CHECK(qt->price_box()->value() == Catch::Approx(10.05));
    c.q.ask = 10.30;
    spin(1300);  // the panel's own timer
    CHECK(qt->price_box()->value() == Catch::Approx(10.05));  // not following

    Q_EMIT box->activated(bid);
    CHECK(qt->following());
    CHECK(box->currentText() == "↑ Bid");
    CHECK(qt->price_box()->value() == Catch::Approx(10.00));
    c.q.bid = 10.10;
    REQUIRE(wait_for([&] { return qt->price_box()->value() == Catch::Approx(10.10); }, 3000));

    qt->price_box()->setValue(9.90);  // by hand
    CHECK_FALSE(qt->following());
    CHECK(box->currentText() == "Bid");
    Q_EMIT box->activated(bid);
    REQUIRE(qt->following());
    Q_EMIT qt->price_box()->findChild<QLineEdit*>()->textEdited("9.");  // typing, before the value is committed
    CHECK_FALSE(qt->following());
    Q_EMIT box->activated(bid);
    REQUIRE(qt->following());
    qt->price_box()->stepBy(1);  // the arrows
    CHECK_FALSE(qt->following());
}

TEST_CASE("a different contract resets Quick Trade's quantity, type and mode; the same contract keeps them", "[trading][ui][quicktrade]") {
    ChainUi c;
    auto* qt = c.qt();
    c.click(2, true, ui::ChainField::Ask);
    REQUIRE(wait_for([&] { return qt->form()->contract().has_value(); }));
    qt->quantity_box()->setValue(5);
    qt->market_button()->click();
    REQUIRE(qt->market_button()->isChecked());
    c.click(2, true, ui::ChainField::Bid);  // the same contract: only the mode
    CHECK(qt->quantity_box()->value() == 5);
    CHECK(qt->market_button()->isChecked());
    CHECK(qt->follow_mode() == ui::Follow::Bid);
    c.click(3, true, ui::ChainField::Ask);  // another contract
    CHECK(qt->quantity_box()->value() == 1);
    CHECK(qt->limit_button()->isChecked());
    CHECK(qt->follow_mode() == ui::Follow::Ask);
    CHECK(qt->following());
}

TEST_CASE("Quick Trade keeps its contract through a re-centre and an expiry change, and clears on a new underlying (D2)", "[trading][ui][quicktrade]") {
    ChainUi c(true);
    auto* qt = c.qt();
    const Instrument call = c.contract(2, true);
    c.click(2, true, ui::ChainField::Ask);
    REQUIRE(wait_for([&] { return qt->form()->contract().has_value(); }));
    qt->quantity_box()->setValue(3);
    // A re-centre that moves the rows: two strikes on show (105 and 110 once centred on 110), the underlying two strikes up.
    c.u.chain.set_strike_count(2);
    hub::QuoteSnapshot und;
    und.instrument = c.u.aaa.id;
    und.last = 110;
    und.previous_close = 100;
    und.time = QDateTime::currentMSecsSinceEpoch();
    und.source = "test";
    c.u.hub.publish(hub::SnapshotTopic{c.u.aaa.id}, und);
    spin(300);
    c.u.chain.centre_now();
    REQUIRE(c.u.chain.centre_strike() == 110);
    spin(50);
    bool row_shown = false;
    for (const auto& r : c.u.chain.rows()) row_shown = row_shown || r.call.id == call.id;
    CHECK_FALSE(row_shown);  // its row left the chain
    CHECK(qt->instrument().id == call.id);
    CHECK(qt->quantity_box()->value() == 3);
    CHECK_FALSE(qt->expiry_highlighted());
    c.u.chain.set_strike_count(0);  // all strikes again
    REQUIRE(wait_for([&] { return c.u.chain.rows().size() == 5; }));

    const int jan = c.p->expiry_box()->findData(QDate(2027, 1, 15));
    REQUIRE(jan >= 0);
    c.p->expiry_box()->setCurrentIndex(jan);
    c.u.chain.flush_expiry();
    REQUIRE(wait_for([&] { return c.u.chain.expiry() == QDate(2027, 1, 15) && c.u.chain.rows().size() == 5; }));
    spin(50);
    CHECK(qt->instrument().id == call.id);  // bound to the contract, not the row
    CHECK(qt->quantity_box()->value() == 3);
    CHECK(qt->expiry_label()->text() == "18 Dec 2026");  // its own expiry, highlighted
    CHECK(qt->expiry_highlighted());
    CHECK(c.u.chain.rows()[2].call.id != call.id);
    // It still follows its own quote, through its own demand, though the chain no longer shows it.
    CHECK(c.u.hub.demand_priority("snapshot", QString::number(call.id)) == hub::TicketDemand);
    TestQuote mine;
    mine.bid = 10.30;
    mine.ask = 10.40;
    c.own[call.id] = mine;
    c.q.bid = 10.90;  // every other contract, the January call in its row among them
    c.q.ask = 11.00;
    REQUIRE(wait_for([&] { return qt->price_box()->value() == Catch::Approx(10.40); }, 3000));
    spin(1100);
    CHECK(qt->price_box()->value() == Catch::Approx(10.40));  // its own, never the row's 11.00
    CHECK(c.p->model()->marked() == call.id);

    const Instrument bbb = make_stock(c.u.master, "BBB");
    c.p->follow(bbb);
    CHECK_FALSE(qt->loaded());
    CHECK(qt->status_text().contains("moved to BBB"));
    CHECK(c.p->model()->marked() == 0);
    CHECK(c.u.hub.demand_priority("snapshot", QString::number(call.id)) != hub::TicketDemand);
}

TEST_CASE("a followed quote that goes stale, one-sided or crossed greys Quick Trade's price and says why", "[trading][ui][quicktrade]") {
    ChainUi c;
    auto* qt = c.qt();
    c.click(2, true, ui::ChainField::Ask);
    REQUIRE(wait_for([&] { return qt->form()->contract().has_value(); }));
    CHECK(qt->price_live());
    c.q.ask_time = QDateTime::currentMSecsSinceEpoch() - 42000;
    REQUIRE(wait_for([&] { return qt->status_text().contains("old, not live"); }, 3000));  // the panel's 1 s check
    CHECK_FALSE(qt->price_live());
    c.q.ask_time = 0;
    REQUIRE(wait_for([&] { return qt->status_text().isEmpty(); }, 3000));
    CHECK(qt->price_live());
    c.q.ask = kNaN;
    REQUIRE(wait_for([&] { return qt->status_text().startsWith("No ask"); }, 3000));
    CHECK_FALSE(qt->price_live());
    CHECK(qt->price_box()->value() == Catch::Approx(10.05));  // the last value stays, greyed
    c.q.ask = 9.90;  // crossed: bid 10.00
    REQUIRE(wait_for([&] { return qt->status_text().startsWith("Quote is crossed"); }, 3000));
    qt->price_box()->setValue(10.00);  // a typed price lifts the rule
    CHECK(qt->price_live());
    CHECK_FALSE(qt->status_text().contains("isn't live"));
}

TEST_CASE("Quick Trade's header is PAPER blue, or LIVE red with a red top edge", "[trading][ui][quicktrade]") {
    ChainUi c;
    auto* qt = c.qt();
    CHECK(qt->badge_label()->text() == "PAPER");
    CHECK(qt->badge_label()->styleSheet().contains("#1a73e8"));
    c.u.broker->set_paper_flag(market::PaperFlag::Live);
    REQUIRE(wait_for([&] { return c.u.svc->paper_of("demo", "DEMO001") == market::PaperFlag::Live; }));
    c.click(2, true, ui::ChainField::Ask);
    REQUIRE(wait_for([&] { return qt->badge_label()->text() == "LIVE"; }));
    CHECK(qt->badge_label()->styleSheet().contains("#c5221f"));
    CHECK(qt->live_edge());
}

TEST_CASE("the Trade button opens and closes Quick Trade, the choice is saved, and there is none without trading", "[trading][ui][quicktrade]") {
    {
        ChainUi c;
        REQUIRE(c.p->trade_button());
        CHECK(c.p->trade_button()->isVisible());
        CHECK(c.p->trade_button()->isChecked());
        // TP / SL's switch and basis are saved with the window too (QB3), and a change to them is a change of its state.
        int changes = 0;
        QObject::connect(c.p.get(), &ui::OptionChainPanel::state_changed, [&] { ++changes; });
        c.qt()->restore_tpsl(QJsonObject{{"on", false}, {"basis", "stock"}});
        c.qt()->set_tpsl(true);
        CHECK(changes == 1);
        c.p->trade_button()->click();
        CHECK_FALSE(c.qt()->isVisible());
        const auto state = c.p->state();
        CHECK(state.value("quick_trade").toBool(true) == false);
        CHECK(state.value("tpsl").toObject().value("on").toBool());
        CHECK(state.value("tpsl").toObject().value("basis").toString() == "stock");
        ui::OptionChainPanel again(c.u.ctx);
        again.restore(state);
        again.show();
        CHECK_FALSE(again.quick_trade()->isVisible());
        CHECK_FALSE(again.trade_button()->isChecked());
        CHECK(again.quick_trade()->tpsl_wanted());
        CHECK(again.quick_trade()->tpsl_state().value("basis").toString() == "stock");
        // A click in the chain while it is closed loads nothing.
        c.click(2, true, ui::ChainField::Ask);
        CHECK_FALSE(c.qt()->loaded());
    }
    TradeUi none({}, false);
    ui::OptionChainPanel p(none.ctx);
    CHECK_FALSE(p.quick_trade());
    CHECK_FALSE(p.trade_button());
}

TEST_CASE("the pointer over the chain holds its automatic re-centre and its scroll", "[trading][ui][quicktrade]") {
    ChainUi c;
    auto* vp = c.p->view()->viewport();
    QEvent enter(QEvent::Enter);
    QApplication::sendEvent(vp, &enter);
    CHECK(c.u.chain.recentre_held());
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(vp, &leave);
    CHECK_FALSE(c.u.chain.recentre_held());
    QApplication::sendEvent(vp, &enter);
    c.p->hide();  // hidden: nothing is under the pointer
    CHECK_FALSE(c.u.chain.recentre_held());
}

TEST_CASE("Quick Trade screenshots for review", "[.screens]") {
    const QString dir = qEnvironmentVariable("SWA_SCREEN_DIR");
    if (dir.isEmpty()) {
        WARN("SWA_SCREEN_DIR is not set: no screenshots written");
        return;
    }
    const QPalette original = qApp->palette();
    QPalette dark;
    dark.setColor(QPalette::Window, QColor(30, 34, 45));
    dark.setColor(QPalette::WindowText, QColor(209, 212, 220));
    dark.setColor(QPalette::Base, QColor(24, 27, 36));
    dark.setColor(QPalette::AlternateBase, QColor(34, 38, 50));
    dark.setColor(QPalette::Text, QColor(209, 212, 220));
    dark.setColor(QPalette::Button, QColor(42, 46, 57));
    dark.setColor(QPalette::ButtonText, QColor(209, 212, 220));
    dark.setColor(QPalette::Highlight, QColor(41, 98, 255));
    dark.setColor(QPalette::HighlightedText, Qt::white);
    dark.setColor(QPalette::Disabled, QPalette::Text, QColor(100, 100, 110));
    dark.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(100, 100, 110));
    for (const bool is_dark : {true, false}) {
        qApp->setPalette(is_dark ? dark : original);
        ChainUi c;
        c.p->resize(1500, 420);
        c.q.bid = 18.80;
        c.q.ask = 19.85;
        c.click(2, true, ui::ChainField::Ask);
        REQUIRE(wait_for([&] { return c.qt()->form()->contract().has_value(); }));
        spin(1200);
        c.p->grab().save(dir + QString("/quicktrade-%1-call-ask.png").arg(is_dark ? "dark" : "light"));
        c.click(2, false, ui::ChainField::Bid);
        spin(100);
        c.qt()->grab().save(dir + QString("/quicktrade-%1-put-bid.png").arg(is_dark ? "dark" : "light"));
        c.q.ask_time = QDateTime::currentMSecsSinceEpoch() - 42000;
        c.click(2, true, ui::ChainField::Ask);
        spin(1300);
        c.qt()->grab().save(dir + QString("/quicktrade-%1-stale.png").arg(is_dark ? "dark" : "light"));
        // Sell (Q3): 5 held; sell 5 is on, sell 8 is off and says why, and 2 in working sells leave 3.
        c.q.ask_time = 0;
        c.u.broker->set_position(c.contract(2, true).code, 5, 2.00, 100, true);
        c.click(2, true, ui::ChainField::Bid);
        c.qt()->quantity_box()->setValue(5);
        spin(1300);
        c.qt()->grab().save(dir + QString("/quicktrade-%1-sell-on.png").arg(is_dark ? "dark" : "light"));
        c.qt()->quantity_box()->setValue(8);
        spin(1300);
        c.qt()->grab().save(dir + QString("/quicktrade-%1-sell-over.png").arg(is_dark ? "dark" : "light"));
        auto d = c.qt()->draft(market::Side::Sell);
        d.request.quantity = 2;
        d.request.limit_price = 20.50;
        QVector<orders::Issue> list;
        if (auto conf = c.u.svc->confirm(d, {}, &list)) c.u.svc->submit(*conf);
        c.qt()->quantity_box()->setValue(4);
        spin(1300);
        c.qt()->grab().save(dir + QString("/quicktrade-%1-sell-working.png").arg(is_dark ? "dark" : "light"));
    }
    qApp->setPalette(original);
    // Q4: a narrow chain window, and a larger font.
    {
        ChainUi c;
        c.p->resize(640, 420);
        c.click(2, true, ui::ChainField::Ask);
        REQUIRE(wait_for([&] { return c.qt()->form()->contract().has_value(); }));
        spin(1200);
        c.p->grab().save(dir + "/quicktrade-narrow.png");
        c.qt()->set_tpsl(true);  // QB4
        spin(100);
        c.p->grab().save(dir + "/quicktrade-narrow-tpsl.png");
    }
    const QFont font = qApp->font();
    QFont big = font;
    big.setPointSizeF(font.pointSizeF() * 1.5);
    qApp->setFont(big);
    {
        ChainUi c;
        c.p->resize(1500, 560);
        c.click(2, true, ui::ChainField::Ask);
        REQUIRE(wait_for([&] { return c.qt()->form()->contract().has_value(); }));
        c.q.ask_time = QDateTime::currentMSecsSinceEpoch() - 42000;
        spin(1300);
        c.p->grab().save(dir + "/quicktrade-big-font.png");
    }
    qApp->setFont(font);
}

// ---------------------------------------------------------------- Quick Trade: Buy (Q2)

TEST_CASE("Quick Trade buys exactly what it showed when BUY was pressed", "[trading][ui][quicktrade][buy]") {
    ChainUi c;
    auto* qt = c.qt();
    const Instrument call = c.contract(2, true);
    c.load_call_ask();
    qt->quantity_box()->setValue(2);
    REQUIRE(qt->buy_button()->isEnabled());
    CHECK_FALSE(qt->sell_button()->isEnabled());  // nothing held
    c.answer(true);
    qt->buy_button()->click();
    REQUIRE(wait_for([&] { return c.last_order() != nullptr; }));
    const auto& r = c.last_order()->request;
    CHECK(r.broker == "demo");
    CHECK(r.account == "DEMO001");
    CHECK(r.instrument.id == call.id);
    CHECK(r.side == market::Side::Buy);
    CHECK(r.quantity == Catch::Approx(2));
    CHECK(r.type == market::OrderType::Limit);
    CHECK(r.limit_price == Catch::Approx(10.05));
    CHECK(r.tif == market::Tif::Day);
    CHECK(c.u.broker->dispatched() == 1);
    // As the ticket: the quantity drops to 0, so a second click can't repeat the order.
    CHECK(qt->quantity_box()->value() == 0);
    CHECK(qt->status_text() == "Order sent. Follow it in the Orders panel.");
    CHECK_FALSE(qt->buy_button()->isEnabled());
    CHECK(qt->last_order_ref() == c.last_order()->order_ref);
}

TEST_CASE("the quote moves while Quick Trade's confirmation is open: the confirmed price is sent", "[trading][ui][quicktrade][buy]") {
    ChainUi c;
    auto* qt = c.qt();
    c.load_call_ask();
    double shown = 0;
    c.answer(true, [&](ui::OrderConfirmDialog*) {
        c.q.bid = 10.30;
        c.q.ask = 10.40;
        wait_for([&] { return qt->price_box()->value() == Catch::Approx(10.40); }, 3000);
        shown = qt->price_box()->value();
    });
    qt->buy_button()->click();
    CHECK(c.in_exec == 1);  // the change came while the dialog was open
    CHECK(shown == Catch::Approx(10.40));  // the panel kept following
    REQUIRE(wait_for([&] { return c.last_order() != nullptr; }));
    CHECK(c.last_order()->request.limit_price == Catch::Approx(10.05));  // the order did not
}

TEST_CASE("a new underlying or a lost account while Quick Trade's confirmation is open closes it and sends nothing", "[trading][ui][quicktrade][buy]") {
    SECTION("the chain moves to another underlying (D2)") {
        ChainUi c;
        auto* qt = c.qt();
        c.load_call_ask();
        const Instrument bbb = make_stock(c.u.master, "BBB");
        c.answer(true, [&](ui::OrderConfirmDialog*) { c.p->follow(bbb); });
        qt->buy_button()->click();
        CHECK(c.in_exec == 1);  // the change came while the dialog was open
        spin(50);
        CHECK(c.dialogs == 1);
        CHECK(c.orders() == 0);
        CHECK(c.u.broker->dispatched() == 0);
        CHECK_FALSE(qt->loaded());
        CHECK(qt->status_text().contains("moved to BBB"));
        CHECK(qt->status_text().contains("Nothing was transmitted"));
    }
    SECTION("the account leaves the login; another, LIVE, account stays") {
        ChainUi c;
        demo::DemoBroker::Options lo;
        lo.id = "demolive";
        lo.account = "LIVE0042";
        lo.fill_interval_ms = 0;
        demo::DemoBroker live(c.u.hub, lo);
        live.set_paper_flag(market::PaperFlag::Live);
        live.start();
        c.u.svc->add_router(&live);
        c.u.svc->set_account_enabled(lo.id, lo.account, true);
        REQUIRE(wait_for([&] { return c.u.svc->paper_of(lo.id, lo.account) == market::PaperFlag::Live; }));
        auto* qt = c.qt();
        REQUIRE(wait_for([&] { return qt->account_box()->count() == 2; }));
        REQUIRE(qt->account_box()->currentData().toString() == "demo/DEMO001");
        c.load_call_ask();
        c.answer(true, [&](ui::OrderConfirmDialog*) {
            c.u.broker->stop();
            wait_for([&] { return qt->account_box()->currentIndex() < 0; });
        });
        qt->buy_button()->click();
        CHECK(c.in_exec == 1);  // the change came while the dialog was open
        spin(50);
        CHECK(c.orders() == 0);
        CHECK(live.dispatched() == 0);  // never moved to the live account
        CHECK(qt->account_box()->currentIndex() == -1);
        CHECK(qt->status_text().contains("Nothing was transmitted"));
        CHECK_FALSE(qt->buy_button()->isEnabled());
        CHECK(qt->buy_button()->toolTip().contains("Choose an account"));  // the outcome keeps the line until a change
        c.u.broker->start();  // back: still not chosen until the owner chooses
        REQUIRE(wait_for([&] { return qt->account_box()->count() == 2; }));
        CHECK(qt->account_box()->currentIndex() == -1);
        CHECK_FALSE(qt->buy_button()->isEnabled());
        live.stop();
    }
}

TEST_CASE("a reconnect while Quick Trade's confirmation is open sends nothing", "[trading][ui][quicktrade][buy]") {
    SECTION("the broker reconnects: its account leaves the login and comes back, so the choice is cleared") {
        ChainUi c;
        auto* qt = c.qt();
        c.load_call_ask();
        c.answer(true, [&](ui::OrderConfirmDialog*) { c.u.broker->reconnect(); });
        qt->buy_button()->click();
        CHECK(c.in_exec == 1);  // the change came while the dialog was open
        spin(50);
        CHECK(c.orders() == 0);
        CHECK(c.u.broker->dispatched() == 0);
        CHECK(qt->status_text().contains("Nothing was transmitted"));
        CHECK(qt->account_box()->currentIndex() == -1);
    }
    SECTION("a new connection the status doesn't show: submit refuses it") {
        ChainUi c(false, true);
        auto* qt = c.qt();
        c.load_call_ask();
        c.answer(true, [&](ui::OrderConfirmDialog*) { c.u.hold->bump = 1; });
        qt->buy_button()->click();
        CHECK(c.in_exec == 1);  // the change came while the dialog was open
        spin(50);
        CHECK(c.orders() == 0);
        CHECK(c.u.broker->dispatched() == 0);
        CHECK(qt->status_text().contains("connection changed"));
    }
}

TEST_CASE("BUY waits for a live followed price; a typed price is the owner's own", "[trading][ui][quicktrade][buy]") {
    ChainUi c;
    auto* qt = c.qt();
    c.load_call_ask();
    REQUIRE(qt->buy_button()->isEnabled());
    c.q.ask_time = QDateTime::currentMSecsSinceEpoch() - 42000;
    REQUIRE(wait_for([&] { return !qt->buy_button()->isEnabled(); }, 3000));
    CHECK(qt->buy_button()->toolTip().contains("not live"));
    c.answer(true);
    qt->buy_button()->click();  // disabled: nothing
    CHECK(c.dialogs == 0);
    c.q.ask_time = 0;
    REQUIRE(wait_for([&] { return qt->buy_button()->isEnabled(); }, 3000));
    c.q.ask = kNaN;  // one-sided
    REQUIRE(wait_for([&] { return !qt->buy_button()->isEnabled(); }, 3000));
    c.q.ask = 10.05;
    REQUIRE(wait_for([&] { return qt->buy_button()->isEnabled(); }, 3000));
    c.q.bid = 10.10;  // crossed
    REQUIRE(wait_for([&] { return !qt->buy_button()->isEnabled(); }, 3000));
    CHECK(qt->buy_button()->toolTip().contains("crossed"));
    c.q.bid = 10.00;
    REQUIRE(wait_for([&] { return qt->buy_button()->isEnabled(); }, 3000));
    c.q.none = true;  // no quote at all
    REQUIRE(wait_for([&] { return !qt->buy_button()->isEnabled(); }, 3000));
    CHECK(qt->buy_button()->toolTip().contains("No quote"));
    c.q.none = false;
    REQUIRE(wait_for([&] { return qt->buy_button()->isEnabled(); }, 3000));
    c.q.ask_time = QDateTime::currentMSecsSinceEpoch() - 42000;
    REQUIRE(wait_for([&] { return !qt->buy_button()->isEnabled(); }, 3000));
    qt->price_box()->setValue(10.00);  // typed: not following
    CHECK(qt->buy_button()->isEnabled());
    qt->buy_button()->click();
    REQUIRE(wait_for([&] { return c.last_order() != nullptr; }));
    CHECK(c.last_order()->request.limit_price == Catch::Approx(10.00));
}

TEST_CASE("trading off, over the limit, an unacknowledged warning, Cancel and an expired confirmation send nothing", "[trading][ui][quicktrade][buy]") {
    ChainUi c;
    auto* qt = c.qt();
    c.load_call_ask();
    SECTION("trading switched off for the account") {
        c.u.svc->set_account_enabled("demo", "DEMO001", false);
        REQUIRE(wait_for([&] { return !qt->buy_button()->isEnabled(); }, 3000));
        CHECK(qt->status_text() == "Trading not enabled for this account");
        CHECK(qt->status_label()->text().contains("href=\"trading\""));
    }
    SECTION("over the contract limit") {
        qt->quantity_box()->setValue(11);
        CHECK_FALSE(qt->buy_button()->isEnabled());
        CHECK(qt->buy_button()->toolTip().contains("limit"));
    }
    SECTION("the same order again asks first") {
        c.answer(true);
        qt->buy_button()->click();
        REQUIRE(wait_for([&] { return c.orders() == 1; }));
        qt->quantity_box()->setValue(1);
        REQUIRE(qt->ack_box(market::Side::Buy, "duplicate"));
        CHECK_FALSE(qt->buy_button()->isEnabled());
        CHECK(qt->status_text().contains("just sent"));
        qt->buy_button()->click();
        CHECK(c.dialogs == 1);
        qt->ack_box(market::Side::Buy, "duplicate")->setChecked(true);
        spin(20);
        REQUIRE(qt->buy_button()->isEnabled());
        qt->buy_button()->click();
        REQUIRE(wait_for([&] { return c.orders() == 2; }));
    }
    SECTION("Cancel") {
        c.answer(false);
        qt->buy_button()->click();
        spin(30);
        CHECK(c.dialogs == 1);
        CHECK(c.orders() == 0);
        CHECK(qt->status_text() == "Not sent.");
        CHECK(qt->quantity_box()->value() == 1);
    }
    SECTION("the confirmation expired") {
        c.answer(true, [&](ui::OrderConfirmDialog*) { c.clock_offset = 31000; });
        qt->buy_button()->click();
        CHECK(c.in_exec == 1);  // the change came while the dialog was open
        spin(30);
        CHECK(c.orders() == 0);
        CHECK(c.u.broker->dispatched() == 0);
        CHECK(qt->status_text().contains("expired"));
    }
}

TEST_CASE("Enter, the wheel and a double-click never send from Quick Trade", "[trading][ui][quicktrade][buy][keyboard]") {
    ChainUi c;
    auto* qt = c.qt();
    c.load_call_ask();
    REQUIRE(qt->buy_button()->isEnabled());
    c.answer(true);
    for (auto* b : {qt->buy_button(), qt->sell_button()}) {
        CHECK_FALSE(b->autoDefault());
        CHECK_FALSE(b->isDefault());
        CHECK(b->shortcut().isEmpty());
        CHECK(b->focusPolicy() == Qt::TabFocus);  // a click leaves no keyboard focus on it
    }
    QWidget* qty_edit = qt->quantity_box()->findChild<QLineEdit*>();
    QWidget* price_edit = qt->price_box()->findChild<QLineEdit*>();
    // Return and Enter on every field, the buttons, the chain and the panels, in every state of the buttons.
    auto enter_everywhere = [&] {
        for (QWidget* w : {static_cast<QWidget*>(qt->quantity_box()), qty_edit, static_cast<QWidget*>(qt->price_box()), price_edit,
                           static_cast<QWidget*>(qt->account_box()), static_cast<QWidget*>(qt->price_mode_box()),
                           static_cast<QWidget*>(qt->buy_button()), static_cast<QWidget*>(qt->sell_button()),
                           static_cast<QWidget*>(c.p->view()), static_cast<QWidget*>(qt), static_cast<QWidget*>(c.p.get())}) {
            REQUIRE(w);
            w->setFocus(Qt::TabFocusReason);  // as reached with Tab: BUY and SELL too
            for (const int key : {int(Qt::Key_Return), int(Qt::Key_Enter)}) {
                QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
                QApplication::sendEvent(w, &press);
                QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
                QApplication::sendEvent(w, &release);
            }
        }
        spin(30);
    };
    enter_everywhere();  // BUY on, SELL off
    CHECK(c.dialogs == 0);
    CHECK(c.orders() == 0);
    qt->quantity_box()->setValue(0);
    REQUIRE_FALSE(qt->buy_button()->isEnabled());
    enter_everywhere();  // both off
    CHECK(c.dialogs == 0);
    qt->quantity_box()->setValue(1);
    c.u.broker->set_position(c.contract(2, true).code, 2, 2.00, 100, true);
    REQUIRE(wait_for([&] { return qt->sell_button()->isEnabled(); }, 3000));  // 2 held, sell 1
    enter_everywhere();  // BUY on, SELL as the sell rule says
    CHECK(c.dialogs == 0);
    CHECK(c.orders() == 0);
    // The wheel over a field without focus changes nothing.
    REQUIRE_FALSE(qt->quantity_box()->hasFocus());
    QWheelEvent wheel(QPointF(5, 5), qt->quantity_box()->mapToGlobal(QPointF(5, 5)), QPoint(), QPoint(0, 120), Qt::NoButton,
                      Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(qt->quantity_box(), &wheel);
    CHECK(qt->quantity_box()->value() == 1);
    QWheelEvent wheel2(QPointF(5, 5), qt->price_box()->mapToGlobal(QPointF(5, 5)), QPoint(), QPoint(0, 120), Qt::NoButton,
                       Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(qt->price_box(), &wheel2);
    CHECK(qt->price_box()->value() == Catch::Approx(10.05));
    CHECK(qt->following());
    // A double-click on Bid and Ask cells only loads (D1).
    auto* m = c.p->model();
    for (int col = 0; col < m->columnCount(); ++col) {
        if (col == m->strike_column()) continue;
        const auto f = m->field_at(col);
        if (f != ui::ChainField::Bid && f != ui::ChainField::Ask) continue;
        Q_EMIT c.p->view()->clicked(m->index(2, col));
        Q_EMIT c.p->view()->doubleClicked(m->index(2, col));
        Q_EMIT c.p->view()->clicked(m->index(2, col));
    }
    spin(30);
    CHECK(c.dialogs == 0);
    CHECK(c.orders() == 0);
    CHECK_FALSE(c.u.ticket->isVisible());
}

TEST_CASE("Quick Trade sends the quantity and the price as typed, before the boxes have taken them", "[trading][ui][quicktrade][buy][typed]") {
    ChainUi c;
    auto* qt = c.qt();
    c.load_call_ask();
    REQUIRE(qt->buy_button()->isEnabled());
    c.answer(true);
    SECTION("a quantity") {
        type_into(qt->quantity_box(), "3");
        CHECK(qt->quantity_box()->text() == "3");
        CHECK(qt->quantity_box()->value() == 1);  // not taken yet
        mouse_click(qt->buy_button());
        REQUIRE(wait_for([&] { return c.last_order() != nullptr; }));
        CHECK(c.last_order()->request.quantity == Catch::Approx(3));
        CHECK(c.last_order()->request.limit_price == Catch::Approx(10.05));
    }
    SECTION("a price typed over a stale followed one") {
        c.q.ask_time = QDateTime::currentMSecsSinceEpoch() - 42000;
        REQUIRE(wait_for([&] { return !qt->buy_button()->isEnabled(); }, 3000));
        type_into(qt->price_box(), "9.80");
        CHECK_FALSE(qt->following());  // typed: the owner's own price
        CHECK(qt->price_box()->value() == Catch::Approx(10.05));  // not taken yet
        REQUIRE(wait_for([&] { return qt->buy_button()->isEnabled(); }, 3000));
        mouse_click(qt->buy_button());
        REQUIRE(wait_for([&] { return c.last_order() != nullptr; }));
        CHECK(c.last_order()->request.limit_price == Catch::Approx(9.80));  // never the stale 10.05
    }
    SECTION("text the box can't take sends nothing") {
        type_into(qt->quantity_box(), "");
        QKeyEvent del(QEvent::KeyPress, Qt::Key_Backspace, Qt::NoModifier);  // the selection: the box is empty
        QApplication::sendEvent(qt->quantity_box()->findChild<QLineEdit*>(), &del);
        REQUIRE(qt->quantity_box()->text().isEmpty());
        mouse_click(qt->buy_button());
        spin(30);
        CHECK(c.dialogs == 0);
        CHECK(c.orders() == 0);
        CHECK(qt->status_text().contains("isn't valid"));
    }
    SECTION("a followed price the box hasn't caught up with: the press takes the quote now") {
        c.q.bid = 10.30;
        c.q.ask = 10.40;  // the service sees it now; the panel would look again within a second
        REQUIRE(qt->price_box()->value() == Catch::Approx(10.05));
        double in_dialog = 0;
        qt->on_confirm_dialog = [&](ui::OrderConfirmDialog* d) {
            ++c.dialogs;
            in_dialog = qt->price_box()->value();
            QTimer::singleShot(0, d, [d] { d->place_button()->click(); });
        };
        mouse_click(qt->buy_button());
        REQUIRE(wait_for([&] { return c.last_order() != nullptr; }));
        CHECK(in_dialog == Catch::Approx(10.40));  // the panel showed it behind the dialog
        CHECK(c.last_order()->request.limit_price == Catch::Approx(10.40));  // never the older 10.05
    }
}

TEST_CASE("a delayed or snapshot quote is not live for Quick Trade's followed price", "[trading][ui][quicktrade][buy]") {
    ChainUi c;
    auto* qt = c.qt();
    c.load_call_ask();
    REQUIRE(qt->buy_button()->isEnabled());
    c.q.delayed = true;
    REQUIRE(wait_for([&] { return !qt->buy_button()->isEnabled(); }, 3000));
    CHECK(qt->buy_button()->toolTip().contains("delayed"));
    CHECK(qt->status_text() == "Quote is delayed, not live. Type a price to use your own.");
    c.q.delayed = false;
    c.q.stream = false;
    REQUIRE(wait_for([&] { return qt->status_text().contains("snapshot"); }, 3000));
    CHECK_FALSE(qt->buy_button()->isEnabled());
    c.q.stream = true;
    CHECK(wait_for([&] { return qt->buy_button()->isEnabled(); }, 3000));
}

TEST_CASE("the chain closing while Quick Trade's confirmation is open sends nothing", "[trading][ui][quicktrade][buy]") {
    ChainUi c;
    auto* qt = c.qt();
    c.load_call_ask();
    REQUIRE(qt->buy_button()->isEnabled());
    qt->on_confirm_dialog = [&](ui::OrderConfirmDialog*) {
        ++c.dialogs;
        QTimer::singleShot(0, [&] { c.p.reset(); });  // inside the dialog's event loop
    };
    qt->buy_button()->click();
    spin(30);
    CHECK(c.dialogs == 1);
    CHECK_FALSE(c.p);
    CHECK(c.orders() == 0);
    CHECK(c.u.broker->dispatched() == 0);
}

TEST_CASE("a refusal at the broker shows on Quick Trade's status line, at the hand-over and after it", "[trading][ui][quicktrade][buy]") {
    ChainUi c;
    auto* qt = c.qt();
    c.load_call_ask();
    c.answer(true);
    SECTION("refused at the hand-over") {
        demo::DemoBroker::Faults f;
        f.refuse_dispatch = true;
        c.u.broker->set_faults(f);
        qt->buy_button()->click();
        REQUIRE(wait_for([&] { return c.last_order() != nullptr; }));
        CHECK(c.last_order()->state == market::OrderState::Rejected);
        CHECK(qt->status_text().contains("Not transmitted"));
        CHECK_FALSE(qt->status_text().contains("Order sent"));
    }
    SECTION("refused after it, at the router's last look") {
        demo::DemoBroker::Faults f;
        f.delay_dispatch_ms = 300;  // the op waits at the router
        c.u.broker->set_faults(f);
        qt->buy_button()->click();
        REQUIRE(c.orders() == 1);
        CHECK(qt->status_text() == "Order sent. Follow it in the Orders panel.");
        c.u.broker->set_position(c.contract(2, true).code, 1, 2.00, 100, true);  // a change validation reads
        REQUIRE(wait_for([&] { return qt->status_text().contains("Not transmitted"); }, 3000));
        CHECK(c.last_order()->state == market::OrderState::Rejected);
        CHECK(c.u.broker->dispatched() == 0);
    }
}

TEST_CASE("a new contract in Quick Trade clears its acknowledgements", "[trading][ui][quicktrade][buy]") {
    ChainUi c;
    auto* qt = c.qt();
    c.load_call_ask();
    c.answer(true);
    qt->buy_button()->click();
    REQUIRE(wait_for([&] { return c.orders() == 1; }));
    qt->quantity_box()->setValue(1);
    REQUIRE(qt->ack_box(market::Side::Buy, "duplicate"));
    qt->ack_box(market::Side::Buy, "duplicate")->setChecked(true);
    spin(20);
    REQUIRE(qt->buy_button()->isEnabled());
    c.click(2, false, ui::ChainField::Ask);  // the put
    REQUIRE(wait_for([&] { return qt->instrument().id == c.contract(2, false).id && qt->form()->contract().has_value(); }));
    c.load_call_ask();  // back to the call: the same order again asks again
    qt->quantity_box()->setValue(1);
    spin(20);
    REQUIRE(qt->ack_box(market::Side::Buy, "duplicate"));
    CHECK_FALSE(qt->ack_box(market::Side::Buy, "duplicate")->isChecked());
    CHECK_FALSE(qt->buy_button()->isEnabled());
}

TEST_CASE("closing Quick Trade untints its contract in the chain and keeps it loaded", "[trading][ui][quicktrade]") {
    ChainUi c;
    auto* qt = c.qt();
    const Instrument call = c.contract(2, true);
    c.load_call_ask();
    REQUIRE(c.p->model()->marked() == call.id);
    c.p->trade_button()->click();  // closed
    REQUIRE_FALSE(qt->isVisible());
    CHECK(c.p->model()->marked() == 0);
    CHECK(qt->loaded());
    c.p->trade_button()->click();  // open again
    REQUIRE(qt->isVisible());
    CHECK(c.p->model()->marked() == call.id);
}

// ---------------------------------------------------------------- Quick Trade: Sell (Q3)

namespace {

// The Quick Trade sell rows (docs/quick-trade-plan.md, Q3): the call at the 100 strike, loaded following the bid (10.00).
struct SellUi : ChainUi {
    Instrument call;
    explicit SellUi(bool wrapped = false) : ChainUi(false, wrapped) { call = contract(2, true); }
    // The broker's position in the call (negative: short), once the service has it.
    void hold(double qty) {
        u.broker->set_position(call.code, qty, 2.00, 100, true);
        REQUIRE(wait_for([&] { return u.svc->position("demo", "DEMO001", call.code) == std::optional<double>(qty); }));
        spin(20);
    }
    void load_bid() {
        click(2, true, ui::ChainField::Bid);
        REQUIRE(wait_for([&] { return qt()->form()->contract().has_value(); }));
        spin(20);
    }
    // SELL as it is once the panel has looked again (positions have no signal of their own: the panel's 1 s timer).
    bool sell_becomes(bool enabled) { return wait_for([&] { return qt()->sell_button()->isEnabled() == enabled; }, 3000); }
    QString sell_why() const { return qt()->sell_button()->toolTip(); }
    // A sell of the call sent from elsewhere (as from the full ticket), above the market: it works and doesn't fill.
    orders::SubmitResult other_sell(double qty, double price = 10.50) {
        auto d = qt()->draft(market::Side::Sell);
        d.request.quantity = qty;
        d.request.type = market::OrderType::Limit;
        d.request.limit_price = price;
        QVector<orders::Issue> list;
        auto c = u.svc->confirm(d, {}, &list);
        REQUIRE(c);
        return u.svc->submit(*c);
    }
    const orders::TrackedOrder& order(const QString& ref) const {
        const auto* o = u.svc->order(ref);
        REQUIRE(o);
        return *o;
    }
    double available() const { return u.svc->available_to_close("demo", "DEMO001", call.code); }
};

}  // namespace

TEST_CASE("Quick Trade sells only what is held", "[trading][ui][quicktrade][sell]") {
    SellUi c;
    auto* qt = c.qt();
    SECTION("held 5, sell 5: sent, as a close") {
        c.hold(5);
        c.load_bid();
        qt->quantity_box()->setValue(5);
        REQUIRE(c.sell_becomes(true));
        c.answer(true);
        qt->sell_button()->click();
        REQUIRE(wait_for([&] { return c.last_order() != nullptr; }));
        const auto& r = c.last_order()->request;
        CHECK(r.side == market::Side::Sell);
        CHECK(r.quantity == Catch::Approx(5));
        CHECK(r.limit_price == Catch::Approx(10.00));
        CHECK(r.instrument.id == c.call.id);
        CHECK(r.effect == market::PositionEffect::Close);
        CHECK(c.u.broker->dispatched() == 1);
        CHECK(qt->quantity_box()->value() == 0);
        CHECK(qt->status_text() == "Order sent. Follow it in the Orders panel.");
    }
    SECTION("held 5, sell 6: off") {
        c.hold(5);
        c.load_bid();
        qt->quantity_box()->setValue(6);
        REQUIRE(c.sell_becomes(false));
        CHECK(c.sell_why() == "Sell is off: qty 6 is more than the 5 you hold.");
        CHECK(qt->status_text() == "Sell is off: qty 6 is more than the 5 you hold.");
        CHECK(qt->buy_button()->isEnabled());
        qt->quantity_box()->setValue(5);
        CHECK(c.sell_becomes(true));
        CHECK(c.orders() == 0);
        CHECK(c.u.broker->dispatched() == 0);
    }
    SECTION("held 5, 2 in working sells, sell 4: off, 3 available") {
        c.hold(5);
        c.load_bid();
        const auto other = c.other_sell(2);
        REQUIRE(other.sent);
        REQUIRE(wait_for([&] { return c.order(other.order_ref).state == market::OrderState::Working; }));
        qt->quantity_box()->setValue(4);
        REQUIRE(c.sell_becomes(false));
        CHECK(c.sell_why() == "Sell is off: 3 available (5 held, 2 in other sells).");
        CHECK(qt->status_text() == "Sell is off: 3 available (5 held, 2 in other sells).");
        CHECK(qt->held_label()->text() == "5 · 2 in other sells");
        qt->quantity_box()->setValue(3);
        CHECK(c.sell_becomes(true));
        CHECK(c.orders() == 1);  // only the other one
        CHECK(c.u.broker->dispatched() == 1);
    }
    SECTION("nothing held: off, without a word") {
        REQUIRE(wait_for([&] { return c.u.svc->positions_complete("demo"); }));
        c.load_bid();
        REQUIRE(c.sell_becomes(false));
        CHECK(c.sell_why() == "Sell is off: nothing held.");
        CHECK_FALSE(qt->status_text().contains("Sell is off"));  // nothing to say on the line: there is nothing to sell
        CHECK(qt->buy_button()->isEnabled());
        CHECK(c.orders() == 0);
        CHECK(c.u.broker->dispatched() == 0);
    }
    SECTION("short 3: off") {
        c.hold(-3);
        c.load_bid();
        qt->quantity_box()->setValue(3);
        REQUIRE(c.sell_becomes(false));
        CHECK(c.sell_why() == "Sell is off: the position is short. Quick Trade sells only what is held.");
        CHECK(c.orders() == 0);
        CHECK(c.u.broker->dispatched() == 0);
    }
    SECTION("positions not loaded: off") {
        c.hold(5);
        c.load_bid();
        REQUIRE(c.sell_becomes(true));
        c.u.broker->publish_positions_incomplete();
        REQUIRE(c.sell_becomes(false));
        CHECK(c.sell_why() == "Sell is off: positions loading.");
        CHECK(qt->held_label()->text() == "Positions loading");
        CHECK(c.orders() == 0);
        CHECK(c.u.broker->dispatched() == 0);
    }
}

// A warning is acknowledged for one side: the same order again (within 5 s) is asked per side, and a tick for the buy never
// lets the sell through (Q3 review).
TEST_CASE("Quick Trade acknowledges a warning for one side only", "[trading][ui][quicktrade][sell]") {
    SellUi c;
    auto* qt = c.qt();
    c.hold(10);
    c.load_bid();
    qt->quantity_box()->setValue(2);
    REQUIRE(c.sell_becomes(true));
    c.answer(true);
    qt->sell_button()->click();
    REQUIRE(wait_for([&] { return c.orders() == 1; }));
    qt->quantity_box()->setValue(2);
    REQUIRE(wait_for([&] { return qt->ack_box(market::Side::Sell, "duplicate") != nullptr; }));
    CHECK(qt->ack_box(market::Side::Buy, "duplicate") == nullptr);
    CHECK(qt->ack_box(market::Side::Sell, "duplicate")->text() == "Sell again");
    CHECK_FALSE(qt->sell_button()->isEnabled());
    CHECK(qt->buy_button()->isEnabled());
    CHECK(qt->status_text() == "Sell: The same order was just sent. Send it again?");  // the buy has no such warning
    // The buy at the same price, then the same quantity again: both sides ask.
    c.answer(true);
    qt->buy_button()->click();
    REQUIRE(wait_for([&] { return c.orders() == 2; }));
    qt->quantity_box()->setValue(2);
    REQUIRE(wait_for([&] { return qt->ack_box(market::Side::Buy, "duplicate") && qt->ack_box(market::Side::Sell, "duplicate"); }));
    CHECK(qt->status_text() == "The same order was just sent. Send it again?");  // both sides have it: one line
    CHECK(qt->ack_box(market::Side::Buy, "duplicate")->text() == "Buy again");
    CHECK(qt->ack_box(market::Side::Buy, "duplicate")->isVisible());
    CHECK(qt->ack_box(market::Side::Sell, "duplicate")->isVisible());
    // The boxes go under the line, one under the other, inside the panel: beside the line they'd squeeze its text.
    {
        auto* buy_box = qt->ack_box(market::Side::Buy, "duplicate");
        auto* sell_box = qt->ack_box(market::Side::Sell, "duplicate");
        REQUIRE(buy_box->parentWidget() == qt->status_label()->parentWidget());
        CHECK(buy_box->geometry().top() > qt->status_label()->geometry().bottom());
        CHECK(sell_box->geometry().top() > qt->status_label()->geometry().bottom());
        CHECK_FALSE(buy_box->geometry().intersects(sell_box->geometry()));
        for (auto* box : {buy_box, sell_box}) CHECK(box->mapTo(qt, QPoint(box->width(), 0)).x() <= qt->width());
    }
    CHECK_FALSE(qt->buy_button()->isEnabled());
    CHECK_FALSE(qt->sell_button()->isEnabled());
    qt->ack_box(market::Side::Buy, "duplicate")->setChecked(true);
    spin(20);
    CHECK(qt->buy_button()->isEnabled());
    CHECK_FALSE(qt->sell_button()->isEnabled());  // the tick was for the buy
    CHECK(c.sell_why() == "The same order was just sent. Send it again?");
    CHECK(c.orders() == 2);
    CHECK(c.u.broker->dispatched() == 2);
}

TEST_CASE("Quick Trade's status line names the side when only one side is refused", "[trading][ui][quicktrade][sell]") {
    SellUi c;
    auto* qt = c.qt();
    c.hold(20);
    c.load_bid();
    qt->quantity_box()->setValue(20);  // a close skips the order limits; a buy of 20 is over them
    REQUIRE(c.sell_becomes(true));
    CHECK_FALSE(qt->buy_button()->isEnabled());
    CHECK(qt->status_text().startsWith("Buy: "));
    CHECK(qt->status_text().contains("limit"));
    qt->quantity_box()->setValue(21);  // now the sell is off too, and only the buy is validated: no side named
    REQUIRE(c.sell_becomes(false));
    CHECK_FALSE(qt->status_text().startsWith("Buy: "));
    CHECK(qt->status_text().contains("limit"));
}

TEST_CASE("Quick Trade values a held contract at the bid for a Market order", "[trading][ui][quicktrade][sell]") {
    SellUi c;
    auto* qt = c.qt();
    c.load_bid();
    qt->quantity_box()->setValue(1);
    qt->market_button()->click();
    spin(20);
    const auto ask = c.u.svc->estimate_price(c.call, market::Side::Buy);
    const auto bid = c.u.svc->estimate_price(c.call, market::Side::Sell);
    REQUIRE(ask);
    REQUIRE(bid);
    REQUIRE(*ask != Catch::Approx(*bid));
    CHECK(qt->cost_label()->text() == fmt::money(*ask * 100));  // nothing held: a cost, at the ask
    c.hold(5);
    REQUIRE(wait_for([&] { return qt->cost_label()->text() == fmt::money(*bid * 100); }, 3000));  // held: a value, at the bid
}

// The second of the three checks: SELL was on until a moment ago and the panel hasn't looked again yet (the hub delivers
// on the next turn of the event loop; the service reads the new list at once).
TEST_CASE("pressing a SELL that is out of date sends nothing and turns it off", "[trading][ui][quicktrade][sell]") {
    SellUi c;
    auto* qt = c.qt();
    c.hold(5);
    c.load_bid();
    qt->quantity_box()->setValue(5);
    REQUIRE(c.sell_becomes(true));
    c.answer(true);
    SECTION("the position closed") {
        c.u.broker->set_position(c.call.code, 0, 0, 100, true);
        REQUIRE(c.u.svc->position("demo", "DEMO001", c.call.code) == std::optional<double>(0));
        REQUIRE(qt->sell_button()->isEnabled());  // not yet looked again
        qt->sell_button()->click();
        CHECK(c.sell_why() == "Sell is off: nothing held.");
    }
    SECTION("the list became incomplete") {
        c.u.broker->publish_positions_incomplete();
        REQUIRE_FALSE(c.u.svc->positions_complete("demo"));
        REQUIRE(qt->sell_button()->isEnabled());
        qt->sell_button()->click();
        CHECK(c.sell_why() == "Sell is off: positions loading.");
        CHECK(qt->status_text() == "Sell is off: positions loading.");
    }
    CHECK(c.dialogs == 0);
    CHECK_FALSE(qt->sell_button()->isEnabled());  // at once, not on the next second
    CHECK(c.orders() == 0);
    CHECK(c.u.broker->dispatched() == 0);
}

TEST_CASE("Quick Trade's SELL follows a position change at once", "[trading][ui][quicktrade][sell]") {
    SellUi c;
    auto* qt = c.qt();
    c.hold(5);
    c.load_bid();
    qt->quantity_box()->setValue(5);
    REQUIRE(c.sell_becomes(true));
    c.u.broker->set_position(c.call.code, 3, 2.00, 100, true);
    spin(20);  // well inside the panel's 1 s timer
    CHECK_FALSE(qt->sell_button()->isEnabled());
    CHECK(c.sell_why() == "Sell is off: qty 5 is more than the 3 you hold.");
    CHECK(qt->held_label()->text() == "3 contracts");
}

TEST_CASE("a sell placed elsewhere or the position closed while Quick Trade's confirmation is open: nothing is transmitted",
          "[trading][ui][quicktrade][sell]") {
    SellUi c;
    auto* qt = c.qt();
    c.hold(5);
    c.load_bid();
    qt->quantity_box()->setValue(5);
    REQUIRE(c.sell_becomes(true));
    SECTION("a working sell for 5 arrives") {
        QString other;
        c.answer(true, [&](ui::OrderConfirmDialog*) {
            const auto r = c.other_sell(5);
            REQUIRE(r.sent);
            other = r.order_ref;
            wait_for([&] { return c.available() == 0; });
        });
        qt->sell_button()->click();
        CHECK(c.in_exec == 1);  // the change came while the dialog was open
        spin(50);
        CHECK(c.dialogs == 1);
        REQUIRE(c.orders() == 1);  // only the other one
        CHECK(c.last_order()->order_ref == other);
        CHECK(c.u.broker->dispatched() == 1);
        CHECK(qt->status_text() == "Sell is off: 0 available (5 held, 5 in other sells). Nothing was transmitted.");
    }
    SECTION("the position is closed elsewhere") {
        c.answer(true, [&](ui::OrderConfirmDialog*) {
            c.u.broker->set_position(c.call.code, 0, 0, 100, true);
            wait_for([&] { return c.u.svc->position("demo", "DEMO001", c.call.code) == std::optional<double>(0); });
        });
        qt->sell_button()->click();
        CHECK(c.in_exec == 1);  // the change came while the dialog was open
        spin(50);
        CHECK(c.dialogs == 1);
        CHECK(c.orders() == 0);
        CHECK(c.u.broker->dispatched() == 0);
        CHECK(qt->status_text() == "Sell is off: nothing held. Nothing was transmitted.");
    }
}

// The rows from "pending" down run through OrderService over the demo router, with its connection generation and position
// publishes driven by the test: the numbers are the service's, not the panel's.
TEST_CASE("Quick Trade's sell nets pending, Unknown and late-filled sells through the order service", "[trading][ui][quicktrade][sell][router]") {
    SellUi c;
    auto* qt = c.qt();
    c.hold(5);
    c.load_bid();
    bool unknown = false;
    SECTION("a sell for 2 sent and not yet acknowledged") {
        demo::DemoBroker::Faults f;
        f.hold_dispatch = true;  // the router has it and hasn't answered
        c.u.broker->set_faults(f);
        const auto other = c.other_sell(2);
        REQUIRE(other.sent);
        REQUIRE(c.order(other.order_ref).state == market::OrderState::Submitting);
        CHECK(c.available() == 3);
    }
    SECTION("an unresolved Unknown sell for 2") {
        // The router must write the order within most of this wait, which starts before the journal's commit: 200 ms was too
        // short for a slow disk.
        c.u.svc->set_ack_timeout_ms(1500);
        demo::DemoBroker::Faults f;
        f.drop_acks = true;  // sent, never reported
        c.u.broker->set_faults(f);
        const auto other = c.other_sell(2);
        REQUIRE(other.sent);
        REQUIRE(wait_for([&] { return c.order(other.order_ref).state == market::OrderState::Unknown; }));
        CHECK(c.available() == 3);
        unknown = true;
    }
    SECTION("a sell fill for 2 received after the position list's time") {
        const auto other = c.other_sell(2);
        REQUIRE(other.sent);
        REQUIRE(wait_for([&] { return c.order(other.order_ref).state == market::OrderState::Working; }));
        const auto& o = c.order(other.order_ref);
        // The broker reports the fill; its positions still say 5 (they lag the executions).
        market::Execution x;
        x.account = "DEMO001";
        x.exec_id = "qt.sell.01";
        x.symbol = c.call.code;
        x.side = market::Side::Sell;
        x.qty = 2;
        x.price = 10.50;
        x.time = QDateTime::currentMSecsSinceEpoch() + 50;
        x.received = x.time;
        x.broker_order_id = o.broker_order_id;
        x.perm_ref = o.perm_ref;
        c.u.hub.publish(market::ExecutionsTopic{"demo"}, x);
        market::OrderUpdate done;
        done.handle = {"demo", other.order_ref, o.broker_order_id};
        done.state = market::OrderState::Filled;
        done.account = "DEMO001";
        done.source = "order_status";
        done.app_owned = true;
        done.time = x.time;
        done.filled = 2;
        c.u.hub.publish(market::OrdersTopic{"demo"}, done);
        REQUIRE(wait_for([&] { return c.order(other.order_ref).state == market::OrderState::Filled; }));
        CHECK(c.u.svc->position("demo", "DEMO001", c.call.code) == std::optional<double>(5));
        CHECK(c.available() == 3);
    }
    qt->quantity_box()->setValue(4);
    REQUIRE(c.sell_becomes(false));
    CHECK(c.sell_why() == "Sell is off: 3 available (5 held, 2 in other sells).");
    CHECK(c.orders() == 1);  // only the other one
    qt->quantity_box()->setValue(3);
    if (unknown) {
        // Within what is available, but the service refuses any sell of the contract while an earlier one is Unknown.
        REQUIRE(wait_for([&] { return c.sell_why().contains("is Unknown"); }, 3000));
        CHECK_FALSE(qt->sell_button()->isEnabled());
    } else {
        CHECK(c.sell_becomes(true));
    }
}

TEST_CASE("after a reconnect Quick Trade's sell waits for a position list of the new connection", "[trading][ui][quicktrade][sell][router]") {
    SellUi c(true);  // the service trades through a router whose connection generation the test moves
    auto* qt = c.qt();
    c.hold(5);
    c.load_bid();
    qt->quantity_box()->setValue(5);
    REQUIRE(c.sell_becomes(true));
    SECTION("the old complete list is still the hub's last value: positions loading, then a new list") {
        c.u.hold->bump = 1;  // a new connection; nothing new published yet
        CHECK_FALSE(c.u.svc->positions_complete("demo"));
        CHECK_FALSE(c.u.svc->position("demo", "DEMO001", c.call.code).has_value());
        REQUIRE(c.sell_becomes(false));
        CHECK(c.sell_why() == "Sell is off: positions loading.");
        CHECK(qt->held_label()->text() == "Positions loading");
        // A complete list for the new connection.
        market::PositionList list;
        list.complete = true;
        list.generation = c.u.hold->connection_generation();
        list.time = QDateTime::currentMSecsSinceEpoch();
        market::Position p;
        p.account = "DEMO001";
        p.symbol = c.call.code;
        p.kind = InstrumentKind::Option;
        p.qty = 5;
        p.avg_cost = 2.00;
        p.multiplier = 100;
        p.currency = "USD";
        p.time = list.time;
        list.positions.push_back(p);
        c.u.hub.publish(market::PositionsTopic{"demo"}, list);
        REQUIRE(wait_for([&] { return c.u.svc->positions_complete("demo"); }));
        CHECK(c.sell_becomes(true));
        CHECK(c.sell_why().isEmpty());
        CHECK(c.orders() == 0);
        CHECK(c.u.broker->dispatched() == 0);
    }
    SECTION("a reconnect while the confirmation is open: nothing is transmitted") {
        c.answer(true, [&](ui::OrderConfirmDialog*) { c.u.hold->bump = 1; });
        qt->sell_button()->click();
        CHECK(c.in_exec == 1);  // the change came while the dialog was open
        spin(50);
        CHECK(c.dialogs == 1);
        CHECK(c.orders() == 0);
        CHECK(c.u.broker->dispatched() == 0);
        CHECK(qt->status_text() == "Sell is off: positions loading. Nothing was transmitted.");
    }
    SECTION("a reconnect and the new connection's complete list, both while the confirmation is open: the service refuses") {
        // The panel's own rule passes on the new list; only the service's connection check stops the order.
        c.answer(true, [&](ui::OrderConfirmDialog*) {
            c.u.hold->bump = 1;
            market::PositionList list;
            list.complete = true;
            list.generation = c.u.hold->connection_generation();
            list.time = QDateTime::currentMSecsSinceEpoch();
            market::Position p;
            p.account = "DEMO001";
            p.symbol = c.call.code;
            p.kind = InstrumentKind::Option;
            p.qty = 5;
            p.avg_cost = 2.00;
            p.multiplier = 100;
            p.currency = "USD";
            p.time = list.time;
            list.positions.push_back(p);
            c.u.hub.publish(market::PositionsTopic{"demo"}, list);
            REQUIRE(c.u.svc->positions_complete("demo"));
            REQUIRE(c.available() == 5);
        });
        qt->sell_button()->click();
        CHECK(c.in_exec == 1);
        spin(50);
        CHECK(c.dialogs == 1);
        CHECK(c.orders() == 0);
        CHECK(c.u.broker->dispatched() == 0);
        CHECK(qt->status_text().contains("connection changed"));
    }
}

TEST_CASE("a close confirmed by Quick Trade is refused at the router's last look when the position or the orders change",
          "[trading][ui][quicktrade][sell][router]") {
    SellUi c;
    auto* qt = c.qt();
    c.hold(5);
    c.load_bid();
    qt->quantity_box()->setValue(5);
    REQUIRE(c.sell_becomes(true));
    demo::DemoBroker::Faults f;
    f.delay_dispatch_ms = 300;  // the op waits at the router after submit hands it over
    c.u.broker->set_faults(f);
    c.answer(true);
    qt->sell_button()->click();
    REQUIRE(c.orders() == 1);
    const QString ref = c.last_order()->order_ref;
    CHECK(c.last_order()->request.effect == market::PositionEffect::Close);
    REQUIRE(c.order(ref).state == market::OrderState::Submitting);
    SECTION("the position changes") {
        c.u.broker->set_position(c.call.code, 3, 2.00, 100, true);
        REQUIRE(wait_for([&] { return c.order(ref).state != market::OrderState::Submitting; }, 3000));
        CHECK(c.u.broker->dispatched() == 0);
    }
    SECTION("another order") {
        auto d = qt->draft(market::Side::Buy);
        d.request.quantity = 1;
        d.request.limit_price = 9.00;
        QVector<orders::Issue> list;
        auto conf = c.u.svc->confirm(d, {}, &list);
        REQUIRE(conf);
        REQUIRE(c.u.svc->submit(*conf).sent);
    }
    REQUIRE(wait_for([&] { return c.order(ref).state != market::OrderState::Submitting; }, 3000));
    CHECK(c.order(ref).state == market::OrderState::Rejected);
    CHECK(c.order(ref).message.contains("changed while it waited"));
    CHECK(c.order(ref).broker_order_id.isEmpty());  // the broker never took it
}

// ---------------------------------------------------------------- Quick Trade: polish (Q4)

TEST_CASE("in a narrow window the chain scrolls sideways around Strike instead of squeezing its columns", "[trading][ui][quicktrade][narrow]") {
    ChainUi c;
    auto* view = c.p->view();
    auto* qt = c.qt();
    c.load_call_ask();
    // Wide: every column fits at its minimum, so they stretch. The minimum follows the font, so the width is worked out
    // rather than fixed (1500 px left the view 1100 px for 15 columns of 88 on Windows' fonts).
    auto* hh = view->horizontalHeader();
    const int besides = c.p->width() - view->viewport()->width();
    const int wide = std::max(1500, besides + hh->minimumSectionSize() * c.p->model()->columnCount() + 40);
    c.p->resize(wide, 420);
    spin(50);
    REQUIRE(view->horizontalScrollBar()->maximum() == 0);
    c.p->resize(640, 420);
    spin(50);
    for (int col = 0; col < c.p->model()->columnCount(); ++col) CHECK(hh->sectionSize(col) >= hh->minimumSectionSize());
    CHECK(hh->minimumSectionSize() >= view->fontMetrics().horizontalAdvance("00,000"));
    CHECK(view->horizontalScrollBar()->maximum() > 0);
    const QRect strike = view->visualRect(c.p->model()->index(0, c.p->model()->strike_column()));
    CHECK(strike.left() >= 0);
    CHECK(strike.right() <= view->viewport()->width());
    // The panel keeps its width and stays whole in the window.
    CHECK(qt->mapTo(c.p.get(), QPoint(qt->width(), 0)).x() <= c.p->width());
    CHECK(qt->buy_button()->isVisibleTo(c.p.get()));
    CHECK(qt->sell_button()->geometry().right() <= qt->width());
    c.p->resize(wide, 420);
    spin(50);
    CHECK(view->horizontalScrollBar()->maximum() == 0);
}

TEST_CASE("Tab goes through Quick Trade's fields in reading order, then BUY and SELL", "[trading][ui][quicktrade][keyboard]") {
    ChainUi c;
    auto* qt = c.qt();
    c.load_call_ask();
    const QList<QWidget*> expected = {qt->account_box(), qt->quantity_box(), qt->price_box(), qt->price_mode_box(),
                                      qt->limit_button(), qt->market_button(), qt->buy_button(), qt->sell_button()};
    QList<QWidget*> seen;
    QWidget* w = qt->account_box();
    for (int i = 0; i < 200 && seen.size() < expected.size(); ++i, w = w->nextInFocusChain())
        if (expected.contains(w) && !seen.contains(w)) seen << w;
    CHECK(seen == expected);
    for (auto* step : qt->findChildren<QToolButton*>()) CHECK(step->focusPolicy() == Qt::NoFocus);  // the arrow keys step
}

TEST_CASE("Quick Trade grows with the font and its text still fits", "[trading][ui][quicktrade][font]") {
    auto fits = [](ui::QuickTradePanel* qt) {
        for (auto* l : qt->findChildren<QLabel*>())
            if (l->isVisibleTo(qt) && !l->wordWrap() && !l->text().isEmpty()) {
                INFO(l->objectName().toStdString() << ": " << l->text().toStdString());
                CHECK(l->minimumSizeHint().width() <= l->width());
            }
        for (auto* b : qt->findChildren<QPushButton*>()) {
            INFO(b->text().toStdString());
            CHECK(b->minimumSizeHint().width() <= b->width());
        }
        for (auto* box : qt->findChildren<QComboBox*>())  // a hidden box (TP / SL's basis while it is off) isn't laid out
            if (box->isVisibleTo(qt)) CHECK(box->minimumSizeHint().width() <= box->width());
    };
    int normal = 0;
    {
        ChainUi c;
        c.load_call_ask();
        spin(50);
        normal = c.qt()->width();
        fits(c.qt());
    }
    const QFont font = qApp->font();
    QFont big = font;
    big.setPointSizeF(font.pointSizeF() * 1.5);
    qApp->setFont(big);
    {
        ChainUi c;
        c.p->resize(1500, 600);
        c.load_call_ask();
        spin(50);
        // The panel is as wide as its rows need (frames, arrows and margins don't grow with the font): wider, and whole.
        CHECK(c.qt()->width() > normal);
        CHECK(c.qt()->width() == c.qt()->minimumSizeHint().width());
        fits(c.qt());
    }
    qApp->setFont(font);
}

TEST_CASE("in a short dock Quick Trade scrolls instead of squeezing its rows", "[trading][ui][quicktrade][narrow]") {
    ChainUi c;
    auto* qt = c.qt();
    c.load_call_ask();
    c.p->resize(1500, 220);  // shorter than the panel
    spin(50);
    CHECK(qt->height() >= qt->minimumSizeHint().height());
    for (QWidget* w : {static_cast<QWidget*>(qt->quantity_box()), static_cast<QWidget*>(qt->price_box()),
                       static_cast<QWidget*>(qt->buy_button()), static_cast<QWidget*>(qt->sell_button())})
        CHECK(w->height() >= w->minimumSizeHint().height());
    auto* area = qobject_cast<QScrollArea*>(qt->parentWidget()->parentWidget());
    REQUIRE(area);
    CHECK(area->verticalScrollBar()->isVisible());
    CHECK(area->width() >= qt->width() + area->verticalScrollBar()->width());  // the bar doesn't cover the panel
    c.p->resize(1500, 600);
    spin(50);
    CHECK_FALSE(area->verticalScrollBar()->isVisible());
    CHECK(area->width() == qt->width());
}

TEST_CASE("with TP / SL on in a narrow, short window Quick Trade stays whole and scrolls to its buttons", "[trading][ui][quicktrade][tpsl][narrow]") {
    ChainUi c;
    auto* view = c.p->view();
    auto* qt = c.qt();
    c.load_call_ask();
    c.p->resize(640, 260);
    spin(50);
    const int off = qt->width();
    qt->set_tpsl(true);
    spin(50);
    REQUIRE(qt->tp_box()->isVisibleTo(qt));
    auto* area = qobject_cast<QScrollArea*>(qt->parentWidget()->parentWidget());
    REQUIRE(area);
    auto* bar = area->verticalScrollBar();
    CHECK(bar->isVisible());
    CHECK(qt->width() == qt->minimumSizeHint().width());
    CHECK(area->width() >= qt->width() + bar->width());
    CHECK(area->mapTo(c.p.get(), QPoint(area->width(), 0)).x() <= c.p->width());  // whole in the window
    for (QWidget* w : {static_cast<QWidget*>(qt->tp_box()), static_cast<QWidget*>(qt->sl_box()), static_cast<QWidget*>(qt->buy_button()),
                       static_cast<QWidget*>(qt->sell_button())}) {
        CHECK(w->height() >= w->minimumSizeHint().height());
        CHECK(w->mapTo(qt, QPoint(w->width(), 0)).x() <= qt->width());
    }
    // Every row can be scrolled to, BUY and the text under it included.
    CHECK(bar->maximum() >= qt->height() - area->viewport()->height());
    area->ensureWidgetVisible(qt->buy_button());
    CHECK(area->viewport()->rect().contains(QRect(qt->buy_button()->mapTo(area->viewport(), QPoint(0, 0)), qt->buy_button()->size())));
    // The chain keeps Strike in what is left of the window.
    const QRect strike = view->visualRect(c.p->model()->index(0, c.p->model()->strike_column()));
    CHECK(strike.left() >= 0);
    CHECK(strike.right() <= view->viewport()->width());
    // Off again: the panel gives the room back.
    qt->set_tpsl(false);
    spin(50);
    CHECK(qt->width() == off);
}

TEST_CASE("Quick Trade's boxes hold a price of 999.99 and the panel is no wider than its rows", "[trading][ui][quicktrade][narrow]") {
    ChainUi c;
    auto* qt = c.qt();
    c.load_call_ask();
    spin(50);
    auto* price = qt->price_box();
    auto* edit = price->findChild<QLineEdit*>();
    REQUIRE(edit);
    // QLineEdit scrolls the text once it, a pixel for rounding and the cursor don't fit inside its 2 px margins.
    auto whole = [&](const QString& text) {
        INFO(text.toStdString() << " in " << edit->width() << " px");
        CHECK(edit->width() - 4 >= qRound(QFontMetricsF(edit->font()).horizontalAdvance(text)) + 1 + 1);
    };
    const int w999 = price->width_for("999.99");
    CHECK(price->width() == w999);
    CHECK(qt->quantity_box()->width() == w999);  // the same width, so the rows line up; 9999 fits in it
    whole("999.99");
    CHECK(w999 < edit->fontMetrics().horizontalAdvance("999.99") * 2);
    CHECK(qt->width() == qt->minimumSizeHint().width());  // as narrow as its widest row
    const int inner = qt->contentsRect().width() - qt->layout()->contentsMargins().left() - qt->layout()->contentsMargins().right();
    CHECK(std::abs(qt->buy_button()->width() - qt->sell_button()->width()) <= 1);  // BUY and SELL share the row
    CHECK(qt->buy_button()->width() < inner / 2 + 1);
    // A price over 999.99 widens the boxes and the panel while it shows, so the text never hides the value.
    const int narrow = qt->width();
    price->setValue(1234.55);
    spin(50);
    CHECK(price->width() == price->width_for(price->text()));
    CHECK(price->width() > w999);
    CHECK(qt->quantity_box()->width() == price->width());
    whole(price->text());
    CHECK(qt->width() > narrow);
    CHECK(qt->width() == qt->minimumSizeHint().width());
    auto* area = qobject_cast<QScrollArea*>(qt->parentWidget()->parentWidget());
    REQUIRE(area);
    CHECK(area->width() == qt->width());  // the chain makes room
    price->setValue(18.80);
    spin(50);
    CHECK(price->width() == w999);
    CHECK(qt->width() == narrow);
    // Typed, before it is committed: the box widens as the text grows.
    type_into(price, "4321.05");
    CHECK(edit->text() == "4321.05");
    CHECK(price->value() == Catch::Approx(18.80));  // not taken yet
    whole(edit->text());
    type_into(price, "18.80");
    spin(50);
    CHECK(price->width() == w999);
    // The account box shows the account alone (the badge says PAPER); its list and tooltip keep the whole text.
    auto* box = qt->account_box();
    REQUIRE(box->currentIndex() >= 0);
    CHECK(box->currentText().endsWith(" · PAPER"));
    CHECK(box->toolTip().contains(box->currentText()));
    CHECK(box->width() < box->fontMetrics().horizontalAdvance(box->currentText()) + 20);
    CHECK(box->width() >= box->fontMetrics().horizontalAdvance(box->currentText().section(" · ", 0, 0)));
    // An account that arrives after the box was laid out with none still fits: as when the broker connects after the
    // window opens (the box was cut to the width of "Account").
    c.u.broker->stop();
    REQUIRE(wait_for([&] { return box->count() == 0; }));
    box->updateGeometry();
    spin(50);
    c.u.broker->start();
    REQUIRE(wait_for([&] { return box->count() == 1; }));
    spin(50);
    CHECK(box->width() >= box->minimumSizeHint().width());
    CHECK(qt->width() == qt->minimumSizeHint().width());
}
