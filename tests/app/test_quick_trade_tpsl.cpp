// SPDX-License-Identifier: Apache-2.0
// TP / SL on Quick Trade, QB3 (docs/quick-trade-tpsl-plan.md, decision 0020): the switch and the basis, the two rows and
// their starting levels, following per row, the conversion between the option's price and the underlying's, the status
// line, BUY + TP/SL with its one confirmation, SELL off, the held line, the underlying's lookup at the broker, Settings →
// Trading's three fields, the inverse estimate, and the Orders dock's text for a bracket that doesn't fit together.
// Offscreen, over the demo broker (option-price exits on, and its test-only conditions switch for Stock price); synthetic
// instruments and quotes only.
#include <catch_amalgamated.hpp>

#include <QAbstractItemView>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QKeyEvent>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QStandardItemModel>
#include <QTimer>
#include <QToolButton>
#include <QWheelEvent>

#include <array>
#include <cmath>
#include <map>

#include "demo/demo_broker.hpp"
#include "market/black_scholes.hpp"
#include "market/market.hpp"
#include "market/symbology.hpp"
#include "store/stores.hpp"
#include "test_support.hpp"
#include "trading/journal.hpp"
#include "trading/order_service.hpp"
#include "ui/app_context.hpp"
#include "ui/chart_bracket.hpp"
#include "ui/dialogs.hpp"
#include "ui/option_bracket_draft.hpp"
#include "ui/order_ticket.hpp"
#include "ui/orders_panel.hpp"
#include "ui/quick_trade.hpp"
#include "ui/ui_font.hpp"

using namespace swa;
using namespace swa_test;
using Catch::Approx;
using market::OrderType;
using market::Side;
using orders::Issue;
using ui::TpslBasis;

namespace {

Millis wall() { return QDateTime::currentMSecsSinceEpoch(); }

QString codes_of(const QVector<Issue>& list) {
    QStringList out;
    for (const auto& i : list) out << QString::number(int(i.level)) + ":" + i.code + " " + i.text;
    return out.join(" | ");
}

bool wait_for(const std::function<bool()>& cond, int ms = 3000) {
    for (int waited = 0; waited < ms && !cond(); waited += 10) spin(10);
    return cond();
}

// Forwards to the demo broker, keeps every bracket it is given, and can hold a contract lookup or move the connection.
struct RecRouter final : market::IOrderRouter {
    demo::DemoBroker& inner;
    std::vector<std::array<market::OrderOp, 3>> brackets;
    QString hold_code;  // a lookup of this symbol waits in `held` until the test answers it
    std::vector<std::pair<Instrument, std::function<void(market::BrokerContract)>>> held;
    quint64 bump{0};
    QString fail_code;  // a lookup of this symbol fails, as with the broker briefly away
    int lookups{0};     // lookups of anything but an option
    std::optional<market::BrokerCapabilities> caps;  // in place of the demo broker's
    explicit RecRouter(demo::DemoBroker& b) : inner(b) {}
    QString broker_id() const override { return inner.broker_id(); }
    market::BrokerCapabilities capabilities() const override { return caps ? *caps : inner.capabilities(); }
    void resolve(const Instrument& in, std::function<void(market::BrokerContract)> done) override {
        if (!in.is_option()) ++lookups;
        if (!fail_code.isEmpty() && in.code == fail_code) {
            market::BrokerContract c;
            c.message = "The broker isn't answering.";
            QTimer::singleShot(0, [done = std::move(done), c] { done(c); });
        } else if (!hold_code.isEmpty() && in.code == hold_code) {
            held.emplace_back(in, std::move(done));
        } else {
            inner.resolve(in, std::move(done));
        }
    }
    void release() {
        auto list = std::move(held);
        held.clear();
        for (auto& [in, done] : list) inner.resolve(in, std::move(done));
    }
    void preview(const market::OrderRequest& r, std::function<void(market::OrderPreview)> done) override { inner.preview(r, std::move(done)); }
    quint64 connection_generation() const override { return inner.connection_generation() + bump; }
    QString trading_blocked() const override { return inner.trading_blocked(); }
    void dispatch(const market::OrderOp& op, std::function<void(market::DispatchResult)> done) override { inner.dispatch(op, std::move(done)); }
    void dispatch_bracket(const market::OrderOp& e, const market::OrderOp& tp, const market::OrderOp& sl,
                          std::function<void(QVector<market::DispatchResult>)> done) override {
        brackets.push_back({e, tp, sl});
        inner.dispatch_bracket(e, tp, sl, std::move(done));
    }
    bool mute_reconcile{false};  // a reconcile reads nothing: the demo broker's own view of an order would answer the test's
    void reconcile(std::function<void(market::ReconcileResult)> done) override {
        if (mute_reconcile) done({false, {}, "not asked (test)"});
        else inner.reconcile(std::move(done));
    }
};

demo::DemoBroker::Options both_modes() {
    demo::DemoBroker::Options o;
    o.conditional_exits = true;  // Stock price (B10's exits), a test switch on the demo broker
    return o;
}

// The panel on its own (no chart, no chain window), over the order service and the demo broker: AAA at 100.00 × 100.02,
// its 100 call and put at 4.05 × 4.20, from the demo broker, streaming and fresh unless a test says otherwise.
struct TpslUi {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal{*s.market, SWA_TEST_TZDATA};
    market::InstrumentMaster master{*s.market};
    std::unique_ptr<demo::DemoBroker> broker;
    std::unique_ptr<RecRouter> router;
    std::unique_ptr<orders::OrderJournal> journal;
    std::unique_ptr<orders::OrderService> svc;
    ui::AppContext ctx;
    QString broker_id, account;
    Instrument und, call, put;
    QDate expiry = QDate::currentDate().addDays(35);
    double und_bid{100.00}, und_ask{100.02};
    QString und_provider{"demo"};
    Millis und_age{0};
    bool have_und{true};
    double opt_bid{4.05}, opt_ask{4.20};
    std::map<InstrumentId, std::pair<double, double>> own;  // a contract's own bid and ask
    Millis opt_age{0};
    bool have_opt{true};
    Millis offset{0};  // the order service's clock, ahead of the wall clock by this much
    std::unique_ptr<ui::QuickTradePanel> qt;
    int dialogs{0}, in_exec{0};

    explicit TpslUi(demo::DemoBroker::Options o = both_modes()) {
        o.fill_interval_ms = 0;
        broker_id = o.id;
        account = o.account;
        und = stock("AAA");
        call = option_on(und, 'C', 100);
        put = option_on(und, 'P', 100);
        broker = std::make_unique<demo::DemoBroker>(hub, o);
        broker->set_quote_fn([this](const Instrument& in) -> std::optional<std::pair<double, double>> {
            if (in.code == und.code) return std::pair{und_bid, und_ask};
            if (!in.is_option() || !have_opt) return std::nullopt;
            return bid_ask(in);
        });
        broker->start();
        router = std::make_unique<RecRouter>(*broker);
        journal = std::make_unique<orders::OrderJournal>(*s.user);
        svc = std::make_unique<orders::OrderService>(hub, *journal, s.user.get());
        orders::OrderService::Env env;
        env.now = [this] { return wall() + offset; };
        env.quote = [this](const Instrument& in) { return quote(in); };
        env.regular_session = [](const Instrument&, Millis) { return std::optional<bool>(true); };
        svc->set_env(env);
        svc->add_router(router.get());
        svc->set_account_enabled(broker_id, account, true);
        REQUIRE(wait_for([this] { return svc->paper_of(broker_id, account) == market::PaperFlag::Paper && svc->positions_complete(broker_id); }));
        ctx.hub = &hub;
        ctx.market = s.market.get();
        ctx.user = s.user.get();
        ctx.calendar = &cal;
        ctx.master = &master;
        ctx.orders = svc.get();
        qt = std::make_unique<ui::QuickTradePanel>(ctx);
        qt->resize(420, 760);
        qt->show();
    }
    ~TpslUi() {
        qt.reset();
        svc.reset();
        broker->stop();
    }
    Instrument stock(const QString& code) {
        Instrument in;
        in.code = code;
        in.kind = InstrumentKind::Stock;
        in.id = master.ensure(in);
        return in;
    }
    Instrument option_on(const Instrument& u, QChar right, double strike, QDate when = {}) {
        if (!when.isValid()) when = expiry;
        Instrument in;
        in.code = market::symbology::occ_compact({u.code, when, right, strike});
        in.exchange = "USOPT";
        in.kind = InstrumentKind::Option;
        in.underlying = u.id;
        in.expiry = when;
        in.strike = strike;
        in.right = right;
        in.multiplier = 100;
        in.option_root = u.code;
        in.id = master.ensure(in);
        return in;
    }
    std::pair<double, double> bid_ask(const Instrument& in) const {
        const auto it = own.find(in.id);
        return it != own.end() ? it->second : std::pair{opt_bid, opt_ask};
    }
    std::optional<market::MarketQuote> quote(const Instrument& in) const {
        market::MarketQuote q;
        const Millis now = wall();
        if (in.code == und.code) {
            if (!have_und) return std::nullopt;
            q.bid = und_bid;
            q.ask = und_ask;
            q.last = (und_bid + und_ask) / 2;
            q.bid_time = q.ask_time = q.last_time = now - und_age;
            q.provider = q.quote_provider = und_provider;
        } else {
            if (!in.is_option() || !have_opt) return std::nullopt;
            std::tie(q.bid, q.ask) = bid_ask(in);
            q.last = (q.bid + q.ask) / 2;
            q.bid_time = q.ask_time = q.last_time = now - opt_age;
            q.provider = q.quote_provider = "demo";
        }
        q.stream = true;
        return q;
    }
    // Loads a contract following `f` and waits for its contract at the broker.
    void load(const Instrument& in, ui::Follow f = ui::Follow::Ask) {
        qt->load(in, f);
        REQUIRE(wait_for([&] { return qt->form()->contract().has_value(); }));
        spin(20);
        qt->set_tpsl(qt->tpsl_wanted());  // a refresh, as the panel's timer would
    }
    // TP / SL on, in `b`; Stock price waits for the underlying's contract.
    void on(TpslBasis b = TpslBasis::Premium) {
        qt->set_tpsl(true);
        if (qt->tpsl_basis() != b) REQUIRE(qt->choose_basis(b));
        if (b == TpslBasis::Stock) REQUIRE(wait_for([&] { return qt->underlying_form()->contract().has_value(); }));
        spin(20);
    }
    void on_stock_failed() {
        qt->set_tpsl(true);
        REQUIRE(qt->choose_basis(TpslBasis::Stock));
        REQUIRE(wait_for([&] { return !qt->underlying_form()->contract_message().isEmpty(); }));
    }
    // Ticks every acknowledge box the bracket shows (the stop's quote warning, a stop-limit's).
    void ack_all() {
        for (auto* box : qt->findChildren<QCheckBox*>())
            if (box->objectName().startsWith("ack:") && !box->isChecked()) box->setChecked(true);
        spin(20);
    }
    // Types `v` into a level box as the owner would: the text, then Enter takes it.
    static void type(ui::LadderSpinBox* box, double v) {
        box->setFocus();
        auto* edit = box->findChild<QLineEdit*>();
        REQUIRE(edit);
        edit->selectAll();
        QTest_type(edit, QLocale().toString(v, 'f', box->decimals()));
        box->interpretText();
        box->clearFocus();
        spin(20);
    }
    static void QTest_type(QLineEdit* edit, const QString& text) {
        edit->del();
        for (const QChar ch : text) {
            QKeyEvent press(QEvent::KeyPress, 0, Qt::NoModifier, QString(ch));
            QApplication::sendEvent(edit, &press);
        }
    }
    // The bracket's confirmation: `during` runs while it is open, then Place (or Back).
    void answer(bool place, std::function<void(ui::BracketConfirmDialog*)> during = {}) {
        qt->on_bracket_dialog = [this, place, during](ui::BracketConfirmDialog* d) {
            ++dialogs;
            QTimer::singleShot(0, d, [this, d, place, during] {
                if (d->isVisible()) ++in_exec;
                if (during) during(d);
                QTimer::singleShot(0, d, [d, place] {
                    if (!d->isVisible()) return;
                    if (place) d->place_button()->click();
                    else d->reject();
                });
            });
        };
    }
    QStringList codes() const {
        QStringList out;
        for (const auto& i : qt->issues(Side::Buy)) out << QString::number(int(i.level)) + ":" + i.code;
        return out;
    }
    bool refused(const QString& code) const {
        for (const auto& i : qt->issues(Side::Buy))
            if (i.level == Issue::Refusal && i.code == code) return true;
        return false;
    }
    bool red(bool tp) const {
        auto* edit = (tp ? qt->tp_box() : qt->sl_box())->findChild<QLineEdit*>();
        return edit && edit->palette().color(QPalette::Active, QPalette::Text) == ui::order_tones(qt->palette()).sell;
    }
};

// The estimate the panel makes, for the expectations: IV from the two mids, then Black-Scholes at another level.
struct Model {
    double years, rate, iv, strike;
    bool call;
    Model(const TpslUi& u, const Instrument& in) {
        years = std::max(u.cal.years_to_expiry(in.expiry, wall()), 1.0 / (365.0 * 24 * 60));
        rate = hub::risk_free_rate(std::nullopt);
        strike = in.strike;
        call = in.right == QChar('C');
        const auto [b, a] = u.bid_ask(in);
        iv = *ui::option_iv((u.und_bid + u.und_ask) / 2, strike, years, rate, call, (b + a) / 2);
    }
    double premium_at(double level) const { return ui::option_estimate(level, strike, years, rate, call, iv); }
    double level_for(double premium) const { return *ui::option_level_for(premium, strike, years, rate, call, iv); }
};

}  // namespace

