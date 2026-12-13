// SPDX-License-Identifier: Apache-2.0
// SWA tests: the trading UI (docs/ib-alpaca-trading-plan.md, Phase 8 items 5 and 6) over the demo broker: the
// order ticket and its confirmation, the chain's double-click entry, the Orders panel, Settings → Trading and the
// main window's Orders window and Unknown segment. Synthetic only.
#include <DockWidget.h>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QTabBar>
#include <QTableView>

#include "demo/demo_broker.hpp"
#include "market/symbology.hpp"
#include "options/options.hpp"
#include "test_support.hpp"
#include "trading/journal.hpp"
#include "trading/order_service.hpp"
#include "ui/dialogs.hpp"
#include "ui/main_window.hpp"
#include "ui/option_chain.hpp"
#include "ui/order_ticket.hpp"
#include "ui/orders_panel.hpp"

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
    std::unique_ptr<ui::OrderTicket> ticket;
    ui::AppContext ctx;
    Instrument aaa;
    double bid{10.00}, ask{10.05};

    explicit TradeUi(demo::DemoBroker::Options o = {}, bool with_router = true) {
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
            svc->add_router(broker.get());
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

TEST_CASE("double-clicking Ask in the chain opens a Buy ticket at the ask, Bid a Sell at the bid", "[trading][ui]") {
    TradeUi u;
    REQUIRE(ui::trading_available(u.ctx));
    ui::OptionChainPanel p(u.ctx);
    p.resize(1000, 500);
    p.show();
    p.follow(u.aaa);
    REQUIRE(wait_for([&] { return u.chain.rows().size() == 5; }));
    auto* m = p.model();
    const int row = 2;  // strike 100
    const Instrument call = u.chain.rows()[row].call;
    hub::OptionTick t;
    t.instrument = call.id;
    t.bid = {1.10, QDateTime::currentMSecsSinceEpoch(), hub::FieldOrigin::Stream};
    t.ask = {1.20, QDateTime::currentMSecsSinceEpoch(), hub::FieldOrigin::Stream};
    u.hub.publish(hub::OptionTickTopic{call.id}, t);
    REQUIRE(wait_for([&] { return u.chain.rows()[row].call_tick.ask.valid(); }));
    int ask_col = -1, bid_col = -1;
    for (int c = 0; c < m->strike_column(); ++c) {
        if (m->field_at(c) == ui::ChainField::Ask) ask_col = c;
        if (m->field_at(c) == ui::ChainField::Bid) bid_col = c;
    }
    REQUIRE(ask_col >= 0);
    Q_EMIT p.view()->doubleClicked(m->index(row, ask_col));
    REQUIRE(u.ticket->isVisible());
    CHECK(u.ticket->instrument().id == call.id);
    CHECK(u.ticket->side_box()->currentData().toInt() == int(market::Side::Buy));
    CHECK(u.ticket->limit_box()->value() == Catch::Approx(1.20));
    REQUIRE(wait_for([&] { return u.ticket->contract_resolved(); }));
    // The ticket holds its own demand while open.
    CHECK(u.hub.demand_priority("snapshot", QString::number(call.id)) == hub::TicketDemand);
    // Bid: the same ticket, reused, now a Sell at the bid.
    Q_EMIT p.view()->doubleClicked(m->index(row, bid_col));
    CHECK(u.ticket->side_box()->currentData().toInt() == int(market::Side::Sell));
    CHECK(u.ticket->limit_box()->value() == Catch::Approx(1.10));
    u.ticket->close();
    CHECK(u.hub.demand_priority("optiontick", QString::number(call.id)) != hub::TicketDemand);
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
    CHECK(u.ticket->position_label()->text().contains("opens"));
    // The checks come from OrderService, with passes listed.
    const auto& issues = u.ticket->issues();
    CHECK(std::any_of(issues.begin(), issues.end(), [](const orders::Issue& i) { return i.level == orders::Issue::Pass; }));
    CHECK_FALSE(orders::blocks(issues, {}));

    u.ticket->preview_button()->click();
    REQUIRE(wait_for([&] { return !u.ticket->preview_label()->text().startsWith("Asking"); }));
    CHECK(u.ticket->preview_label()->text().contains("Estimated cost"));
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
        CHECK(u.ticket->position_label()->text().contains("closes"));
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
        CHECK(u.ticket->status_label()->text().contains("Amendment sent"));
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

TEST_CASE("the ticket acknowledges warnings and links refusals to Settings → Trading", "[trading][ui]") {
    TradeUi u;
    QString opened;
    u.ctx.open_settings = [&](const QString& page) { opened = page; };
    SECTION("a refusal blocks Submit") {
        u.open(ui::TicketRequest::Side::Buy, 600);  // above the 500-share limit
        CHECK_FALSE(u.ticket->submit_button()->isEnabled());
        auto* l = u.ticket->findChild<QLabel*>("issue:limit.quantity");
        REQUIRE(l);
        CHECK(l->text().contains("Settings"));
        Q_EMIT l->linkActivated("trading");
        CHECK(wait_for([&] { return opened == "trading"; }));  // opened after the click returns
    }
    SECTION("the duplicate guard needs an acknowledgement") {
        u.open(ui::TicketRequest::Side::Buy, 1, 9.50);  // works, doesn't fill
        u.submit(true);
        REQUIRE(wait_for([&] { return u.only_order() && u.only_order()->state == market::OrderState::Working; }));
        u.ticket->revalidate();
        auto* ack = u.ticket->ack_box("duplicate");
        REQUIRE(ack);
        CHECK_FALSE(u.ticket->submit_button()->isEnabled());
        ack->setChecked(true);
        spin(20);
        CHECK(u.ticket->submit_button()->isEnabled());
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
    u.ticket->revalidate();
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

TEST_CASE("the Settings link opens Settings after the click returns, so the issue list can change meanwhile", "[trading][ui]") {
    TradeUi u;
    int calls = 0;
    QString opened;
    QPointer<QLabel> label;
    u.ctx.open_settings = [&](const QString& page) {
        ++calls;
        opened = page;
        // What a modal Settings does meanwhile: the ticket revalidates (here with the refusal gone) and deferred
        // deletions run.
        u.ticket->quantity_box()->setValue(1);
        u.ticket->revalidate();
        spin(20);
    };
    u.open(ui::TicketRequest::Side::Buy, 600);  // above the 500-share limit
    label = u.ticket->findChild<QLabel*>("issue:limit.quantity");
    REQUIRE(label);
    Q_EMIT label->linkActivated("trading");
    CHECK(calls == 0);  // not from inside the signal
    REQUIRE(wait_for([&] { return calls == 1; }));
    CHECK(opened == "trading");
    spin(20);
    CHECK_FALSE(label);  // the refusal is gone and its label was released safely
    CHECK(u.ticket->findChild<QLabel*>("issue:limit.quantity") == nullptr);
}

TEST_CASE("capabilities drive the ticket: a replacing broker has no preview", "[trading][ui]") {
    demo::DemoBroker::Options o;
    o.replace_mode = true;
    TradeUi u(o);
    u.open(ui::TicketRequest::Side::Buy, 1);
    CHECK_FALSE(u.ticket->preview_button()->isVisible());
    const auto caps = u.broker->capabilities();
    CHECK(u.ticket->type_box()->count() == caps.order_types.size());
    CHECK(u.ticket->tif_box()->count() == caps.tifs.size());
}

TEST_CASE("an account that leaves the login clears the ticket's account instead of moving to another", "[trading][ui]") {
    TradeUi u;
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
    CHECK(u.ticket->side_box()->currentData().toInt() == int(market::Side::Sell));
    CHECK(u.ticket->quantity_box()->value() == Catch::Approx(7));
    CHECK(u.ticket->limit_box()->value() == Catch::Approx(9.75));
    const auto& issues = u.ticket->issues();
    REQUIRE(issues.size() == 1);
    CHECK(issues.front().level == orders::Issue::Refusal);
    CHECK(issues.front().code == "ticket.account.gone");
    CHECK(u.ticket->findChild<QLabel*>("issue:ticket.account.gone"));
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
    CHECK(u.ticket->findChild<QLabel*>("issue:ticket.account.gone") == nullptr);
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