// ================================================================ the pieces
TEST_CASE("the inverse estimate gives the underlying's level for an option's price, and nothing it can't reach", "[quicktrade][tpsl][estimate]") {
    for (const bool call : {true, false}) {
        market::bs::Inputs in{0, 100, 0.1, 0.04, 0.3, call};
        for (const double spot : {80.0, 95.0, 100.0, 104.5, 130.0}) {
            in.spot = spot;
            const double p = market::bs::price(in);
            const auto back = market::bs::underlying_for_price(in, p);
            REQUIRE(back);
            CHECK(*back == Approx(spot).epsilon(1e-9));
        }
    }
    market::bs::Inputs put{0, 100, 0.1, 0.04, 0.3, false};
    CHECK_FALSE(market::bs::underlying_for_price(put, 150));   // a put is never worth more than its discounted strike
    CHECK_FALSE(market::bs::underlying_for_price(put, 0));     // nor nothing
    put.vol = 0;
    CHECK_FALSE(market::bs::underlying_for_price(put, 5));     // no inputs, no answer
    market::bs::Inputs call{0, 100, 0.1, 0.04, 0.3, true};
    CHECK_FALSE(market::bs::underlying_for_price(call, 1e6));  // beyond strike × 100: never an answer out of range
}

TEST_CASE("Settings → Trading's TP / SL fields: their defaults, and what falls back to them", "[quicktrade][tpsl][settings]") {
    TempStores s;
    auto d = ui::QuickTradeTpslDefaults::load(s.user.get());
    CHECK(d.tp_pct == 50);
    CHECK(d.sl_pct == 25);
    CHECK(d.stop_type == OrderType::Stop);
    s.user->set_setting(store::keys::quick_trade_tp_pct.name, 80);
    s.user->set_setting(store::keys::quick_trade_sl_pct.name, 40);
    s.user->set_setting(store::keys::quick_trade_stop_type.name, "stop_limit");
    d = ui::QuickTradeTpslDefaults::load(s.user.get());
    CHECK(d.tp_pct == 80);
    CHECK(d.sl_pct == 40);
    CHECK(d.stop_type == OrderType::StopLimit);
    s.user->set_setting(store::keys::quick_trade_tp_pct.name, 501);
    s.user->set_setting(store::keys::quick_trade_sl_pct.name, 96);
    s.user->set_setting(store::keys::quick_trade_stop_type.name, "trailing");
    d = ui::QuickTradeTpslDefaults::load(s.user.get());
    CHECK(d.tp_pct == 50);
    CHECK(d.sl_pct == 25);
    CHECK(d.stop_type == OrderType::Stop);
    s.user->set_setting(store::keys::quick_trade_tp_pct.name, "lots");
    CHECK(ui::QuickTradeTpslDefaults::load(s.user.get()).tp_pct == 50);
}

TEST_CASE("Settings → Trading shows the TP / SL fields and saves them", "[quicktrade][tpsl][settings]") {
    TpslUi u;
    ui::TradingPage page(u.ctx);
    auto* tp = page.findChild<QSpinBox*>("quick_trade_tp_pct");
    auto* sl = page.findChild<QSpinBox*>("quick_trade_sl_pct");
    auto* type = page.findChild<QComboBox*>("quick_trade_stop_type");
    REQUIRE(tp);
    REQUIRE(sl);
    REQUIRE(type);
    CHECK(tp->value() == 50);
    CHECK(sl->value() == 25);
    CHECK(tp->minimum() == 1);
    CHECK(tp->maximum() == 500);
    CHECK(sl->maximum() == 95);
    CHECK(sl->text().startsWith(QString::fromUtf8("−")));  // shown below the entry
    tp->setValue(60);
    sl->setValue(30);
    type->setCurrentIndex(type->findData(int(OrderType::StopLimit)));
    page.save();
    const auto d = ui::QuickTradeTpslDefaults::load(u.s.user.get());
    CHECK(d.tp_pct == 60);
    CHECK(d.sl_pct == 30);
    CHECK(d.stop_type == OrderType::StopLimit);
}

TEST_CASE("the shared draft helper says what an option bracket's exits are on", "[quicktrade][tpsl][draft]") {
    Instrument opt;
    opt.id = 9;
    opt.code = "AAA261218C00100000";
    opt.kind = InstrumentKind::Option;
    ui::OptionBracketEntry e{"demo", "DEMO001", opt, std::nullopt, 2, OrderType::Market, 4.20};
    ui::PremiumExits p{6.30, OrderType::StopLimit, 3.15, 3.05};
    const auto d = ui::option_bracket_draft(e, p);
    CHECK(d.exit_basis == market::ExitBasis::Premium);
    CHECK(d.entry.type == OrderType::Market);
    CHECK(std::isnan(d.entry.limit_price));  // a market entry carries no limit
    CHECK(d.entry.side == Side::Buy);
    CHECK(d.target_price == 6.30);
    CHECK(d.stop_price == 3.15);
    CHECK(d.stop_limit_price == 3.05);
    CHECK_FALSE(d.option);
    ui::UnderlyingExits x;
    x.target_level = 102.5;
    x.stop_level = 98;
    e.type = OrderType::Limit;
    const auto b = ui::option_bracket_draft(e, x);
    CHECK(b.exit_basis == market::ExitBasis::Underlying);
    REQUIRE(b.option);
    CHECK(b.option->target_level == 102.5);
    CHECK(b.entry.limit_price == 4.20);
    p.stop_type = OrderType::Stop;
    CHECK(std::isnan(ui::option_bracket_draft(e, p).stop_limit_price));  // a plain stop carries no limit
}

// ================================================================ the panel
TEST_CASE("TP / SL builds the bracket its rows show, and the router gets exactly that", "[quicktrade][tpsl][send]") {
    SECTION("option price, a limit entry") {
        TpslUi u;
        u.load(u.call);
        u.qt->quantity_box()->setValue(2);
        u.on(TpslBasis::Premium);
        CHECK(u.qt->tpsl_on());
        CHECK(u.qt->buy_button()->text() == "BUY + TP/SL");
        CHECK(u.qt->tp_level() == Approx(6.30));  // +50 % of 4.20, on the option's ticks
        CHECK(u.qt->sl_level() == Approx(3.15));  // −25 %
        CHECK(u.qt->tp_note()->text() == "+50%");
        CHECK(u.qt->sl_note()->text() == QString::fromUtf8("-25%"));
        CHECK(u.qt->tp_box()->text() == "6.30");
        const auto d = u.qt->bracket_draft();
        CHECK(d.exit_basis == market::ExitBasis::Premium);
        CHECK(d.entry.type == OrderType::Limit);
        CHECK(d.entry.limit_price == Approx(4.20));
        CHECK(d.entry.quantity == 2);
        CHECK(d.target_price == Approx(6.30));
        CHECK(d.stop_type == OrderType::Stop);
        CHECK(d.stop_price == Approx(3.15));
        u.ack_all();
        INFO(u.codes().join(", ").toStdString());
        CHECK(u.qt->status_text() == QString("Risk %1 · Reward %2").arg(fmt::money(210), fmt::money(420)));
        REQUIRE(u.qt->buy_button()->isEnabled());
        u.answer(true);
        u.qt->buy_button()->click();
        spin(50);
        CHECK(u.dialogs == 1);
        REQUIRE(u.router->brackets.size() == 1);
        const auto& legs = u.router->brackets[0];
        CHECK(legs[0].request.limit_price == Approx(4.20));
        CHECK(legs[0].request.quantity == 2);
        CHECK(legs[1].request.type == OrderType::Limit);
        CHECK(legs[1].request.limit_price == Approx(6.30));
        CHECK(legs[1].request.side == Side::Sell);
        CHECK(legs[2].request.type == OrderType::Stop);
        CHECK(legs[2].request.stop_price == Approx(3.15));
        for (const auto& op : legs) CHECK(op.request.exit_basis == market::ExitBasis::Premium);
        CHECK(u.qt->status_text().startsWith("Bracket sent"));
    }
    SECTION("option price, a market entry: the levels start from the ask") {
        TpslUi u;
        u.load(u.call);
        u.qt->market_button()->click();
        u.on(TpslBasis::Premium);
        CHECK(u.qt->tp_level() == Approx(6.30));
        CHECK(u.qt->sl_level() == Approx(3.15));
        // The ask moves, the box's limit stays at 4.20: the levels follow the ask.
        u.opt_bid = 4.25;
        u.opt_ask = 4.40;
        u.qt->set_tpsl(true);
        CHECK(u.qt->price_box()->value() == Approx(4.20));
        CHECK(u.qt->tp_level() == Approx(6.60));
        CHECK(u.qt->sl_level() == Approx(3.30));
        const auto d = u.qt->bracket_draft();
        CHECK(d.entry.type == OrderType::Market);
        u.ack_all();
        CHECK(u.qt->status_text().startsWith(QString::fromUtf8("≈ Risk")));  // a market entry is reckoned at the ask
        u.answer(true);
        u.qt->buy_button()->click();
        spin(50);
        REQUIRE(u.router->brackets.size() == 1);
        CHECK(u.router->brackets[0][0].request.type == OrderType::Market);
        CHECK(u.router->brackets[0][1].request.limit_price == Approx(6.60));
        CHECK(u.router->brackets[0][2].request.stop_price == Approx(3.30));
    }
    SECTION("stock price, a limit entry and a market entry") {
        for (const bool market_entry : {false, true}) {
            TpslUi u;
            u.load(u.call);
            if (market_entry) u.qt->market_button()->click();
            u.on(TpslBasis::Stock);
            const Model m(u, u.call);
            const double tp = u.qt->tp_level(), sl = u.qt->sl_level();
            // The underlying's levels at which the option's ≈ price is 6.30 and 3.15, on the trigger grid.
            CHECK(tp == Approx(market::snap_trigger(m.level_for(6.30))));
            CHECK(sl == Approx(market::snap_trigger(m.level_for(3.15))));
            CHECK(tp > 100.01);
            CHECK(sl < 100.01);
            CHECK(u.qt->tp_symbol()->text() == QString::fromUtf8("AAA ≥"));
            CHECK(u.qt->sl_symbol()->text() == QString::fromUtf8("AAA ≤"));
            CHECK(u.qt->tp_note()->text().startsWith(QString::fromUtf8("≈ 6.")));
            CHECK(u.qt->quote_label()->text().endsWith("AAA 100.01"));
            const auto d = u.qt->bracket_draft();
            CHECK(d.exit_basis == market::ExitBasis::Underlying);
            REQUIRE(d.option);
            CHECK(d.option->target_level == tp);
            CHECK(d.option->stop_level == sl);
            CHECK(d.option->exit_type == OrderType::Market);  // T5
            CHECK(d.option->underlying_ref == "demo:AAA");
            u.ack_all();
            INFO(u.codes().join(", ").toStdString());
            CHECK(u.qt->status_text().startsWith(QString::fromUtf8("≈ Risk")));
            REQUIRE(u.qt->buy_button()->isEnabled());
            u.answer(true);
            u.qt->buy_button()->click();
            spin(50);
            REQUIRE(u.router->brackets.size() == 1);
            const auto& legs = u.router->brackets[0];
            CHECK(legs[0].request.type == (market_entry ? OrderType::Market : OrderType::Limit));
            REQUIRE(legs[1].request.trigger);
            REQUIRE(legs[2].request.trigger);
            CHECK(legs[1].request.trigger->price == tp);
            CHECK(legs[1].request.trigger->at_or_above);
            CHECK(legs[2].request.trigger->price == sl);
            CHECK_FALSE(legs[2].request.trigger->at_or_above);
            CHECK(legs[1].request.exit_basis == market::ExitBasis::Underlying);
        }
    }
    SECTION("a put's levels: the take profit below the underlying, the stop above") {
        TpslUi u;
        u.load(u.put);
        u.on(TpslBasis::Stock);
        CHECK(u.qt->tp_symbol()->text() == QString::fromUtf8("AAA ≤"));
        CHECK(u.qt->sl_symbol()->text() == QString::fromUtf8("AAA ≥"));
        CHECK(u.qt->tp_level() < 100);
        CHECK(u.qt->sl_level() > 100);
    }
    SECTION("Settings → Trading changed with the contract loaded: the press sends the stop type saved now") {
        TpslUi u;
        u.load(u.call);
        u.on(TpslBasis::Premium);
        CHECK(u.qt->bracket_draft().stop_type == OrderType::Stop);
        CHECK(u.qt->findChild<QLabel*>("qt_sl_cap")->toolTip().contains("a stop:"));
        u.s.user->set_setting(store::keys::quick_trade_stop_type.name, "stop_limit");
        u.s.user->set_setting(store::keys::quick_trade_sl_pct.name, 40);  // a starting level: kept until the next contract
        u.ack_all();
        u.answer(true);
        u.qt->buy_button()->click();  // the new type brings its own warning: nothing is confirmed until it is read
        spin(50);
        CHECK(u.dialogs == 0);
        CHECK(u.router->brackets.empty());
        CHECK(u.qt->findChild<QLabel*>("qt_sl_cap")->toolTip().contains("stop-limit"));
        CHECK(u.qt->sl_level() == Approx(3.15));  // the starting percentage waits for the next contract
        INFO(u.codes().join(", ").toStdString());
        CHECK_FALSE(u.qt->buy_button()->isEnabled());
        u.ack_all();
        REQUIRE(u.qt->buy_button()->isEnabled());
        u.qt->buy_button()->click();
        spin(50);
        REQUIRE(u.router->brackets.size() == 1);
        CHECK(u.router->brackets[0][2].request.type == OrderType::StopLimit);
        CHECK(u.router->brackets[0][2].request.stop_price == Approx(3.15));
    }
    SECTION("a stop-limit from Settings → Trading, its limit the chart's saved ticks below the stop") {
        TpslUi u;
        u.s.user->set_setting(store::keys::quick_trade_stop_type.name, "stop_limit");
        u.s.user->set_setting("bracket_stop_limit_ticks", 2);
        u.load(u.call);
        u.on(TpslBasis::Premium);
        const auto d = u.qt->bracket_draft();
        CHECK(d.stop_type == OrderType::StopLimit);
        CHECK(d.stop_price == Approx(3.15));
        CHECK(d.stop_limit_price == Approx(3.05));  // two 0.05 ticks below
    }
}

TEST_CASE("a quote move while the bracket's confirmation is open: the confirmed levels go; a broken level or a reconnect sends nothing",
          "[quicktrade][tpsl][send]") {
    SECTION("a benign move: the panel follows it, the order doesn't") {
        TpslUi u;
        u.load(u.call);
        u.on();
        u.ack_all();
        u.answer(true, [&](ui::BracketConfirmDialog*) {
            u.opt_bid = 4.25;
            u.opt_ask = 4.40;
            spin(300);
        });
        u.qt->buy_button()->click();
        spin(50);
        CHECK(u.in_exec == 1);
        REQUIRE(u.router->brackets.size() == 1);
        CHECK(u.router->brackets[0][0].request.limit_price == Approx(4.20));
        CHECK(u.router->brackets[0][1].request.limit_price == Approx(6.30));
        CHECK(u.router->brackets[0][2].request.stop_price == Approx(3.15));
    }
    SECTION("the bid falls through the confirmed stop: nothing is sent, and the line says why") {
        TpslUi u;
        u.load(u.call);
        u.on();
        u.ack_all();
        u.answer(true, [&](ui::BracketConfirmDialog*) {
            u.opt_bid = 3.10;
            u.opt_ask = 3.20;
        });
        u.qt->buy_button()->click();
        spin(50);
        CHECK(u.in_exec == 1);
        CHECK(u.router->brackets.empty());
        CHECK(u.broker->dispatched() == 0);
        INFO(u.qt->status_text().toStdString());
        CHECK(u.qt->status_text().startsWith("Bracket not sent"));
        CHECK(u.qt->status_text().contains("bid"));
    }
    SECTION("a new connection: nothing is sent") {
        TpslUi u;
        u.load(u.call);
        u.on();
        u.ack_all();
        u.answer(true, [&](ui::BracketConfirmDialog*) { u.router->bump = 1; });
        u.qt->buy_button()->click();
        spin(50);
        CHECK(u.router->brackets.empty());
        // The first check the new connection fails says why (its positions aren't loaded yet).
        CHECK(u.qt->status_text().startsWith("Bracket not sent"));
        CHECK(u.qt->status_text().endsWith("Nothing was transmitted."));
        CHECK(u.broker->dispatched() == 0);
    }
    SECTION("Back, and an expired confirmation") {
        TpslUi u;
        u.load(u.call);
        u.on();
        u.ack_all();
        u.answer(false);
        u.qt->buy_button()->click();
        spin(50);
        CHECK(u.router->brackets.empty());
        CHECK(u.qt->status_text() == "Not sent.");
        // The service's confirmation runs out while the dialog is open: Place sends nothing.
        u.ack_all();
        u.answer(true, [&](ui::BracketConfirmDialog*) { u.offset += 31000; });
        u.qt->buy_button()->click();
        spin(50);
        CHECK(u.router->brackets.empty());
        INFO(u.qt->status_text().toStdString());
        CHECK(u.qt->status_text().contains("expired"));
    }
    SECTION("the dialog's countdown never outlasts the service's confirmation") {
        TpslUi u;
        u.load(u.call);
        u.on();
        u.ack_all();
        Millis left = -1;
        u.answer(false, [&](ui::BracketConfirmDialog* d) {
            QRegularExpression re("Expires in (\\d+) s");
            for (auto* l : d->findChildren<QLabel*>())
                if (const auto m = re.match(l->text()); m.hasMatch()) left = m.captured(1).toLongLong();
        });
        u.qt->buy_button()->click();
        spin(50);
        CHECK(left > 0);
        CHECK(left <= 30);
    }
    SECTION("TP / SL's availability changes as BUY is pressed: nothing is sent, not even a plain buy") {
        TpslUi u;
        u.load(u.call);
        u.on();
        u.ack_all();
        REQUIRE(u.qt->buy_button()->text() == "BUY + TP/SL");
        auto caps = u.broker->capabilities();
        caps.option_bracket_modes.clear();
        u.router->caps = caps;  // no refresh between: the button still says BUY + TP/SL
        u.answer(true);
        u.qt->buy_button()->click();
        spin(50);
        CHECK(u.dialogs == 0);
        CHECK(u.router->brackets.empty());
        CHECK(u.broker->dispatched() == 0);
        CHECK(u.qt->status_text().contains("nothing was sent"));
        CHECK(u.qt->buy_button()->text() == "BUY");
    }
}

TEST_CASE("the account or the contract changing while the bracket's confirmation is open closes it, and nothing is transmitted",
          "[quicktrade][tpsl][send]") {
    TpslUi u;
    u.load(u.call);
    u.on();
    u.ack_all();
    SECTION("another strike of the same underlying") {
        const Instrument other = u.option_on(u.und, 'C', 105);
        u.answer(true, [&](ui::BracketConfirmDialog*) { u.qt->load(other, ui::Follow::Ask); });
        u.qt->buy_button()->click();
        spin(50);
        CHECK(u.in_exec == 1);
        CHECK(u.router->brackets.empty());
        CHECK(u.qt->status_text().contains("Another contract was loaded"));
        CHECK(u.qt->status_text().contains("Nothing was transmitted"));
    }
    SECTION("another expiry of the same underlying") {
        const Instrument other = u.option_on(u.und, 'C', 100, u.expiry.addDays(7));
        u.answer(true, [&](ui::BracketConfirmDialog*) { u.qt->load(other, ui::Follow::Ask); });
        u.qt->buy_button()->click();
        spin(50);
        CHECK(u.router->brackets.empty());
        CHECK(u.qt->status_text().contains("Nothing was transmitted"));
    }
    SECTION("the chain moves to another underlying") {
        u.answer(true, [&](ui::BracketConfirmDialog*) { u.qt->clear("The chain moved to BBB."); });
        u.qt->buy_button()->click();
        spin(50);
        CHECK(u.router->brackets.empty());
        CHECK(u.qt->status_text().contains("moved to BBB"));
    }
    SECTION("the account leaves the login") {
        u.answer(true, [&](ui::BracketConfirmDialog*) {
            u.broker->stop();
            wait_for([&] { return u.qt->account_box()->currentIndex() < 0; });
        });
        u.qt->buy_button()->click();
        spin(50);
        CHECK(u.router->brackets.empty());
        CHECK(u.qt->status_text().contains("Nothing was transmitted"));
        u.broker->start();
    }
}

TEST_CASE("a level on the wrong side turns BUY off, says why, and turns its box red", "[quicktrade][tpsl][rules]") {
    TpslUi u;
    u.load(u.call);
    u.on();
    u.ack_all();
    REQUIRE(u.qt->buy_button()->isEnabled());
    CHECK_FALSE(u.red(true));
    CHECK_FALSE(u.red(false));
    SECTION("the take profit below the entry") {
        TpslUi::type(u.qt->tp_box(), 4.00);
        CHECK(u.qt->tp_level() == Approx(4.00));
        CHECK_FALSE(u.qt->tp_following());
        CHECK_FALSE(u.qt->buy_button()->isEnabled());
        INFO(u.codes().join(", ").toStdString());
        CHECK(u.qt->row_at_fault(true));
        CHECK(u.red(true));
        CHECK_FALSE(u.red(false));
        CHECK(u.qt->status_text().contains("take profit"));
    }
    SECTION("the stop above the entry") {
        TpslUi::type(u.qt->sl_box(), 4.50);
        CHECK_FALSE(u.qt->buy_button()->isEnabled());
        CHECK(u.qt->row_at_fault(false));
        CHECK(u.red(false));
        CHECK(u.qt->status_text().contains("stop loss"));
    }
    SECTION("a stop at the bid would sell as soon as the entry fills") {
        TpslUi::type(u.qt->sl_box(), 4.05);
        CHECK(u.refused("stop_loss.stop.side"));
        CHECK(u.red(false));
        TpslUi::type(u.qt->sl_box(), 4.00);  // a tick below
        CHECK_FALSE(u.refused("stop_loss.stop.side"));
    }
}

TEST_CASE("TP / SL offers only what the account's broker holds", "[quicktrade][tpsl][modes]") {
    SECTION("option price only (as Alpaca will, and IB until QB1): Stock price is greyed and says why") {
        demo::DemoBroker::Options o;  // no conditions
        TpslUi u(o);
        u.load(u.call);
        u.qt->set_tpsl(true);
        CHECK(u.qt->tpsl_on());
        CHECK(u.qt->tpsl_basis() == TpslBasis::Premium);
        auto* m = qobject_cast<QStandardItemModel*>(u.qt->basis_box()->model());
        REQUIRE(m);
        CHECK(m->item(0)->isEnabled());
        CHECK_FALSE(m->item(1)->isEnabled());
        CHECK(m->item(1)->text() == QString::fromUtf8("Stock price · IB only"));
        CHECK_FALSE(u.qt->choose_basis(TpslBasis::Stock));
        CHECK(u.qt->tpsl_basis() == TpslBasis::Premium);
        CHECK(u.qt->status_text().contains("IB only"));
    }
    SECTION("neither: the switch is greyed, with why") {
        demo::DemoBroker::Options o;
        o.premium_option_brackets = false;
        TpslUi u(o);
        u.load(u.call);
        CHECK_FALSE(u.qt->tpsl_switch()->isEnabled());
        CHECK(u.qt->tpsl_switch()->toolTip().contains("can't hold"));
        u.qt->set_tpsl(true);
        CHECK_FALSE(u.qt->tpsl_on());
        CHECK(u.qt->buy_button()->text() == "BUY");
    }
    SECTION("stock price only: a wanted option price falls back to it, and comes back where offered") {
        demo::DemoBroker::Options o = both_modes();
        o.premium_option_brackets = false;
        TpslUi u(o);
        u.load(u.call);
        u.qt->restore_tpsl(QJsonObject{{"on", true}, {"basis", "option"}});
        CHECK(u.qt->tpsl_on());
        CHECK(u.qt->tpsl_basis() == TpslBasis::Stock);
        CHECK(u.qt->tpsl_state().value("basis").toString() == "option");  // the owner's choice is kept
    }
}

TEST_CASE("a broker whose option-price exits are still being checked offers them on paper only", "[quicktrade][tpsl][modes]") {
    TpslUi u;
    auto caps = u.broker->capabilities();
    caps.premium_option_brackets_paper_only = true;  // as IB until QB1's answers are recorded
    u.router->caps = caps;
    u.load(u.call);
    u.qt->set_tpsl(true);
    CHECK(u.qt->tpsl_on());  // paper: offered
    CHECK(u.qt->tpsl_basis() == TpslBasis::Premium);
    const auto paper_draft = u.qt->bracket_draft();
    CHECK_FALSE(u.refused("bracket.options.paper"));
    // The same account read as live, signed off: not offered, and the order path refuses it whatever asks.
    u.broker->set_paper_flag(market::PaperFlag::Live);
    REQUIRE(wait_for([&] { return u.svc->paper_of(u.broker_id, u.account) == market::PaperFlag::Live; }));
    u.svc->set_live_signed_off(true);
    u.qt->set_tpsl(true);
    QString why;
    CHECK_FALSE(u.qt->basis_offered(TpslBasis::Premium, &why));
    CHECK(why == "paper only for now");
    auto* m = qobject_cast<QStandardItemModel*>(u.qt->basis_box()->model());
    REQUIRE(m);
    CHECK(m->item(0)->text() == QString::fromUtf8("Option price · paper only for now"));
    bool refused = false;
    for (const auto& i : u.svc->validate_bracket(paper_draft, {}))
        if (i.level == Issue::Refusal && i.code == "bracket.options.paper") refused = true;
    CHECK(refused);
}

TEST_CASE("switching the basis converts the levels through the estimate, and back exactly", "[quicktrade][tpsl][convert]") {
    for (const bool is_call : {true, false}) {
        DYNAMIC_SECTION((is_call ? "a call" : "a put")) {
            TpslUi u;
            const Instrument in = is_call ? u.call : u.put;
            u.load(in);
            u.on(TpslBasis::Premium);
            TpslUi::type(u.qt->tp_box(), 6.50);
            TpslUi::type(u.qt->sl_box(), 3.40);
            const Model m(u, in);
            REQUIRE(u.qt->choose_basis(TpslBasis::Stock));
            CHECK(u.qt->tpsl_basis() == TpslBasis::Stock);
            CHECK(u.qt->tp_level() == Approx(market::snap_trigger(m.level_for(6.50))));
            CHECK(u.qt->sl_level() == Approx(market::snap_trigger(m.level_for(3.40))));
            CHECK(market::on_trigger_grid(u.qt->tp_level()));
            CHECK(u.qt->tp_note()->text() == QString::fromUtf8("≈ ") + fmt::price(m.premium_at(u.qt->tp_level()), 2));
            // Back, nothing typed, the same quotes: exactly as typed, no drift from rounding.
            REQUIRE(u.qt->choose_basis(TpslBasis::Premium));
            CHECK(u.qt->tp_level() == 6.50);
            CHECK(u.qt->sl_level() == 3.40);
            // A level typed in Stock price is converted, not restored.
            REQUIRE(u.qt->choose_basis(TpslBasis::Stock));
            const double typed = is_call ? 103.00 : 97.00;
            TpslUi::type(u.qt->tp_box(), typed);
            REQUIRE(u.qt->choose_basis(TpslBasis::Premium));
            CHECK(u.qt->tp_level() == Approx(ui::snap_price(m.premium_at(typed), u.qt->form()->contract()->ladder)));
            CHECK(u.qt->sl_level() == Approx(3.40));  // the other row, converted there and back
        }
    }
    SECTION("no option quote: the basis and both levels stay, and the line says why") {
        TpslUi u;
        u.load(u.call);
        u.on(TpslBasis::Premium);
        TpslUi::type(u.qt->tp_box(), 6.50);
        u.have_opt = false;
        CHECK_FALSE(u.qt->choose_basis(TpslBasis::Stock));
        CHECK(u.qt->tpsl_basis() == TpslBasis::Premium);
        CHECK(u.qt->tp_level() == 6.50);
        CHECK(u.qt->status_text() == "No estimate for AAA: no option quote.");
        CHECK(u.qt->basis_box()->currentData().toInt() == int(TpslBasis::Premium));
    }
    SECTION("nothing typed: the basis changes with no estimate, and the following rows say why they have no level") {
        TpslUi u;
        u.load(u.call);
        u.on(TpslBasis::Premium);
        u.have_opt = false;
        REQUIRE(u.qt->choose_basis(TpslBasis::Stock));
        REQUIRE(wait_for([&] { return u.qt->underlying_form()->contract().has_value(); }));
        CHECK(u.qt->tpsl_basis() == TpslBasis::Stock);
        CHECK_FALSE(std::isfinite(u.qt->tp_level()));
        CHECK_FALSE(u.qt->buy_button()->isEnabled());
        CHECK(u.qt->levels_problem().contains("No estimate for AAA"));
        // A level typed in Stock price needs no estimate.
        TpslUi::type(u.qt->tp_box(), 103.00);
        CHECK(u.qt->tp_level() == 103.00);
        u.have_opt = true;
        u.qt->set_tpsl(true);
        CHECK(std::isfinite(u.qt->sl_level()));
    }
    SECTION("no underlying quote") {
        TpslUi u;
        u.load(u.call);
        u.on(TpslBasis::Premium);
        TpslUi::type(u.qt->sl_box(), 3.40);
        u.have_und = false;
        CHECK_FALSE(u.qt->choose_basis(TpslBasis::Stock));
        CHECK(u.qt->status_text() == "No estimate for AAA: no AAA quote.");
    }
    SECTION("a stale or delayed option quote gives no estimate: Stock price's following rows have no level") {
        TpslUi u;
        u.load(u.call);
        u.on(TpslBasis::Stock);
        REQUIRE(std::isfinite(u.qt->tp_level()));
        u.opt_age = 120000;
        u.qt->set_tpsl(true);
        CHECK_FALSE(std::isfinite(u.qt->tp_level()));
        CHECK(u.qt->tp_note()->text() == QString::fromUtf8("≈ —"));
        CHECK_FALSE(u.qt->buy_button()->isEnabled());
        INFO(u.qt->status_text().toStdString());
        CHECK(u.qt->levels_problem().contains("from the option's quote"));
        u.opt_age = 0;
        u.qt->set_tpsl(true);
        CHECK(std::isfinite(u.qt->tp_level()));
    }
    SECTION("a conversion refused for a stale quote says so until the quote is live again, the warning's box still there") {
        TpslUi u;
        u.load(u.call);
        u.on(TpslBasis::Premium);
        TpslUi::type(u.qt->tp_box(), 6.50);
        u.opt_age = 120000;
        CHECK_FALSE(u.qt->choose_basis(TpslBasis::Stock));
        CHECK(u.qt->status_text().startsWith("No estimate for AAA from the option's quote: quote "));
        auto* box = u.qt->ack_box(Side::Buy, "bracket.option.stop_quote");
        REQUIRE(box);
        CHECK(box->isVisibleTo(u.qt.get()));
        u.opt_age = 0;
        u.qt->set_tpsl(true);
        CHECK_FALSE(u.qt->status_text().startsWith("No estimate"));
    }
    SECTION("a typed stock level with no option price there: the basis stays, and the line says why") {
        TpslUi u;
        u.load(u.call);
        u.on(TpslBasis::Stock);
        TpslUi::type(u.qt->tp_box(), 0);
        CHECK_FALSE(u.qt->choose_basis(TpslBasis::Premium));
        CHECK(u.qt->tpsl_basis() == TpslBasis::Stock);
        // The level's own refusal outranks it on the line (the box is red); without one, the conversion says why.
        INFO(u.qt->status_text().toStdString());
        CHECK((u.qt->status_text() == "No option price at AAA 0.00: the levels stay as they are." || u.qt->row_at_fault(true)));
    }
    SECTION("the trigger grid's tiers: a level under 1.00 on 0.0001s, over it on 0.01s") {
        TpslUi u;
        u.und_bid = 0.99;
        u.und_ask = 1.01;
        const Instrument small = u.option_on(u.und, 'C', 1.0);
        u.own[small.id] = {0.05, 0.07};
        u.load(small);
        u.on(TpslBasis::Premium);
        const Model m(u, small);
        TpslUi::type(u.qt->tp_box(), 0.12);
        TpslUi::type(u.qt->sl_box(), 0.04);
        REQUIRE(u.qt->choose_basis(TpslBasis::Stock));
        const double tp = u.qt->tp_level(), sl = u.qt->sl_level();
        INFO(tp << " " << sl);
        CHECK(tp > 1.0);
        CHECK(sl < 1.0);
        CHECK(tp == Approx(market::snap_trigger(m.level_for(0.12))));
        CHECK(sl == Approx(market::snap_trigger(m.level_for(0.04))));
        CHECK(std::fabs(tp * 100 - std::round(tp * 100)) < 1e-6);        // 0.01s above 1
        CHECK(std::fabs(sl * 10000 - std::round(sl * 10000)) < 1e-6);    // 0.0001s below
        CHECK(std::fabs(sl * 100 - std::round(sl * 100)) > 1e-6);        // ... and not only 0.01s
    }
    SECTION("a put's premium no underlying level gives") {
        TpslUi u;
        u.load(u.put);
        u.on(TpslBasis::Premium);
        TpslUi::type(u.qt->tp_box(), 150.00);  // more than the strike: a put can't be worth it
        CHECK_FALSE(u.qt->choose_basis(TpslBasis::Stock));
        CHECK(u.qt->tpsl_basis() == TpslBasis::Premium);
        CHECK(u.qt->tp_level() == 150.00);
        CHECK(u.qt->status_text().contains("No AAA level gives the option 150.00"));
    }
    SECTION("the option's tiers: a premium converted across 3.00 lands on its tier's ticks") {
        TpslUi u;
        u.load(u.call);
        u.on(TpslBasis::Stock);
        const Model m(u, u.call);
        // A stop level whose premium is just under 3.00 (0.01 ticks) and a target just over (0.05 ticks).
        TpslUi::type(u.qt->sl_box(), market::snap_trigger(m.level_for(2.972)));
        TpslUi::type(u.qt->tp_box(), market::snap_trigger(m.level_for(6.33)));
        REQUIRE(u.qt->choose_basis(TpslBasis::Premium));
        const auto& ladder = u.qt->form()->contract()->ladder;
        CHECK(ladder.on_ladder(u.qt->sl_level()));
        CHECK(ladder.on_ladder(u.qt->tp_level()));
        CHECK(u.qt->sl_level() == Approx(2.97));
        CHECK(u.qt->tp_level() == Approx(6.35));
    }
    SECTION("a premium stop that would snap to zero stays one tick above it") {
        TpslUi u;
        u.load(u.call);
        u.on(TpslBasis::Stock);
        TpslUi::type(u.qt->sl_box(), 40.00);  // the call is worth next to nothing there
        REQUIRE(u.qt->choose_basis(TpslBasis::Premium));
        CHECK(u.qt->sl_level() == Approx(0.01));
    }
    SECTION("the quote moves while a level is typed: the typed row stays, the other follows") {
        TpslUi u;
        u.load(u.call);
        u.on(TpslBasis::Premium);
        TpslUi::type(u.qt->tp_box(), 7.00);
        u.opt_bid = 4.25;
        u.opt_ask = 4.40;
        REQUIRE(wait_for([&] { return u.qt->price_box()->value() == Approx(4.40); }));
        u.qt->set_tpsl(true);  // a refresh
        CHECK(u.qt->tp_level() == 7.00);
        CHECK(u.qt->sl_level() == Approx(3.30));  // 75 % of 4.40
    }
}

TEST_CASE("each row follows the entry until it is typed or stepped, and a new contract resets both", "[quicktrade][tpsl][follow]") {
    TpslUi u;
    u.load(u.call);
    u.on(TpslBasis::Premium);
    CHECK(u.qt->tp_following());
    CHECK(u.qt->sl_following());
    u.opt_bid = 4.25;
    u.opt_ask = 4.40;
    REQUIRE(wait_for([&] { return u.qt->price_box()->value() == Approx(4.40); }));
    u.qt->set_tpsl(true);
    CHECK(u.qt->tp_level() == Approx(6.60));
    CHECK(u.qt->sl_level() == Approx(3.30));
    u.qt->findChild<QToolButton*>("qt_tp_up")->click();  // stepped: the take profit stops following
    CHECK_FALSE(u.qt->tp_following());
    CHECK(u.qt->sl_following());
    const double stepped = u.qt->tp_level();
    CHECK(stepped == Approx(6.65));
    u.opt_bid = 4.45;
    u.opt_ask = 4.60;
    REQUIRE(wait_for([&] { return u.qt->price_box()->value() == Approx(4.60); }));
    u.qt->set_tpsl(true);
    CHECK(u.qt->tp_level() == stepped);
    CHECK(u.qt->sl_level() == Approx(3.45));
    u.load(u.put);  // a new contract: both follow again, from the starting levels
    CHECK(u.qt->tp_following());
    CHECK(u.qt->sl_following());
    CHECK(u.qt->tp_level() == Approx(6.90));  // +50 % of 4.60
    CHECK(u.qt->tpsl_on());                   // the switch and the basis are kept across contracts (T3)
}

TEST_CASE("Stock price with no chart open: the underlying is looked up at the broker, and its live data must come from it",
          "[quicktrade][tpsl][stock]") {
    SECTION("the lookup: BUY waits for it") {
        TpslUi u;
        u.router->hold_code = "AAA";
        u.load(u.call);
        u.qt->set_tpsl(true);
        REQUIRE(u.qt->choose_basis(TpslBasis::Stock));
        CHECK(u.qt->underlying_form()->finding());
        CHECK(u.qt->status_text().startsWith("Looking up AAA at "));
        CHECK_FALSE(u.qt->buy_button()->isEnabled());
        u.router->release();
        REQUIRE(wait_for([&] { return u.qt->underlying_form()->contract().has_value(); }));
        u.ack_all();
        CHECK(u.qt->buy_button()->isEnabled());
    }
    SECTION("live data from another provider: the refusal names the setting, not a chart") {
        TpslUi u;
        u.load(u.call);
        u.on(TpslBasis::Stock);
        u.und_provider = "alpaca";
        u.qt->set_tpsl(true);
        INFO(u.codes().join(", ").toStdString());
        CHECK(u.refused("bracket.option.data"));
        CHECK(u.qt->status_text().contains("Settings → Brokers"));
        CHECK(u.qt->status_text().contains("Use for"));
        CHECK_FALSE(u.qt->status_text().contains("chart"));
    }
    SECTION("a stale underlying quote") {
        TpslUi u;
        u.load(u.call);
        u.on(TpslBasis::Stock);
        u.und_age = 120000;
        u.qt->set_tpsl(true);
        CHECK(u.refused("bracket.option.data"));
        CHECK_FALSE(u.qt->buy_button()->isEnabled());
    }
    SECTION("the account changes while the lookup is out: the old answer is dropped, the new one asked") {
        TpslUi u;
        u.router->hold_code = "AAA";
        u.load(u.call);
        u.qt->set_tpsl(true);
        REQUIRE(u.qt->choose_basis(TpslBasis::Stock));
        REQUIRE(u.router->held.size() == 1);
        u.qt->account_box()->setCurrentIndex(-1);
        u.qt->account_box()->setCurrentIndex(0);
        spin(20);
        REQUIRE(u.router->held.size() >= 2);  // asked again at the account chosen
        u.router->release();
        REQUIRE(wait_for([&] { return u.qt->underlying_form()->contract().has_value(); }));
        CHECK(u.qt->underlying_form()->contract()->ref == "demo:AAA");
    }
    SECTION("a failed lookup is asked again on the owner's next choice, or a new connection, never on its own") {
        TpslUi u;
        u.router->fail_code = "AAA";
        u.load(u.call);
        u.qt->set_tpsl(true);
        REQUIRE(u.qt->choose_basis(TpslBasis::Stock));
        REQUIRE(wait_for([&] { return !u.qt->underlying_form()->contract_message().isEmpty(); }));
        const int asked = u.router->lookups;
        for (int i = 0; i < 3; ++i) u.qt->set_tpsl(true);  // refreshes
        spin(50);
        CHECK(u.router->lookups == asked);
        CHECK_FALSE(u.qt->buy_button()->isEnabled());
        u.router->fail_code.clear();
        REQUIRE(u.qt->choose_basis(TpslBasis::Stock));  // the basis chosen again
        REQUIRE(wait_for([&] { return u.qt->underlying_form()->contract().has_value(); }));
        CHECK(u.router->lookups == asked + 1);
        // A new connection asks again after a failure too.
        TpslUi v;
        v.router->fail_code = "AAA";
        v.load(v.call);
        v.on_stock_failed();
        const int before = v.router->lookups;
        v.router->fail_code.clear();
        v.router->bump = 1;
        v.qt->set_tpsl(true);
        REQUIRE(wait_for([&] { return v.qt->underlying_form()->contract().has_value(); }));
        CHECK(v.router->lookups == before + 1);
    }
    SECTION("the underlying changes while the lookup is out: the old answer is dropped") {
        TpslUi u;
        u.router->hold_code = "AAA";
        u.load(u.call);
        u.qt->set_tpsl(true);
        REQUIRE(u.qt->choose_basis(TpslBasis::Stock));
        REQUIRE(u.router->held.size() == 1);
        u.qt->clear("The chain moved to BBB.");
        const Instrument bbb = u.stock("BBB");
        const Instrument bcall = u.option_on(bbb, 'C', 100);
        u.load(bcall);
        REQUIRE(wait_for([&] { return u.qt->underlying_form()->contract().has_value(); }));
        CHECK(u.qt->underlying_form()->contract()->ref == "demo:BBB");
        u.router->release();  // AAA's answer, late
        spin(20);
        CHECK(u.qt->underlying_form()->contract()->ref == "demo:BBB");
        CHECK(u.qt->underlying().code == "BBB");
    }
}

TEST_CASE("an acknowledgement belongs to the contract and the basis it was given for", "[quicktrade][tpsl][acks]") {
    TpslUi u;
    u.load(u.call);
    u.on(TpslBasis::Premium);
    auto* box = u.qt->ack_box(Side::Buy, "bracket.option.stop_quote");
    REQUIRE(box);
    box->setChecked(true);
    spin(20);
    REQUIRE(u.qt->buy_button()->isEnabled());
    SECTION("the basis changes and back") {
        REQUIRE(u.qt->choose_basis(TpslBasis::Stock));
        REQUIRE(u.qt->choose_basis(TpslBasis::Premium));
        auto* again = u.qt->ack_box(Side::Buy, "bracket.option.stop_quote");
        REQUIRE(again);
        CHECK_FALSE(again->isChecked());
        CHECK_FALSE(u.qt->buy_button()->isEnabled());
    }
    SECTION("another contract") {
        u.load(u.put);
        auto* again = u.qt->ack_box(Side::Buy, "bracket.option.stop_quote");
        REQUIRE(again);
        CHECK_FALSE(again->isChecked());
    }
    SECTION("the account chosen again") {
        u.qt->account_box()->setCurrentIndex(-1);
        u.qt->account_box()->setCurrentIndex(0);
        spin(20);
        auto* again = u.qt->ack_box(Side::Buy, "bracket.option.stop_quote");
        REQUIRE(again);
        CHECK_FALSE(again->isChecked());
    }
    SECTION("TP / SL off and on") {
        u.qt->set_tpsl(false);
        CHECK_FALSE(u.qt->ack_box(Side::Buy, "bracket.option.stop_quote"));  // the plain buy has no such warning
        u.qt->set_tpsl(true);
        auto* again = u.qt->ack_box(Side::Buy, "bracket.option.stop_quote");
        REQUIRE(again);
        CHECK_FALSE(again->isChecked());
    }
}

TEST_CASE("with TP / SL on SELL is off, and the held line says what the exits hold", "[quicktrade][tpsl][held]") {
    TpslUi u;
    u.load(u.call);
    // 5 bought plainly and filled.
    auto plain = [&](Side side, double qty, double limit) {
        orders::Draft d = u.qt->draft(side);
        d.request.quantity = qty;
        d.request.limit_price = limit;
        QSet<QString> acks;  // read and acknowledged (the bracket's exits working beside a sell)
        for (const auto& i : u.svc->validate(d))
            if (i.level == Issue::Warning) acks.insert(i.code);
        QVector<Issue> list;
        auto c = u.svc->confirm(d, acks, &list);
        INFO(codes_of(list).toStdString());
        REQUIRE(c);
        REQUIRE(u.svc->submit(*c).sent);
        spin(30);
    };
    plain(Side::Buy, 5, 4.20);
    u.broker->tick();
    REQUIRE(wait_for([&] { return u.svc->position(u.broker_id, u.account, u.call.code) == std::optional<double>(5); }));
    // A bracket buying 2, filled: its exits hold 2.
    u.on(TpslBasis::Premium);
    u.qt->quantity_box()->setValue(2);
    u.ack_all();
    u.answer(true);
    u.qt->buy_button()->click();
    spin(50);
    REQUIRE(u.router->brackets.size() == 1);
    u.broker->tick();
    REQUIRE(wait_for([&] { return u.svc->position(u.broker_id, u.account, u.call.code) == std::optional<double>(7); }));
    // An unrelated sell of 1, working far above the market.
    u.qt->set_tpsl(false);
    plain(Side::Sell, 1, 9.00);
    u.qt->set_tpsl(true);
    REQUIRE(wait_for([&] { return u.qt->held_label()->text() == "7 contracts · 2 in TP/SL · 1 in other sells"; }));
    CHECK_FALSE(u.qt->sell_button()->isEnabled());
    CHECK(u.qt->sell_button()->toolTip() == "TP / SL is for buys. Turn it off to sell.");
    u.qt->set_tpsl(false);
    u.qt->quantity_box()->setValue(5);
    QString why;
    CHECK_FALSE(u.qt->can_send(Side::Sell, &why));
    CHECK(why == "Sell is off: 4 available (7 held, 2 in TP/SL, 1 in other sells).");  // falls by the exits' hold, not to 0
    u.qt->quantity_box()->setValue(4);
    CHECK(u.qt->sell_problem(4).isEmpty());
}

TEST_CASE("the held line and SELL with free contracts, a bracket partly filled and another sell", "[quicktrade][tpsl][held]") {
    TpslUi u;
    u.load(u.call);
    auto plain = [&](Side side, double qty, double limit) {
        orders::Draft d = u.qt->draft(side);
        d.request.quantity = qty;
        d.request.limit_price = limit;
        QSet<QString> acks;
        for (const auto& i : u.svc->validate(d))
            if (i.level == Issue::Warning) acks.insert(i.code);
        QVector<Issue> list;
        auto c = u.svc->confirm(d, acks, &list);
        INFO(codes_of(list).toStdString());
        REQUIRE(c);
        REQUIRE(u.svc->submit(*c).sent);
        spin(30);
    };
    plain(Side::Buy, 5, 4.20);
    u.broker->tick();
    REQUIRE(wait_for([&] { return u.svc->position(u.broker_id, u.account, u.call.code) == std::optional<double>(5); }));
    // A bracket for 3, its entry resting inside the spread, then 1 of it filled.
    u.on(TpslBasis::Premium);
    u.qt->quantity_box()->setValue(3);
    TpslUi::type(u.qt->price_box(), 4.10);
    u.ack_all();
    INFO(u.codes().join(", ").toStdString());
    REQUIRE(u.qt->buy_button()->isEnabled());
    u.answer(true);
    u.qt->buy_button()->click();
    spin(50);
    REQUIRE(u.router->brackets.size() == 1);
    const QString entry_ref = u.router->brackets[0][0].request.order_ref;
    REQUIRE(wait_for([&] { return u.svc->order(entry_ref) && !u.svc->order(entry_ref)->broker_order_id.isEmpty(); }));
    u.broker->fill(u.svc->order(entry_ref)->broker_order_id, 1, 4.10);
    REQUIRE(wait_for([&] { return u.svc->position(u.broker_id, u.account, u.call.code) == std::optional<double>(6); }));
    // The exits hold their full size whatever the entry has filled (B2): 3.
    CHECK(u.svc->bracket_exits_holding(u.broker_id, u.account, u.call.code) == 3);
    // And a sell of 1 working far above the market.
    u.qt->set_tpsl(false);
    plain(Side::Sell, 1, 9.00);
    REQUIRE(wait_for([&] { return u.qt->held_label()->text() == "6 contracts · 3 in TP/SL · 1 in other sells"; }));
    u.qt->quantity_box()->setValue(3);
    QString why;
    CHECK_FALSE(u.qt->can_send(Side::Sell, &why));
    CHECK(why == "Sell is off: 2 available (6 held, 3 in TP/SL, 1 in other sells).");  // falls by the exits' hold, not to 0
    u.qt->quantity_box()->setValue(2);
    CHECK(u.qt->sell_problem(2).isEmpty());
}

TEST_CASE("TP / SL's risk and reward: the multiplier, a market entry at the ask, and a dash for what can't be computed",
          "[quicktrade][tpsl][risk]") {
    TpslUi u;
    u.load(u.call);
    u.qt->quantity_box()->setValue(3);
    u.on(TpslBasis::Premium);
    CHECK(u.qt->risk_reward_text() == QString("Risk %1 · Reward %2").arg(fmt::money(315), fmt::money(630)));
    TpslUi::type(u.qt->tp_box(), 6.30);
    TpslUi::type(u.qt->sl_box(), 3.15);
    u.qt->market_button()->click();
    u.opt_bid = 4.25;
    u.opt_ask = 4.40;  // a market entry is reckoned at the ask now, not the box's 4.20
    u.qt->set_tpsl(true);
    CHECK(u.qt->risk_reward_text() == QString::fromUtf8("≈ Risk %1 · ≈ Reward %2").arg(fmt::money(375), fmt::money(570)));
    u.qt->limit_button()->click();
    REQUIRE(u.qt->choose_basis(TpslBasis::Stock));
    u.have_opt = false;  // no estimate for the levels' option prices
    CHECK(u.qt->risk_reward_text() == QString::fromUtf8("≈ Risk — · ≈ Reward —"));
}

TEST_CASE("the bracket's confirmation names the loss if the stop fills there, and when the exits end", "[quicktrade][tpsl][confirm]") {
    // The day after Thanksgiving 2026, 10:30 in New York: the market closes early, at 13:00.
    const Millis day = QDateTime(QDate(2026, 11, 27), QTime(15, 30), QTimeZone::UTC).toMSecsSinceEpoch();
    auto texts = [](ui::BracketConfirmDialog* d) {
        QStringList out;
        for (auto* l : d->findChildren<QLabel*>()) out << l->text();
        return out.join("\n");
    };
    SECTION("an option expiring that day: it and its exits end at the early close") {
        TpslUi u;
        const Instrument today = u.option_on(u.und, 'C', 100, QDate(2026, 11, 27));
        u.load(today);
        u.on();
        u.ack_all();
        u.qt->clock = [day] { return day; };
        QString shown;
        u.answer(false, [&](ui::BracketConfirmDialog* d) { shown = texts(d); });
        u.qt->buy_button()->click();
        spin(50);
        INFO(shown.toStdString());
        CHECK(shown.contains("Loss if filled at stop"));
        CHECK_FALSE(shown.contains("Max loss at stop"));
        CHECK(shown.contains("The option expires today: it and its exits end at the close (13:00 ET)"));
        CHECK(shown.contains("the option's price falls to its stop"));
    }
    SECTION("a later expiry: the exits are Day orders that end at that close") {
        TpslUi u;
        u.load(u.call);
        u.on();
        u.ack_all();
        u.qt->clock = [day] { return day; };
        QString shown;
        u.answer(false, [&](ui::BracketConfirmDialog* d) { shown = texts(d); });
        u.qt->buy_button()->click();
        spin(50);
        INFO(shown.toStdString());
        CHECK(shown.contains("the exits end at today's close (13:00 ET)"));
        CHECK(shown.contains(fmt::money_signed(-105)));  // (3.15 − 4.20) × 100
    }
}

TEST_CASE("Enter in a level box sends nothing, and the wheel without focus changes nothing", "[quicktrade][tpsl][keyboard]") {
    TpslUi u;
    u.load(u.call);
    u.on();
    u.ack_all();
    REQUIRE(u.qt->buy_button()->isEnabled());
    u.answer(true);
    for (auto* box : {u.qt->tp_box(), u.qt->sl_box()}) {
        box->setFocus();
        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(box, &enter);
        spin(20);
    }
    CHECK(u.dialogs == 0);
    CHECK(u.router->brackets.empty());
    u.qt->setFocus();
    const double before = u.qt->tp_level();
    QWheelEvent wheel(QPointF(5, 5), u.qt->tp_box()->mapToGlobal(QPointF(5, 5)), QPoint(), QPoint(0, 120), Qt::NoButton, Qt::NoModifier,
                      Qt::NoScrollPhase, false);
    QApplication::sendEvent(u.qt->tp_box(), &wheel);
    spin(20);
    CHECK(u.qt->tp_level() == before);
    CHECK(u.qt->tp_following());
    CHECK_FALSE(u.qt->buy_button()->isDefault());
    CHECK_FALSE(u.qt->buy_button()->autoDefault());
}

TEST_CASE("a level box with no level yet is blank and takes what is typed where it is clicked", "[quicktrade][tpsl][keyboard]") {
    // No estimate: Stock price's following rows have no level. The box is blank: beside a dash nothing typed was a number, so
    // a click into the box (the cursor there, nothing selected) couldn't type a level at all.
    TpslUi u;
    u.load(u.call);
    u.on(TpslBasis::Premium);
    u.have_opt = false;
    REQUIRE(u.qt->choose_basis(TpslBasis::Stock));
    REQUIRE(wait_for([&] { return u.qt->underlying_form()->contract().has_value(); }));
    for (const bool tp : {true, false}) {
        auto* box = tp ? u.qt->tp_box() : u.qt->sl_box();
        auto* edit = box->findChild<QLineEdit*>();
        REQUIRE(edit);
        CHECK(edit->text().isEmpty());
        box->setFocus(Qt::MouseFocusReason);
        edit->deselect();
        edit->end(false);
        const QString typed = tp ? "103.5" : "97.25";
        for (const QChar ch : typed) {
            QKeyEvent press(QEvent::KeyPress, 0, Qt::NoModifier, QString(ch));
            QApplication::sendEvent(edit, &press);
        }
        CHECK(edit->text() == typed);
        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(box, &enter);
        spin(20);
    }
    CHECK(u.qt->tp_level() == 103.50);
    CHECK(u.qt->sl_level() == 97.25);
    CHECK_FALSE(u.qt->row_at_fault(true));
    CHECK_FALSE(u.qt->row_at_fault(false));
}

TEST_CASE("with TP / SL on the panel asks for the underlying's bid and ask live until it no longer needs them",
          "[quicktrade][tpsl][live]") {
    // Stock price's check reads the stock's bid and ask, strict and fresh, and the estimates read them too; the chain's
    // underlying row asks for its trades only. Seen on IB paper: without this the stock's bid went stale and BUY was off.
    TpslUi u;
    const QString key = QString::number(u.und.id);
    auto quotes = [&] { return (u.hub.demand_channels("snapshot", key) & hub::QuotesChannel) != 0; };
    auto none = [&] { return !quotes(); };
    u.load(u.call);
    CHECK(none());  // TP / SL off
    u.on(TpslBasis::Stock);
    REQUIRE(wait_for(quotes));
    u.qt->hide();
    REQUIRE(wait_for(none));
    u.qt->show();
    REQUIRE(wait_for(quotes));
    u.qt->set_tpsl(false);
    REQUIRE(wait_for(none));
    u.qt->set_tpsl(true);
    REQUIRE(wait_for(quotes));
    u.qt->choose_basis(TpslBasis::Premium);  // the estimates and a basis change read them as well
    CHECK(quotes());
    u.qt->clear();
    REQUIRE(wait_for(none));
}

TEST_CASE("the TP / SL fields come in reading order after Market, before BUY", "[quicktrade][tpsl][keyboard]") {
    TpslUi u;
    u.load(u.call);
    u.on();
    QStringList order;
    QWidget* w = u.qt->market_button();
    for (int i = 0; i < 5; ++i) {
        w = w->nextInFocusChain();
        // A spin box's own line edit takes the focus with its box: not a field of its own.
        while (w && ((w->focusPolicy() & Qt::TabFocus) == 0 || qobject_cast<QAbstractSpinBox*>(w->parentWidget())))
            w = w->nextInFocusChain();
        if (w) order << w->objectName();
    }
    CHECK(order == QStringList{"qt_tpsl", "qt_tpsl_basis", "qt_tp", "qt_sl", "qt_buy"});
}

TEST_CASE("the switch and the basis are saved with the option chain window", "[quicktrade][tpsl][state]") {
    TpslUi u;
    u.qt->restore_tpsl(QJsonObject{{"on", true}, {"basis", "stock"}});
    CHECK(u.qt->tpsl_wanted());
    const auto o = u.qt->tpsl_state();
    CHECK(o.value("on").toBool());
    CHECK(o.value("basis").toString() == "stock");
    u.qt->restore_tpsl(QJsonObject{});
    CHECK_FALSE(u.qt->tpsl_wanted());
}

TEST_CASE("the Orders dock says why a bracket whose orders don't fit together can only be cancelled", "[quicktrade][tpsl][orders]") {
    TpslUi u;
    u.load(u.call);
    u.on();
    u.ack_all();
    u.answer(true);
    u.qt->buy_button()->click();
    spin(50);
    REQUIRE(u.router->brackets.size() == 1);
    const QString id = u.router->brackets[0][0].request.bracket_id;
    REQUIRE(u.svc->bracket_problem(id).isEmpty());
    ui::OrdersModel model(u.svc.get());
    model.set_view(ui::OrdersModel::Working, {});
    int row = -1;
    for (int r = 0; r < model.rowCount(); ++r)
        if (model.order(r) && model.order(r)->request.bracket_id == id && model.order(r)->request.bracket_role == market::BracketRole::Entry) row = r;
    REQUIRE(row >= 0);
    const int status = int(model.columns().indexOf("Status"));
    CHECK_FALSE(model.data(model.index(row, status), Qt::DisplayRole).toString().contains("cancel only"));
    // The stored legs carry a basis this build doesn't know (as a newer build would leave them): the group no longer fits.
    u.qt.reset();  // the panel holds the service
    u.svc.reset();
    u.journal->flush();
    u.journal.reset();
    {
        std::lock_guard l(u.s.user->mutex());
        REQUIRE(u.s.user->db().exec("UPDATE order_op SET payload_json = replace(payload_json, '\"exit_basis\":\"premium\"', "
                                    "'\"exit_basis\":\"sideways\"')"));
    }
    u.journal = std::make_unique<orders::OrderJournal>(*u.s.user);
    u.svc = std::make_unique<orders::OrderService>(u.hub, *u.journal, u.s.user.get());
    orders::OrderService::Env env;
    env.now = [] { return wall(); };
    env.quote = [&u](const Instrument& in) { return u.quote(in); };
    u.svc->set_env(env);
    u.svc->add_router(u.router.get());
    REQUIRE(wait_for([&] { return u.svc->paper_of(u.broker_id, u.account) != market::PaperFlag::Unknown; }));
    CHECK_FALSE(u.svc->bracket_problem(id).isEmpty());
    ui::OrdersModel again(u.svc.get());
    again.set_view(ui::OrdersModel::Working, {});
    QStringList states;
    for (const auto& o : u.svc->orders()) states << o.order_ref + " " + market::order_state_name(o.state) + " " + o.request.bracket_id;
    INFO(states.join(", ").toStdString() << " rows " << again.rowCount());
    row = -1;
    for (int r = 0; r < again.rowCount(); ++r)
        if (again.order(r) && again.order(r)->request.bracket_id == id && again.order(r)->working()) row = r;
    REQUIRE(row >= 0);
    CHECK(again.data(again.index(row, status), Qt::DisplayRole).toString().endsWith(" · cancel only"));
    CHECK(again.data(again.index(row, status), Qt::ToolTipRole).toString().contains("don't fit together"));
}

// ================================================================ a broker that takes one side of an option (IB's 201)
namespace {
bool warns_one_side(const TpslUi& u, Side side) {
    orders::Draft d = u.qt->draft(side);
    d.request.quantity = 1;  // the panel's own goes to 0 after an order
    for (const auto& i : u.svc->validate(d))
        if (i.code == "option.one_side") return i.level == Issue::Warning;
    return false;
}
// What IB sent for a buy against a bracket's exits (paper, 2026-12-24): Inactive, the 201, then the completed order.
void broker_says(TpslUi& u, const QString& ref, market::OrderState state, const QString& status, const QString& message, const QString& source) {
    market::OrderUpdate up;
    up.handle = {u.broker_id, ref, u.svc->order(ref)->broker_order_id};
    up.account = u.account;
    up.state = state;
    up.broker_status = status;
    up.message = message;
    up.source = source;
    up.perm_ref = "9001";
    if (source == "error") up.warning_only = up.change_refused = true;
    up.time = wall();
    u.hub.publish(market::OrdersTopic{u.broker_id}, up);
    spin(30);
}
}  // namespace

TEST_CASE("a buy against an option's open sells is warned about where the broker takes one side only", "[quicktrade][tpsl][oneside]") {
    TpslUi u;
    auto caps = u.broker->capabilities();
    caps.option_one_side = true;
    u.router->caps = caps;
    u.load(u.call);
    CHECK_FALSE(warns_one_side(u, Side::Buy));
    u.on(TpslBasis::Premium);
    u.qt->quantity_box()->setValue(2);
    TpslUi::type(u.qt->price_box(), 4.10);  // rests inside the spread
    u.ack_all();
    u.answer(true);
    u.qt->buy_button()->click();
    spin(50);
    REQUIRE(u.router->brackets.size() == 1);
    const QString entry = u.router->brackets[0][0].request.order_ref;
    REQUIRE(wait_for([&] { return u.svc->order(entry) && !u.svc->order(entry)->broker_order_id.isEmpty(); }));
    u.qt->set_tpsl(false);
    // The entry is open and its exits are held for it: a sell is on the other side, another buy isn't.
    CHECK_FALSE(warns_one_side(u, Side::Buy));
    CHECK(warns_one_side(u, Side::Sell));
    u.broker->fill(u.svc->order(entry)->broker_order_id, 2, 4.10);
    REQUIRE(wait_for([&] { return u.svc->position(u.broker_id, u.account, u.call.code) == std::optional<double>(2); }));
    REQUIRE(wait_for([&] { return u.svc->order(entry)->state == market::OrderState::Filled; }));
    // Filled: the exits are open sells.
    CHECK(warns_one_side(u, Side::Buy));
    CHECK_FALSE(warns_one_side(u, Side::Sell));

    SECTION("BUY waits for the warning's box") {
        u.qt->quantity_box()->setValue(1);
        spin(20);
        CHECK(u.qt->status_text().contains("the broker refuses orders on both sides of one option"));
        CHECK_FALSE(u.qt->buy_button()->isEnabled());
        u.ack_all();
        CHECK(u.qt->buy_button()->isEnabled());
    }
    SECTION("another bracket's entry too") {
        u.on(TpslBasis::Premium);
        u.qt->quantity_box()->setValue(1);
        spin(20);
        CHECK(u.codes().contains(QString::number(int(Issue::Warning)) + ":option.one_side"));
    }
    SECTION("not another contract, nor once the exits ended") {
        orders::Draft d = u.qt->draft(Side::Buy);
        d.request.instrument = u.put;
        d.request.quantity = 1;
        for (const auto& i : u.svc->validate(d)) CHECK(i.code != "option.one_side");
        u.svc->cancel(u.router->brackets[0][1].request.order_ref);
        u.svc->cancel(u.router->brackets[0][2].request.order_ref);
        REQUIRE(wait_for([&] { return !warns_one_side(u, Side::Buy); }));
    }
    SECTION("nor where the broker takes both sides") {
        u.router->caps.reset();
        CHECK_FALSE(warns_one_side(u, Side::Buy));
    }
}

TEST_CASE("Quick Trade says that the broker rejected the order it sent, and why", "[quicktrade][sent]") {
    TpslUi u;
    u.load(u.call);
    u.qt->quantity_box()->setValue(3);
    TpslUi::type(u.qt->price_box(), 4.10);
    u.qt->on_confirm_dialog = [](ui::OrderConfirmDialog* d) { QTimer::singleShot(0, d, [d] { d->place_button()->click(); }); };
    REQUIRE(u.qt->buy_button()->isEnabled());
    u.qt->buy_button()->click();
    REQUIRE(wait_for([&] { return u.qt->status_text() == "Order sent. Follow it in the Orders panel."; }));
    const QString ref = u.qt->last_order_ref();
    REQUIRE(wait_for([&] { return u.svc->order(ref)->state == market::OrderState::Working; }));
    u.router->mute_reconcile = true;
    const QString why = "Cannot have open orders on both sides of the same US Option contract.";
    broker_says(u, ref, market::OrderState::Unknown, "Inactive", "Inactive: TWS isn't working this order. Check it in TWS.", "order_status");
    CHECK(u.qt->status_text() == "Order sent. Follow it in the Orders panel.");
    broker_says(u, ref, market::OrderState::Unknown, {}, "Order rejected - reason:" + why + " (201)", "error");
    CHECK(u.qt->status_text().startsWith("The broker reported a problem with BUY 3 "));

    SECTION("rejected") {
        broker_says(u, ref, market::OrderState::Rejected, "Rejected by System:\n" + why, why, "completed_order");
        REQUIRE(u.svc->order(ref)->state == market::OrderState::Rejected);
        CHECK(u.qt->status_text() == "Rejected by the broker: BUY 3 " + u.call.display_name() + ". " + why);
        // Said once: a change to the form clears it, and a repeat doesn't bring it back.
        u.qt->quantity_box()->setValue(1);
        spin(20);
        CHECK_FALSE(u.qt->status_text().contains("Rejected"));
        broker_says(u, ref, market::OrderState::Rejected, "Rejected by System: " + why, why, "completed_order");
        CHECK_FALSE(u.qt->status_text().contains("Rejected"));

        // The Orders window: the reason is in every column's tooltip, not only Status.
        ui::OrdersModel m(u.svc.get());
        m.set_view(ui::OrdersModel::Closed, {});
        REQUIRE(m.rowCount() == 1);
        CHECK(m.data(m.index(0, int(m.columns().indexOf("Status"))), Qt::DisplayRole).toString() == "Rejected");
        for (int c = 0; c < m.columnCount(); ++c) {
            INFO(m.columns()[c].toStdString());
            CHECK(m.data(m.index(0, c), Qt::ToolTipRole).toString().contains(why));
        }
    }
    SECTION("it works after all") {
        broker_says(u, ref, market::OrderState::Working, "Submitted", {}, "order_status");
        CHECK(u.qt->status_text() == "Order sent. Follow it in the Orders panel.");
    }
}

TEST_CASE("Quick Trade names the leg of a bracket the broker rejected", "[quicktrade][tpsl][sent]") {
    TpslUi u;
    u.load(u.call);
    u.on(TpslBasis::Premium);
    TpslUi::type(u.qt->price_box(), 4.10);
    u.ack_all();
    u.answer(true);
    u.qt->buy_button()->click();
    REQUIRE(wait_for([&] { return u.qt->status_text().startsWith("Bracket sent"); }));
    const QString entry = u.router->brackets[0][0].request.order_ref;
    REQUIRE(wait_for([&] { return u.svc->order(entry)->state == market::OrderState::Working; }));
    broker_says(u, entry, market::OrderState::Rejected, "Rejected by System:\nno", "no", "completed_order");
    CHECK(u.qt->status_text().startsWith("Rejected by the broker: BUY "));
}

// ---------------------------------------------------------------- QB4: the two extra rows at every font size

namespace {

// The app's font (Settings → Appearance) for as long as it is in scope, set as the app sets it.
struct FontSize {
    QFont before{qApp->font()};
    explicit FontSize(double pt) { set(pt); }
    static void set(double pt) {
        ui::UiFont f;
        f.size = pt;
        f.family = qEnvironmentVariable("SWA_SCREENSHOT_FONT");  // the review pictures in a real font, e.g. "Segoe UI"
        ui::apply_ui_font(f);
    }
    ~FontSize() {
        ui::apply_ui_font({});
        qApp->setFont(before);
    }
};

// Nothing the panel shows is cut, squeezed or drawn over something else, and it is no wider than its widest row.
void check_whole(ui::QuickTradePanel* qt) {
    CHECK(qt->width() == qt->minimumSizeHint().width());
    std::vector<QWidget*> shown;
    for (auto* w : qt->findChildren<QWidget*>()) {
        const bool leaf = qobject_cast<QLabel*>(w) || qobject_cast<QAbstractButton*>(w) || qobject_cast<QComboBox*>(w) || qobject_cast<QAbstractSpinBox*>(w);
        if (!leaf || !w->isVisibleTo(qt)) continue;
        if (auto* l = qobject_cast<QLabel*>(w); l && l->text().isEmpty()) continue;
        shown.push_back(w);
    }
    CHECK(shown.size() > 20);
    auto where = [qt](QWidget* w) { return QRect(w->mapTo(qt, QPoint(0, 0)), w->size()); };
    for (std::size_t i = 0; i < shown.size(); ++i) {
        QWidget* w = shown[i];
        INFO(w->objectName().toStdString() << " " << w->width() << "x" << w->height());
        auto* l = qobject_cast<QLabel*>(w);
        if (l && l->wordWrap()) {
            CHECK(l->height() >= l->heightForWidth(l->width()));
        } else {
            CHECK(w->height() >= w->minimumSizeHint().height());
            // A number box is as wide as the number it shows (fit_width), not as the longest its range allows.
            if (auto* box = qobject_cast<ui::LadderSpinBox*>(w)) CHECK(box->width() >= box->width_for(box->text()));
            else if (!qobject_cast<QAbstractSpinBox*>(w)) CHECK(w->width() >= w->minimumSizeHint().width());
        }
        CHECK(where(w).left() >= 0);
        CHECK(where(w).right() < qt->width());
        for (std::size_t k = i + 1; k < shown.size(); ++k) {
            INFO("beside " << shown[k]->objectName().toStdString());
            CHECK_FALSE(where(w).intersects(where(shown[k])));
        }
    }
}

// A confirmation shows every word: each label is as large as its text, the dialog fits the screen with the account strip,
// the countdown and the buttons in view, and what doesn't fit between them can be scrolled to.
void check_whole(QDialog* d) {
    spin(30);  // the scroll area lays its text out over a few turns
    const QRect screen = d->screen()->availableGeometry();
    CHECK(d->width() <= screen.width());
    CHECK(d->height() <= screen.height());
    auto* area = d->findChild<QScrollArea*>("confirm_scroll");
    REQUIRE(area);
    // Sideways only when the dialog is already as wide as the screen (the test's is 800 px).
    if (d->width() < screen.width() - 16) CHECK(area->horizontalScrollBar()->maximum() == 0);
    CHECK(area->horizontalScrollBar()->maximum() >= area->widget()->width() - area->viewport()->width());
    CHECK(area->verticalScrollBar()->maximum() >= area->widget()->height() - area->viewport()->height());
    int seen = 0;
    for (auto* w : d->findChildren<QWidget*>()) {
        auto* l = qobject_cast<QLabel*>(w);
        auto* b = qobject_cast<QPushButton*>(w);
        if ((!l && !b) || !w->isVisibleTo(d)) continue;
        ++seen;
        INFO((l ? l->text() : b->text()).toStdString() << " " << w->width() << "x" << w->height());
        if (l && l->wordWrap()) {
            CHECK(l->height() >= l->heightForWidth(l->width()));
        } else {
            CHECK(w->width() >= w->minimumSizeHint().width());
            CHECK(w->height() >= w->minimumSizeHint().height());
        }
        if (!area->widget()->isAncestorOf(w)) CHECK(d->rect().contains(QRect(w->mapTo(d, QPoint(0, 0)), w->size())));
    }
    CHECK(seen > 8);
}

}  // namespace

TEST_CASE("Quick Trade's TP / SL rows are whole at every font size, in both bases", "[quicktrade][tpsl][font]") {
    for (const double pt : {ui::UiFont::kMinSize, 9.0, 14.0, ui::UiFont::kMaxSize}) {
        DYNAMIC_SECTION(pt << " pt") {
            FontSize font(pt);
            TpslUi u;
            // In a scroll area, as in the chain window.
            QScrollArea area;
            area.setWidgetResizable(true);
            area.setWidget(u.qt.release());
            auto* qt = qobject_cast<ui::QuickTradePanel*>(area.widget());
            struct Back {  // the rig deletes the panel before the services it reads
                TpslUi& u;
                QScrollArea& a;
                ~Back() { u.qt.reset(static_cast<ui::QuickTradePanel*>(a.takeWidget())); }
            } back{u, area};
            area.resize(1200, 300);
            area.show();
            qt->load(u.call, ui::Follow::Ask);
            REQUIRE(wait_for([&] { return qt->form()->contract().has_value(); }));
            const QString long_held = "1,000 contracts · 1,000 in TP/SL · 1,000 in other sells";
            for (const auto basis : {TpslBasis::Premium, TpslBasis::Stock}) {
                qt->set_tpsl(true);
                if (qt->tpsl_basis() != basis) REQUIRE(qt->choose_basis(basis));
                if (basis == TpslBasis::Stock) REQUIRE(wait_for([&] { return qt->underlying_form()->contract().has_value(); }));
                spin(50);
                INFO((basis == TpslBasis::Premium ? "option price" : "stock price"));
                check_whole(qt);
            }
            // A level on the wrong side: the refusal under the buttons, wrapped.
            TpslUi::type(qt->sl_box(), 150);
            spin(50);
            check_whole(qt);
            qt->held_label()->setText(long_held);  // the longest line the panel can show
            spin(50);
            check_whole(qt);
        }
    }
}

TEST_CASE("a new font size reaches Quick Trade while it is open with TP / SL on, and goes back", "[quicktrade][tpsl][font]") {
    FontSize font(9.0);
    TpslUi u;
    u.load(u.call);
    u.on(TpslBasis::Premium);
    spin(50);
    const int before = u.qt->width();
    FontSize::set(ui::UiFont::kMaxSize);
    spin(50);
    CHECK(u.qt->width() > before);
    u.qt->resize(u.qt->width(), u.qt->layout()->heightForWidth(u.qt->width()));
    spin(20);
    check_whole(u.qt.get());
    FontSize::set(9.0);
    spin(50);
    CHECK(u.qt->width() == before);
    check_whole(u.qt.get());
}

TEST_CASE("Quick Trade's confirmations show every word at larger fonts, scrolling when the screen is too small", "[quicktrade][tpsl][font]") {
    const double pt = GENERATE(9.0, 14.0, 20.0);
    INFO(pt << " pt");
    FontSize font(pt);
    {
        TpslUi u;
        u.load(u.call);
        int seen = 0;
        u.qt->on_confirm_dialog = [&](ui::OrderConfirmDialog* d) {
            QTimer::singleShot(0, d, [&, d] {
                ++seen;
                check_whole(d);
                d->reject();
            });
        };
        u.qt->buy_button()->click();
        CHECK(seen == 1);
    }
    for (const auto basis : {TpslBasis::Premium, TpslBasis::Stock}) {
        TpslUi u;
        u.load(u.call);
        u.on(basis);
        u.ack_all();
        INFO(u.codes().join(", ").toStdString());
        REQUIRE(u.qt->buy_button()->isEnabled());
        u.answer(false, [&](ui::BracketConfirmDialog* d) {
            check_whole(d);
            CHECK(d->focusWidget() != d->place_button());
        });
        u.qt->buy_button()->click();
        CHECK(u.in_exec == 1);
        CHECK(u.router->brackets.empty());
    }
}

TEST_CASE("a bracket's confirmation that expires while it is open stays whole", "[quicktrade][tpsl][font]") {
    const double pt = GENERATE(9.0, 20.0);
    FontSize font(pt);
    orders::BracketConfirmation c;
    c.account = "DEMO001";
    c.paper = market::PaperFlag::Paper;
    c.expires_at = 1'000;
    for (auto& leg : c.legs) {
        leg.instrument.code = "AAA";
        leg.quantity = 1;
        leg.limit_price = leg.stop_price = 100;
    }
    Millis now = 0;
    ui::BracketConfirmDialog d(c, {}, [&now] { return now; });
    d.show();
    spin(20);
    check_whole(&d);
    now = 2'000;  // the countdown gives way to a longer line
    REQUIRE(wait_for([&] { return !d.place_button()->isEnabled(); }));
    spin(20);
    CHECK(d.countdown()->text().startsWith("This confirmation expired."));
    check_whole(&d);
}

TEST_CASE("Quick Trade TP / SL screenshots for review", "[.screenshot]") {
    const QString out = qEnvironmentVariable("SWA_SCREENSHOT_DIR", QDir::tempPath());
    for (const bool dark : {true, false}) {
        QPalette pal = qApp->palette();
        if (dark) {
            pal.setColor(QPalette::Window, QColor(30, 33, 40));
            pal.setColor(QPalette::WindowText, QColor(215, 218, 225));
            pal.setColor(QPalette::Base, QColor(22, 24, 30));
            pal.setColor(QPalette::Text, QColor(215, 218, 225));
            pal.setColor(QPalette::Button, QColor(40, 44, 52));
            pal.setColor(QPalette::ButtonText, QColor(215, 218, 225));
        }
        const QPalette old = qApp->palette();
        qApp->setPalette(pal);
        {
            TpslUi u;
            u.load(u.call);
            u.qt->quantity_box()->setValue(2);
            u.on(TpslBasis::Premium);
            spin(100);
            u.qt->grab().save(out + QString("/quicktrade-tpsl-option-%1.png").arg(dark ? "dark" : "light"));
            REQUIRE(u.qt->choose_basis(TpslBasis::Stock));
            spin(100);
            u.qt->grab().save(out + QString("/quicktrade-tpsl-stock-%1.png").arg(dark ? "dark" : "light"));
        }
        qApp->setPalette(old);
    }
    for (const double pt : {ui::UiFont::kMinSize, 9.0, 12.0, 14.0, 18.0, ui::UiFont::kMaxSize}) {  // QB4
        FontSize font(pt);
        TpslUi u;
        u.load(u.call);
        for (const auto basis : {TpslBasis::Premium, TpslBasis::Stock}) {
            u.on(basis);
            spin(100);
            u.qt->resize(u.qt->width(), std::max(u.qt->minimumSizeHint().height(), u.qt->heightForWidth(u.qt->width())));
            u.qt->grab().save(out + QString("/quicktrade-tpsl-%1-%2pt.png").arg(basis == TpslBasis::Stock ? "stock" : "option").arg(pt));
            u.ack_all();
            u.answer(false, [&](ui::BracketConfirmDialog* d) {
                spin(50);
                d->grab().save(out + QString("/quicktrade-tpsl-confirm-%1-%2pt.png").arg(basis == TpslBasis::Stock ? "stock" : "option").arg(pt));
            });
            u.qt->buy_button()->click();
        }
        u.qt->set_tpsl(false);
        u.qt->on_confirm_dialog = [&](ui::OrderConfirmDialog* d) {
            QTimer::singleShot(0, d, [&, d] {
                spin(50);
                d->grab().save(out + QString("/quicktrade-confirm-%1pt.png").arg(pt));
                d->reject();
            });
        };
        spin(50);
        u.qt->buy_button()->click();
    }
}
