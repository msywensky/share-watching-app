// SPDX-License-Identifier: Apache-2.0
// Option brackets on the chart, B10 (docs/bracket-orders-plan.md, decision 0018): the trigger grid, the "≈" option prices,
// the order service's option-bracket rules (bought to open at a limit or at the market, exits that wait for the underlying,
// live data from the broker that watches it), the demo broker's held conditions end to end, a moved level, the store-version guard, the
// ticket's option mode, Settings → Trading's two fields and the working exits on the underlying's chart. Also the order
// ticket's expiry and strike lists and the chart's "Buy SYMBOL call…" and "put…", over the same chain. Offscreen;
// synthetic instruments, quotes and chains, and the demo broker with its test-only conditions switch.
#include <catch_amalgamated.hpp>

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QTimer>
#include <QWheelEvent>

#include "test_support.hpp"
#include "trading_rig.hpp"

#include "chart/chart_view.hpp"
#include "market/black_scholes.hpp"
#include "market/symbology.hpp"
#include "options/options.hpp"
#include "store/db.hpp"
#include "store/stores.hpp"
#include "trading/journal.hpp"
#include "ui/app_context.hpp"
#include "ui/chart_bracket.hpp"
#include "ui/chart_orders.hpp"
#include "ui/chart_window.hpp"
#include "ui/chart_working.hpp"
#include "ui/dialogs.hpp"
#include "ui/option_picker.hpp"
#include "ui/order_ticket.hpp"
#include "ui/quick_trade.hpp"

using namespace swa_test;
using swa::market::BracketRole;
using swa::market::OrderType;
using swa::market::TriggerMethod;
using swa::orders::BracketDraft;
using swa::orders::OptionExits;
using Catch::Approx;

namespace {

constexpr const char* kUnd = "TESTU";

Instrument underlying(InstrumentId id = 1) {
    Instrument in;
    in.id = id;
    in.code = kUnd;
    in.kind = InstrumentKind::Etf;  // as the Nasdaq Trader files mark SPY
    return in;
}

Instrument option_on(const Instrument& und, QChar right, double strike = 580, QDate expiry = QDate(2027, 3, 19), InstrumentId id = 0) {
    Instrument in;
    in.id = id ? id : (right == QChar('C') ? 2 : 3);
    in.code = market::symbology::occ_compact({kUnd, expiry, right, strike});
    in.exchange = "USOPT";
    in.kind = InstrumentKind::Option;
    in.underlying = und.id;
    in.expiry = expiry;
    in.strike = strike;
    in.right = right;
    in.multiplier = 100;
    in.option_root = kUnd;
    return in;
}

demo::DemoBroker::Options conditions(bool on = true) {
    demo::DemoBroker::Options o;
    o.conditional_exits = on;
    return o;
}

// The order service over the demo broker, with the underlying's and the option's quotes apart: the underlying live from
// the demo broker (its provider id), streaming and fresh unless a test says otherwise.
struct OptionRig {
    TradeRig rig;
    Instrument und = underlying();
    Instrument call = option_on(und, 'C'), put = option_on(und, 'P');
    double und_bid{580.00}, und_ask{580.04}, und_last{580.02};
    QString und_provider{"demo"};
    QString und_quote_provider;  // the bid and ask's source when it isn't the last trade's
    bool und_no_quote_source{false};  // no bid and ask came yet: they have no source
    QString und_feed;            // the symbol's feed status, when one was published
    InstrumentId und_quote_id{0};  // when set, the underlying's quote is found by this id only (a store's own id for it)
    bool und_delayed{false}, und_stream{true}, have_und{true};
    Millis und_age{0};
    double opt_bid{9.80}, opt_ask{10.00};
    Millis opt_age{0};  // how old the option's quote is when it is read
    Millis opt_bid_age{0}, opt_ask_age{0};  // added to opt_age for one side only
    QString opt_quote_provider{"demo"};     // the option's bid and ask's source
    QString opt_feed;                       // the option's feed status, when one was published
    bool have_opt{true}, opt_stream{true}, opt_delayed{false};

    explicit OptionRig(bool with_conditions = true) : OptionRig(conditions(with_conditions)) {}
    explicit OptionRig(demo::DemoBroker::Options o) : rig(o) { quotes(); }
    void quotes() {
        auto env = rig.make_env();
        env.quote = [this](const Instrument& in) -> std::optional<market::MarketQuote> {
            market::MarketQuote q;
            if (und_quote_id ? in.id == und_quote_id : in.id == und.id || in.code == und.code) {
                if (!have_und) return std::nullopt;
                q.bid = und_bid;
                q.ask = und_ask;
                q.last = und_last;
                q.bid_time = q.ask_time = q.last_time = rig.clock - und_age;
                q.stream = und_stream;
                q.delayed = und_delayed;
                q.provider = und_provider;
                q.quote_provider = und_no_quote_source ? QString() : und_quote_provider.isEmpty() ? und_provider : und_quote_provider;
                q.feed = und_feed;
                return q;
            }
            if (!in.is_option() || !have_opt) return std::nullopt;
            q.bid = opt_bid;
            q.ask = opt_ask;
            q.last = (opt_bid + opt_ask) / 2;
            q.bid_time = q.ask_time = q.last_time = rig.clock - opt_age;
            q.bid_time -= opt_bid_age;
            q.ask_time -= opt_ask_age;
            q.stream = opt_stream;
            q.delayed = opt_delayed;
            q.provider = "demo";
            q.quote_provider = opt_quote_provider;
            q.feed = opt_feed;
            return q;
        };
        rig.svc->set_env(env);
        // The demo broker fills from the same prices, and judges a condition on the underlying's mid.
        rig.broker->set_quote_fn([this](const Instrument& in) -> std::optional<std::pair<double, double>> {
            if (in.id == und.id || in.code == und.code) return std::pair{und_bid, und_ask};
            if (in.is_option() && have_opt) return std::pair{opt_bid, opt_ask};
            return std::nullopt;
        });
    }
    QString und_ref() {
        QString ref;
        rig.broker->resolve(und, [&](market::BrokerContract c) { ref = c.ref; });
        return ref;
    }
    // Buy 2 of the call (or the put) at 9.90 to open; exits at the market when the underlying reaches the levels.
    BracketDraft draft(bool up = true, double target = kNaN, double stop = kNaN) {
        BracketDraft d;
        d.entry = rig.request(up ? call : put, Side::Buy, 2, 9.90);
        d.entry.tif = market::Tif::Day;
        OptionExits x;
        x.underlying = und;
        x.underlying_ref = und_ref();
        x.target_level = std::isfinite(target) ? target : up ? 585.50 : 574.50;
        x.stop_level = std::isfinite(stop) ? stop : up ? 577.25 : 583.00;
        d.option = x;
        d.exit_basis = market::ExitBasis::Underlying;
        return d;
    }
    // Decision 0020: buy 2 of the call (or the put) at 9.90 to open; a limit take profit at 12.00 and a stop at 8.00, both
    // on the option's own price.
    BracketDraft premium_draft(bool up = true) {
        BracketDraft d;
        d.entry = rig.request(up ? call : put, Side::Buy, 2, 9.90);
        d.entry.tif = market::Tif::Day;
        d.target_price = 12.00;
        d.stop_type = OrderType::Stop;
        d.stop_price = 8.00;
        d.exit_basis = market::ExitBasis::Premium;
        return d;
    }
    QVector<Issue> issues(const BracketDraft& d, const QSet<QString>& acks = {}) { return rig.svc->validate_bracket(d, acks); }
    // Sent with its warnings acknowledged, as the confirmation does once they are read.
    swa::orders::BracketSubmitResult send_acked(const BracketDraft& d) {
        QSet<QString> acks;
        for (const auto& i : issues(d))
            if (i.level == Issue::Warning) acks.insert(i.code);
        return send(d, acks);
    }
    // The app stops and starts again on the same database, after `sql` changed its journal (empty: no change).
    void restart_with(const QString& sql = {}) {
        rig.svc.reset();
        rig.journal->flush();
        rig.journal.reset();
        if (!sql.isEmpty()) {
            std::lock_guard l(rig.user->mutex());
            REQUIRE(rig.user->db().exec(sql));
        }
        rig.make_service();
        REQUIRE(rig.spin_until([this] { return rig.svc->paper_of(rig.broker_id, rig.account) != market::PaperFlag::Unknown; }));
        quotes();
    }
    swa::orders::BracketSubmitResult send(const BracketDraft& d, const QSet<QString>& acks = {}) {
        QVector<Issue> list;
        auto c = rig.svc->confirm_bracket(d, acks, &list);
        if (!c) {
            swa::orders::BracketSubmitResult r;
            r.message = "not confirmed: " + codes(list);
            return r;
        }
        return rig.svc->submit_bracket(*c);
    }
    bool working(const swa::orders::BracketSubmitResult& r) {
        for (const auto& ref : r.order_refs)
            if (rig.order(ref).state != OrderState::Working) return false;
        return true;
    }
};

bool refused(const QVector<Issue>& list) {
    return std::any_of(list.cbegin(), list.cend(), [](const Issue& i) { return i.level == Issue::Refusal; });
}

}  // namespace

// ================================================================ the pieces
TEST_CASE("a trigger's text shows its level as sent: four places below $1", "[trading][bracket][option]") {
    market::PriceTrigger t;
    t.symbol = "PENNY";
    t.at_or_above = true;
    t.price = 0.5025;
    CHECK(market::trigger_text(t) == QString::fromUtf8("PENNY ≥ 0.5025"));
    t.price = 585.5;
    CHECK(market::trigger_text(t) == QString::fromUtf8("PENNY ≥ 585.50"));
    CHECK(market::trigger_text(t, 3) == QString::fromUtf8("PENNY ≥ 585.500"));
}

TEST_CASE("trigger levels are on a stock's grid: a cent from $1, a hundredth of a cent below", "[trading][bracket][option]") {
    CHECK(market::trigger_increment(585.5) == Approx(0.01));
    CHECK(market::trigger_increment(0.5) == Approx(0.0001));
    CHECK(market::on_trigger_grid(585.50));
    CHECK(market::on_trigger_grid(0.1234));
    CHECK_FALSE(market::on_trigger_grid(585.505));
    CHECK_FALSE(market::on_trigger_grid(kNaN));
    CHECK_FALSE(market::on_trigger_grid(0));
    CHECK(market::snap_trigger(585.506) == Approx(585.51));
    market::PriceTrigger t;
    t.symbol = kUnd;
    t.at_or_above = true;
    t.price = 585.5;
    CHECK(market::trigger_text(t) == QString::fromUtf8("TESTU ≥ 585.50"));
    t.at_or_above = false;
    CHECK(market::trigger_text(t) == QString::fromUtf8("TESTU ≤ 585.50"));
    t.symbol.clear();
    CHECK(market::trigger_text(t).startsWith("the underlying"));
    CHECK(market::trigger_method_name(TriggerMethod::Midpoint) == "midpoint");
}

TEST_CASE("the ≈ option prices are Black-Scholes at the option's implied volatility now", "[ui][bracket][option]") {
    const double years = 60.0 / 365, rate = 0.04;
    const double mid = market::bs::price({580, 580, years, rate, 0.18, true});
    const auto iv = ui::option_iv(580, 580, years, rate, true, mid);
    REQUIRE(iv);
    CHECK(*iv == Approx(0.18).epsilon(1e-4));
    // At today's price the estimate is the mid; a call is worth more above it and less below, a put the other way.
    CHECK(ui::option_estimate(580, 580, years, rate, true, *iv) == Approx(mid).epsilon(1e-6));
    CHECK(ui::option_estimate(590, 580, years, rate, true, *iv) > mid);
    CHECK(ui::option_estimate(570, 580, years, rate, true, *iv) < mid);
    // Nothing without the inputs.
    CHECK_FALSE(ui::option_iv(580, 580, 0, rate, true, mid));
    CHECK_FALSE(ui::option_iv(580, 580, years, rate, true, kNaN));
    CHECK(std::isnan(ui::option_estimate(580, 580, years, rate, true, kNaN)));
}

TEST_CASE("an option bracket starts on the first expiry after today", "[ui][bracket][option]") {
    const QDate today(2026, 12, 21);
    CHECK(ui::default_bracket_expiry({today, today.addDays(4), today.addDays(11)}, today) == today.addDays(4));
    CHECK(ui::default_bracket_expiry({today.addDays(11), today.addDays(4)}, today) == today.addDays(4));
    CHECK(ui::default_bracket_expiry({today}, today) == today);  // only today's: that one
    CHECK(ui::default_bracket_expiry({today.addDays(-3)}, today) == QDate());
    CHECK(ui::default_bracket_expiry({}, today) == QDate());
}

TEST_CASE("an option bracket's legs: the option bought with no trigger, each exit waiting for the underlying", "[trading][bracket][option]") {
    OptionRig o;
    SECTION("a call: the target above, the stop below, market exits") {
        auto d = o.draft(true);
        d.entry.trigger = market::PriceTrigger{};  // never carried by the entry
        const auto legs = d.legs();
        CHECK_FALSE(legs[0].trigger);
        CHECK(legs[0].instrument.code == o.call.code);
        for (int k = 1; k < 3; ++k) {
            const auto& x = legs[k];
            CHECK(x.side == Side::Sell);
            CHECK(x.quantity == 2);
            CHECK(x.type == OrderType::Market);
            CHECK(std::isnan(x.limit_price));
            CHECK(x.instrument.code == o.call.code);
            REQUIRE(x.trigger);
            CHECK(x.trigger->instrument == o.und.id);
            CHECK(x.trigger->symbol == kUnd);
            CHECK(x.trigger->contract_ref == o.und_ref());
            CHECK(x.trigger->method == TriggerMethod::Last);
            CHECK(x.trigger->regular_hours_only);
        }
        CHECK(legs[1].trigger->at_or_above);
        CHECK(legs[1].trigger->price == Approx(585.50));
        CHECK_FALSE(legs[2].trigger->at_or_above);
        CHECK(legs[2].trigger->price == Approx(577.25));
    }
    SECTION("a put: the target below, the stop above") {
        const auto legs = o.draft(false).legs();
        CHECK_FALSE(legs[1].trigger->at_or_above);
        CHECK(legs[2].trigger->at_or_above);
    }
    SECTION("limit exits carry their own limits") {
        auto d = o.draft(true);
        d.option->exit_type = OrderType::Limit;
        d.option->target_limit = 14.20;
        d.option->stop_limit = 6.10;
        d.option->method = TriggerMethod::Midpoint;
        d.option->regular_hours_only = false;
        const auto legs = d.legs();
        CHECK(legs[1].type == OrderType::Limit);
        CHECK(legs[1].limit_price == Approx(14.20));
        CHECK(legs[2].limit_price == Approx(6.10));
        CHECK(legs[1].trigger->method == TriggerMethod::Midpoint);
        CHECK_FALSE(legs[2].trigger->regular_hours_only);
    }
}

// ================================================================ the order service's rules
TEST_CASE("the order service takes an option bracket only where the broker holds its exits", "[trading][bracket][option]") {
    SECTION("a broker that holds conditions: accepted") {
        OptionRig o;
        const auto list = o.issues(o.draft());
        INFO(codes(list).toStdString());
        CHECK_FALSE(refused(list));
        CHECK(has(list, "bracket.order", Issue::Pass));
    }
    SECTION("a broker that doesn't: refused") {
        OptionRig o(false);
        const auto list = o.issues(o.draft());
        CHECK(has(list, "bracket.options", Issue::Refusal));
    }
}

TEST_CASE("an option bracket buys to open at a limit, its levels in order and not yet reached", "[trading][bracket][option]") {
    OptionRig o;
    auto d = o.draft();
    QString code;
    SECTION("a sell entry") {
        d.entry.side = Side::Sell;
        code = "bracket.option.side";
    }
    SECTION("a stop entry") {
        d.entry.type = OrderType::Stop;
        d.entry.stop_price = 10.50;
        d.entry.limit_price = kNaN;
        code = "bracket.option.entry";
    }
    SECTION("another stock's price") {
        d.option->underlying.id = 99;
        d.option->underlying.code = "OTHER";
        code = "bracket.option.underlying";
    }
    SECTION("a level off the grid") {
        d.option->target_level = 585.505;
        code = "take_profit.trigger.tick";
    }
    SECTION("a missing level") {
        d.option->stop_level = kNaN;
        code = "stop_loss.trigger";
    }
    SECTION("the stop above the target on a call") {
        d.option->target_level = 581.00;
        d.option->stop_level = 586.00;
        code = "bracket.exits.order";
    }
    SECTION("a target the underlying has reached") {
        d.option->target_level = 580.01;  // the last is 580.02
        code = "bracket.option.target";
    }
    SECTION("a stop the underlying has reached") {
        d.option->stop_level = 580.01;
        o.und_last = 580.00;  // the last trade is below it (the mid, 580.02, isn't): either fires the stop
        code = "bracket.option.stop";
    }
    SECTION("a put's target the underlying has reached") {
        d = o.draft(false, 580.10, 583.00);
        code = "bracket.option.target";
    }
    SECTION("an option without its exits' levels") {
        d.option.reset();
        code = "bracket.option.exits";
    }
    SECTION("a stock's bracket with option exits") {
        auto s = o.draft();
        s.entry = o.rig.request(o.und, Side::Buy, 10, 579.50);
        s.target_price = 585;
        s.stop_price = 575;
        d = s;
        code = "bracket.option.exits";
    }
    const auto list = o.issues(d);
    INFO(codes(list).toStdString());
    CHECK(has(list, code, Issue::Refusal));
}

TEST_CASE("an option bracket needs the underlying live from the broker that watches it", "[trading][bracket][option]") {
    OptionRig o;
    SECTION("no quote") { o.have_und = false; }
    SECTION("another source's quote") { o.und_provider = "alpaca"; }
    SECTION("a delayed quote") { o.und_delayed = true; }
    SECTION("a stale quote") { o.und_age = 10 * 60 * 1000; }
    SECTION("a snapshot, not the stream") { o.und_stream = false; }
    SECTION("a quote older than the trading limit, though the display allows ten minutes") {
        o.rig.svc->set_freshness_ms(10 * 60 * 1000);
        o.und_age = 10 * 1000;  // the live-order limit is 5 s by default
    }
    SECTION("the bid and ask from another source than the last trade") { o.und_quote_provider = "alpaca"; }
    SECTION("the broker's feed for it offline (its connection lost)") { o.und_feed = "offline"; }
    SECTION("the broker's feed for it only a snapshot") { o.und_feed = "snapshot"; }
    SECTION("an underlying the symbol list doesn't know") {
        auto d = o.draft();
        d.option->underlying.id = 0;
        const auto list = o.issues(d);
        CHECK(has(list, "bracket.option.data", Issue::Refusal));
        return;
    }
    const auto list = o.issues(o.draft());
    INFO(codes(list).toStdString());
    CHECK(has(list, "bracket.option.data", Issue::Refusal));
    CHECK_FALSE(has(list, "bracket.order", Issue::Pass));
}

TEST_CASE("missing live prices are said in short, and that the market is closed when it is", "[trading][bracket][option]") {
    OptionRig o;
    auto why = [&] {
        for (const auto& i : o.issues(o.draft()))
            if (i.code == "bracket.option.data") return i.text;
        return QString();
    };
    const QString yet = "No live bid and ask for TESTU yet.", closed = "No live bid and ask for TESTU: the market is closed.";
    SECTION("no quote at all") { o.have_und = false; }
    SECTION("a quote without a bid and ask from anyone") { o.und_no_quote_source = true; }
    SECTION("no bid") { o.und_bid = kNaN; }
    if (!o.have_und || o.und_no_quote_source || std::isnan(o.und_bid)) {
        CHECK(why() == yet);
        o.rig.session = false;
        CHECK(why() == closed);
        o.rig.session_known = false;  // hours that aren't known say nothing about the market
        CHECK(why() == yet);
    }
    SECTION("an old quote: the market is closed, or the reason") {
        o.und_age = 10 * 60 * 1000;
        CHECK(why().contains("older than"));
        o.rig.session = false;
        CHECK(why() == closed);
    }
    SECTION("no last trade") {
        o.und_last = kNaN;
        CHECK(why() == "No live last trade for TESTU yet.");
    }
    SECTION("another provider's data still names it and the setting") {
        o.und_provider = "alpaca";
        o.rig.session = false;
        CHECK(why().contains("comes from alpaca"));
        CHECK(why().contains("Settings"));
    }
}

TEST_CASE("the live-data rule takes a streaming feed and a quote within the trading limit", "[trading][bracket][option]") {
    OptionRig o;
    o.und_feed = "live";
    o.und_age = 4 * 1000;
    const auto list = o.issues(o.draft());
    INFO(codes(list).toStdString());
    CHECK_FALSE(refused(list));
    CHECK(has(list, "bracket.order", Issue::Pass));
}

TEST_CASE("with the last-trade method, a level inside the bid and ask is reached at the next print", "[trading][bracket][option]") {
    OptionRig o;  // TESTU 580.00 × 580.04, last 580.02
    SECTION("last trade: a target at 580.03 is refused") {
        auto d = o.draft(true, 580.03, 577.25);
        d.option->method = market::TriggerMethod::Last;
        CHECK(has(o.issues(d), "bracket.option.target", Issue::Refusal));
    }
    SECTION("midpoint: the mid is 580.02, so a target at 580.03 waits") {
        auto d = o.draft(true, 580.03, 577.25);
        d.option->method = market::TriggerMethod::Midpoint;
        const auto list = o.issues(d);
        INFO(codes(list).toStdString());
        CHECK_FALSE(refused(list));
    }
    SECTION("last trade: a stop at 580.01 is refused") {
        auto d = o.draft(true, 585.50, 580.01);
        d.option->method = market::TriggerMethod::Last;
        CHECK(has(o.issues(d), "bracket.option.stop", Issue::Refusal));
    }
}

TEST_CASE("an option bracket's market exits aren't market orders now: the session isn't checked for them", "[trading][bracket][option]") {
    OptionRig o;
    o.rig.session = false;
    const auto list = o.issues(o.draft());
    INFO(codes(list).toStdString());
    for (const auto& i : list) CHECK_FALSE((i.level == Issue::Refusal && i.code.endsWith("market.session")));
}

TEST_CASE("an option bracket's entry may be a market order, with a market order's own checks", "[trading][bracket][option]") {
    OptionRig o;
    auto d = o.draft();
    d.entry.type = OrderType::Market;
    d.entry.limit_price = kNaN;
    SECTION("in the regular session: taken; it fills at the ask and its exits stay held, each with its condition") {
        const auto list = o.issues(d);
        INFO(codes(list).toStdString());
        CHECK_FALSE(refused(list));
        const auto r = o.send(d);
        INFO(r.message.toStdString());
        REQUIRE(r.sent);
        REQUIRE(r.order_refs.size() == 3);
        CHECK(o.rig.order(r.order_refs[0]).request.type == OrderType::Market);
        CHECK(o.rig.order(r.order_refs[0]).request.side == Side::Buy);
        REQUIRE(o.rig.spin_until([&] { return o.rig.order(r.order_refs[0]).state == OrderState::Filled; }));
        CHECK(o.rig.order(r.order_refs[0]).avg_fill() == Approx(10.00));
        for (int k = 1; k < 3; ++k) {
            REQUIRE(o.rig.order(r.order_refs[k]).request.trigger);
            CHECK(o.rig.order(r.order_refs[k]).request.side == Side::Sell);
            CHECK(o.rig.order(r.order_refs[k]).filled() == 0);
        }
    }
    SECTION("outside the regular session: refused, as any market order") {
        o.rig.session = false;
        const auto list = o.issues(d);
        INFO(codes(list).toStdString());
        CHECK(has(list, "market.session", Issue::Refusal));
    }
    SECTION("a stop entry is still refused") {
        d.entry.type = OrderType::Stop;
        d.entry.stop_price = 10.50;
        CHECK(has(o.issues(d), "bracket.option.entry", Issue::Refusal));
    }
    SECTION("no ask: said, as a notice") {
        o.opt_ask = kNaN;
        const auto list = o.issues(d);
        INFO(codes(list).toStdString());
        CHECK(has(list, "bracket.option.ask", Issue::Notice));
        o.opt_ask = 10.00;
        CHECK_FALSE(has(o.issues(d), "bracket.option.ask", Issue::Notice));
    }
    SECTION("live: the option's quote must be fresh and real-time, when confirmed and when written") {
        o.rig.go_live();
        o.opt_age = 60'000;  // a minute old; the live market order's limit is seconds
        auto list = o.issues(d);
        INFO(codes(list).toStdString());
        CHECK(has(list, "market.quote", Issue::Refusal));
        o.opt_age = 0;
        list = o.issues(d);
        CHECK_FALSE(has(list, "market.quote", Issue::Refusal));
        // Confirmed on a fresh quote; stale by the time the router writes it: nothing goes out.
        demo::DemoBroker::Faults slow;
        slow.delay_dispatch_ms = 300;
        o.rig.broker->set_faults(slow);
        o.rig.svc->set_ack_timeout_ms(5000);  // the rig's 200 ms would end the wait before the router writes
        QSet<QString> acks;
        for (const auto& i : list)
            if (i.level == Issue::Warning) acks.insert(i.code);
        const auto r = o.send(d, acks);
        INFO(r.message.toStdString());
        REQUIRE(r.sent);
        o.rig.clock += 60'000;  // the quote confirmed on is a minute old when the router writes
        REQUIRE(o.rig.spin_until([&] { return o.rig.order(r.order_refs[0]).state != OrderState::Submitting; }, 2500));
        for (const auto& ref : r.order_refs) CHECK(o.rig.order(ref).state == OrderState::Rejected);
        CHECK(o.rig.order(r.order_refs[0]).message.contains("quote went stale"));
        CHECK(o.rig.broker->dispatched() == 0);
    }
}

TEST_CASE("limit exits warn, and exits outside regular hours are a notice", "[trading][bracket][option]") {
    OptionRig o;
    auto d = o.draft();
    d.option->exit_type = OrderType::Limit;
    d.option->target_limit = 14.00;
    d.option->stop_limit = 6.00;
    d.option->regular_hours_only = false;
    auto list = o.issues(d);
    INFO(codes(list).toStdString());
    CHECK(has(list, "bracket.option.limit", Issue::Warning));
    CHECK(has(list, "bracket.option.hours", Issue::Notice));
    CHECK(swa::orders::blocks(list, {}));
    CHECK_FALSE(swa::orders::blocks(o.issues(d, {"bracket.option.limit"}), {"bracket.option.limit"}));
    // A watched midpoint is judged on the mid.
    d.option->exit_type = OrderType::Market;
    d.option->method = TriggerMethod::Midpoint;
    CHECK_FALSE(refused(o.issues(d)));
}

TEST_CASE("an ETF's bracket is a stock's", "[trading][bracket][option]") {
    // SPY is an ETF: B9 and earlier refused it ("Brackets are for stocks for now").
    OptionRig o;
    BracketDraft d;
    d.entry = o.rig.request(o.und, Side::Buy, 10, 579.50);
    d.target_price = 585;
    d.stop_price = 575;
    const auto list = o.issues(d);
    INFO(codes(list).toStdString());
    CHECK_FALSE(has(list, "bracket.kind", Issue::Refusal));
    CHECK_FALSE(refused(list));
}

// ================================================================ end to end on the demo broker
TEST_CASE("an option bracket goes out held, and its exit fires when the underlying reaches its level", "[trading][bracket][option]") {
    OptionRig o;
    const auto r = o.send(o.draft());
    INFO(r.message.toStdString());
    REQUIRE(r.sent);
    REQUIRE(o.rig.spin_until([&] { return o.working(r); }));
    for (int k = 1; k < 3; ++k) {
        REQUIRE(o.rig.order(r.order_refs[k]).request.trigger);
        CHECK(o.rig.svc->held(o.rig.order(r.order_refs[k])));
    }
    // The entry fills at its limit.
    o.opt_ask = 9.90;
    o.rig.broker->tick();
    REQUIRE(o.rig.spin_until([&] { return o.rig.order(r.order_refs[0]).state == OrderState::Filled; }));
    // Below the target nothing sells, though the exits are free now.
    o.rig.broker->tick();
    spin(30);
    CHECK(o.rig.order(r.order_refs[1]).filled() == 0);
    CHECK(o.rig.order(r.order_refs[2]).filled() == 0);
    // The underlying reaches 585.50: the take profit sells at the option's bid, and the stop loss is cancelled (OCO).
    o.und_bid = 585.50;
    o.und_ask = 585.54;
    o.opt_bid = 14.10;
    o.rig.broker->tick();
    REQUIRE(o.rig.spin_until([&] { return o.rig.order(r.order_refs[1]).state == OrderState::Filled; }));
    CHECK(o.rig.order(r.order_refs[1]).avg_fill() == Approx(14.10));
    REQUIRE(o.rig.spin_until([&] { return o.rig.order(r.order_refs[2]).state == OrderState::Cancelled; }));
    // The journal reads the exits back with their triggers.
    const auto before = *o.rig.order(r.order_refs[2]).request.trigger;
    o.rig.restart();
    const auto& sl = o.rig.order(r.order_refs[2]);
    REQUIRE(sl.request.trigger);
    CHECK(market::same_trigger(*sl.request.trigger, before));
}

TEST_CASE("a moved level is checked as a new one: on the grid, in order, not reached, live", "[trading][bracket][option]") {
    OptionRig o;
    const auto r = o.send(o.draft());
    REQUIRE(r.sent);
    REQUIRE(o.rig.spin_until([&] { return o.working(r); }));
    const QString tp = r.order_refs[1], sl = r.order_refs[2];
    auto moved = [&](const QString& ref, double level) {
        const auto d = o.rig.svc->amend_draft(ref, 2, kNaN, kNaN, level);
        REQUIRE(d);
        return o.rig.svc->validate(*d);
    };
    SECTION("a level on the grid, in order: sent, and the demo moves it") {
        const auto list = moved(tp, 586.00);
        INFO(codes(list).toStdString());
        REQUIRE_FALSE(refused(list));
        const auto d = o.rig.svc->amend_draft(tp, 2, kNaN, kNaN, 586.00);
        REQUIRE(o.rig.send(*d).sent);
        REQUIRE(o.rig.spin_until([&] { return o.rig.order(tp).request.trigger->price == Approx(586.00); }));
        CHECK(o.rig.order(tp).request.trigger->at_or_above);
        CHECK(o.rig.order(tp).request.type == OrderType::Market);
    }
    SECTION("off the grid") { CHECK(has(moved(tp, 586.005), "trigger.tick", Issue::Refusal)); }
    SECTION("a target inside the bid and ask, watched on the last trade") { CHECK(has(moved(tp, 580.03), "trigger.side", Issue::Refusal)); }
    SECTION("a target the underlying has reached") { CHECK(has(moved(tp, 579.00), "trigger.side", Issue::Refusal)); }
    SECTION("a stop the underlying has reached") { CHECK(has(moved(sl, 581.00), "trigger.side", Issue::Refusal)); }
    SECTION("the stop past the target") {
        o.und_bid = o.und_ask = o.und_last = 590.00;  // so the level itself isn't reached
        CHECK(has(moved(sl, 586.00), "bracket.exits.order", Issue::Refusal));
    }
    SECTION("without the underlying live") {
        o.und_provider = "alpaca";
        CHECK(has(moved(tp, 586.00), "trigger.data", Issue::Refusal));
    }
}

TEST_CASE("an option bracket's entry changed before it fills is checked against its exits' levels now", "[trading][bracket][option]") {
    OptionRig o;
    const auto r = o.send(o.draft());
    REQUIRE(r.sent);
    REQUIRE(o.rig.spin_until([&] { return o.working(r); }));
    const auto d = o.rig.svc->amend_draft(r.order_refs[0], 2, 9.95);
    REQUIRE(d);
    CHECK_FALSE(refused(o.rig.svc->validate(*d)));
    // The underlying falls through the stop's level while the entry works: the exit would sell as soon as it fills.
    o.und_bid = 577.00;
    o.und_ask = 577.04;
    o.und_last = 577.02;
    const auto list = o.rig.svc->validate(*d);
    INFO(codes(list).toStdString());
    CHECK(has(list, "stop_loss.trigger.side", Issue::Refusal));
}

TEST_CASE("an option exit's watched stock is found again by its symbol after a restart", "[trading][bracket][option]") {
    OptionRig o;
    const auto r = o.send(o.draft());
    REQUIRE(r.sent);
    REQUIRE(o.rig.spin_until([&] { return o.working(r); }));
    const QString tp = r.order_refs[1];
    SECTION("TESTU has another id in this store: the trigger takes it, and a moved level is judged on that quote") {
        o.rig.master_lookup = [&](const Instrument& in) -> std::optional<Instrument> {
            Instrument now = in;
            if (in.code == o.und.code) now.id = 777;
            return now;
        };
        o.und_quote_id = 777;  // the old id finds no quote any more
        o.rig.restart();
        o.quotes();
        REQUIRE(o.rig.order(tp).request.trigger);
        CHECK(o.rig.order(tp).request.trigger->instrument == 777);
        const auto d = o.rig.svc->amend_draft(tp, 2, kNaN, kNaN, 586.00);
        REQUIRE(d);
        const auto list = o.rig.svc->validate(*d);
        INFO(codes(list).toStdString());
        CHECK_FALSE(refused(list));
        CHECK(has(list, "trigger.side", Issue::Pass));
    }
    SECTION("TESTU unknown here: no id, and a moved level is refused for want of live data") {
        o.rig.master_lookup = [&](const Instrument& in) -> std::optional<Instrument> {
            if (in.code == o.und.code) return std::nullopt;
            return in;
        };
        o.rig.restart();
        o.quotes();
        REQUIRE(o.rig.order(tp).request.trigger);
        CHECK(o.rig.order(tp).request.trigger->instrument == 0);
        const auto d = o.rig.svc->amend_draft(tp, 2, kNaN, kNaN, 586.00);
        REQUIRE(d);
        CHECK(has(o.rig.svc->validate(*d), "trigger.data", Issue::Refusal));
    }
}

// ================================================================ the store's version
TEST_CASE("a data folder a newer build wrote keeps placing and changing orders off, and cancelling on", "[trading][store][option]") {
    TradeRig rig;
    const auto placed = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.90));
    REQUIRE(placed.sent);
    REQUIRE(rig.spin_until([&] { return rig.order(placed.order_ref).state == OrderState::Working; }));
    CHECK_FALSE(rig.user->newer_than_build());
    // This build opens the folder after a newer one moved its store on.
    const QString path = rig.dir.path() + "/user2.db";
    rig.svc.reset();
    rig.journal->flush();
    rig.journal.reset();
    rig.user.reset();
    {
        auto db = store::Db::open(path);
        REQUIRE(db);
        db->set_user_version(store::UserStore::known_version() + 1);
    }
    rig.user = store::UserStore::open(path);
    REQUIRE(rig.user);
    CHECK(rig.user->newer_than_build());
    CHECK(rig.user->opened_version() == store::UserStore::known_version() + 1);
    rig.make_service();
    REQUIRE(rig.spin_until([&] { return rig.svc->paper_of("demo", "DEMO001") == market::PaperFlag::Paper; }));
    CHECK(has(rig.issues(rig.place(TradeRig::stock(), Side::Buy, 5, 9.80)), "store.newer", Issue::Refusal));
    // What Flatten asks before it cancels any exit: a close couldn't be placed either.
    const auto no = rig.svc->place_refusal("demo", "DEMO001");
    REQUIRE(no);
    CHECK(no->code == "store.newer");
    const auto amend = rig.svc->amend_draft(placed.order_ref, 10, 9.85);
    REQUIRE(amend);
    CHECK(has(rig.svc->validate(*amend), "store.newer", Issue::Refusal));
    swa::orders::Draft cancel;
    cancel.kind = market::OrderOp::Cancel;
    cancel.target_ref = placed.order_ref;
    CHECK_FALSE(has(rig.svc->validate(cancel), "store.newer", Issue::Refusal));
    CHECK(rig.svc->cancel(placed.order_ref).sent);
}

// ================================================================ QB2: exits on the option's own price (decision 0020)
TEST_CASE("an option bracket on the option's own price: a limit target and a stop around the entry, on its ladder", "[trading][bracket][option]") {
    OptionRig o;
    auto d = o.premium_draft();
    const auto list = o.issues(d);
    INFO(codes(list).toStdString());
    CHECK_FALSE(refused(list));
    CHECK(has(list, "bracket.order", Issue::Pass));
    CHECK(has(list, "bracket.option.stop_quote", Issue::Warning));
    const auto legs = d.legs();
    for (const auto& l : legs) {
        CHECK(l.exit_basis == market::ExitBasis::Premium);
        CHECK_FALSE(l.trigger);
    }
    CHECK(legs[1].type == OrderType::Limit);
    CHECK(legs[2].type == OrderType::Stop);
    SECTION("a take profit below the entry") {
        d.target_price = 9.50;
        CHECK(has(o.issues(d), "bracket.target", Issue::Refusal));
    }
    SECTION("a stop above the entry") {
        d.stop_price = 9.95;
        CHECK(has(o.issues(d), "bracket.stop", Issue::Refusal));
    }
    SECTION("a stop above the take profit") {
        d.stop_price = 12.50;
        CHECK(has(o.issues(d), "bracket.exits.order", Issue::Refusal));
    }
    SECTION("a stop off the option's ladder: a nickel above $3") {
        d.stop_price = 8.03;
        CHECK(has(o.issues(d), "stop_loss.stop.tick", Issue::Refusal));
    }
    SECTION("a stop-limit: warned that it may not fill") {
        d.stop_type = OrderType::StopLimit;
        d.stop_limit_price = 7.90;
        const auto sl = o.issues(d);
        INFO(codes(sl).toStdString());
        CHECK_FALSE(refused(sl));
        CHECK(has(sl, "bracket.stoplimit", Issue::Warning));
    }
    SECTION("a stop loss that isn't a stop") {
        d.stop_type = OrderType::Limit;
        CHECK(has(o.issues(d), "bracket.stop.type", Issue::Refusal));
    }
    SECTION("sold, not bought") {
        d.entry.side = Side::Sell;
        CHECK(has(o.issues(d), "bracket.option.side", Issue::Refusal));
    }
    SECTION("a stop entry") {
        d.entry.type = OrderType::Stop;
        d.entry.stop_price = 10.50;
        d.entry.limit_price = kNaN;
        CHECK(has(o.issues(d), "bracket.option.entry", Issue::Refusal));
    }
}

TEST_CASE("an option bracket says what its exits are on, and its exits must be that kind", "[trading][bracket][option]") {
    OptionRig o;
    SECTION("on the option's price, with exits that wait for the underlying") {
        auto d = o.draft();
        d.exit_basis = market::ExitBasis::Premium;
        CHECK(has(o.issues(d), "bracket.option.exits", Issue::Refusal));
    }
    SECTION("on the underlying's price, with no levels") {
        auto d = o.premium_draft();
        d.exit_basis = market::ExitBasis::Underlying;
        CHECK(has(o.issues(d), "bracket.option.exits", Issue::Refusal));
    }
    SECTION("nothing said") {
        auto d = o.premium_draft();
        d.exit_basis = market::ExitBasis::Own;
        CHECK(has(o.issues(d), "bracket.option.exits", Issue::Refusal));
    }
    SECTION("a kind this build doesn't know") {
        auto d = o.premium_draft();
        d.exit_basis = market::ExitBasis::Unknown;
        CHECK(has(o.issues(d), "bracket.option.exits", Issue::Refusal));
    }
    SECTION("the shape rule says the same of the legs") {
        auto legs = o.premium_draft().legs();
        CHECK(market::bracket_shape_problem(legs[0], legs[1], legs[2]).isEmpty());
        legs[2].exit_basis = market::ExitBasis::Underlying;
        CHECK_FALSE(market::bracket_shape_problem(legs[0], legs[1], legs[2]).isEmpty());
        auto b10 = o.draft().legs();
        CHECK(market::bracket_shape_problem(b10[0], b10[1], b10[2]).isEmpty());
        b10[2].trigger.reset();  // a B10 exit that lost its condition is never one on the option's price
        CHECK_FALSE(market::bracket_shape_problem(b10[0], b10[1], b10[2]).isEmpty());
    }
}

TEST_CASE("only a broker that holds them takes an option's exits on its own price", "[trading][bracket][option]") {
    SECTION("the demo broker with them off") {
        auto opts = conditions(true);
        opts.premium_option_brackets = false;
        OptionRig o(opts);
        CHECK(has(o.issues(o.premium_draft()), "bracket.options", Issue::Refusal));
        CHECK_FALSE(has(o.issues(o.draft()), "bracket.options", Issue::Refusal));
    }
    SECTION("the demo broker as it ships: its own price, but not the underlying's") {
        OptionRig o(false);
        CHECK_FALSE(has(o.issues(o.premium_draft()), "bracket.options", Issue::Refusal));
        CHECK(has(o.issues(o.draft()), "bracket.options", Issue::Refusal));
    }
}

TEST_CASE("a confirmed option bracket whose basis changed is not sent", "[trading][bracket][option]") {
    OptionRig o;
    QSet<QString> acks;
    for (const auto& i : o.issues(o.premium_draft()))
        if (i.level == Issue::Warning) acks.insert(i.code);
    QVector<Issue> list;
    auto c = o.rig.svc->confirm_bracket(o.premium_draft(), acks, &list);
    INFO(codes(list).toStdString());
    REQUIRE(c);
    c->draft.exit_basis = market::ExitBasis::Unknown;
    const auto r = o.rig.svc->submit_bracket(*c);
    CHECK_FALSE(r.sent);
    spin(30);
    CHECK(o.rig.broker->dispatched() == 0);
    // The one hash over the three payloads covers the basis.
    const auto legs = o.premium_draft().legs();
    auto other = legs[2];
    other.exit_basis = market::ExitBasis::Underlying;
    CHECK(swa::orders::payload_hash(market::OrderOp::Place, legs[2], {}) != swa::orders::payload_hash(market::OrderOp::Place, other, {}));
}

TEST_CASE("an option bracket on its own price goes out held, and its stop sells on the option's quote", "[trading][bracket][option]") {
    OptionRig o;
    const auto r = o.send_acked(o.premium_draft());
    INFO(r.message.toStdString());
    REQUIRE(r.sent);
    REQUIRE(o.rig.spin_until([&] { return o.working(r); }));
    for (int k = 1; k < 3; ++k) {
        CHECK_FALSE(o.rig.order(r.order_refs[k]).request.trigger);
        CHECK(o.rig.order(r.order_refs[k]).request.exit_basis == market::ExitBasis::Premium);
        CHECK(o.rig.svc->held(o.rig.order(r.order_refs[k])));
    }
    CHECK(o.rig.svc->bracket_problem(r.bracket_id).isEmpty());
    // The entry fills at its limit; nothing else moves.
    o.opt_ask = 9.90;
    o.rig.broker->tick();
    REQUIRE(o.rig.spin_until([&] { return o.rig.order(r.order_refs[0]).state == OrderState::Filled; }));
    o.rig.broker->tick();
    spin(30);
    CHECK(o.rig.order(r.order_refs[1]).filled() == 0);
    CHECK(o.rig.order(r.order_refs[2]).filled() == 0);
    // The option's bid falls through the stop: it sells at the bid, and the take profit is cancelled (OCO). The underlying
    // never moved.
    o.opt_bid = 7.95;
    o.opt_ask = 8.10;
    o.rig.broker->tick();
    REQUIRE(o.rig.spin_until([&] { return o.rig.order(r.order_refs[2]).state == OrderState::Filled; }));
    CHECK(o.rig.order(r.order_refs[2]).avg_fill() == Approx(7.95));
    REQUIRE(o.rig.spin_until([&] { return o.rig.order(r.order_refs[1]).state == OrderState::Cancelled; }));
}

TEST_CASE("an option bracket on its own price keeps its stop below the bid, even with its entry resting in the spread", "[trading][bracket][option]") {
    // 9.80 × 10.00, a buy at 9.90: it fills when the ask comes down to 9.90, and the bid is then no higher than 9.80 unless
    // the spread narrows. A stop at 9.85 would trigger as soon as it fills.
    OptionRig o;
    auto d = o.premium_draft();
    d.stop_price = 9.85;
    SECTION("paper") { CHECK(has(o.issues(d), "stop_loss.stop.side", Issue::Refusal)); }
    SECTION("live") {
        o.rig.go_live();
        CHECK(has(o.issues(d), "stop_loss.stop.side", Issue::Refusal));
    }
    SECTION("at the bid") {
        d.stop_price = 9.80;
        CHECK(has(o.issues(d), "stop_loss.stop.side", Issue::Refusal));
    }
    SECTION("a tick below the bid: taken") {
        d.stop_price = 9.75;
        const auto list = o.issues(d);
        INFO(codes(list).toStdString());
        CHECK_FALSE(refused(list));
    }
}

TEST_CASE("a change to an option bracket on its own price keeps its stop below the bid", "[trading][bracket][option]") {
    OptionRig o;
    const auto r = o.send_acked(o.premium_draft());
    REQUIRE(r.sent);
    REQUIRE(o.rig.spin_until([&] { return o.working(r); }));
    SECTION("its held stop moved up into the spread") {
        const auto a = o.rig.svc->amend_draft(r.order_refs[2], 2, kNaN, 9.85);
        REQUIRE(a);
        const auto list = o.rig.svc->validate(*a);
        INFO(codes(list).toStdString());
        CHECK(has(list, "stop_loss.stop.side", Issue::Refusal));
    }
    SECTION("its entry changed after the option fell to the stop") {
        o.opt_bid = 7.95;  // the entry still rests (the demo fills on its tick only)
        o.opt_ask = 8.15;
        const auto a = o.rig.svc->amend_draft(r.order_refs[0], 2, 9.85);
        REQUIRE(a);
        const auto list = o.rig.svc->validate(*a);
        INFO(codes(list).toStdString());
        CHECK(has(list, "stop_loss.stop.side", Issue::Refusal));
    }
    SECTION("live: its held stop changed on another source's quote") {
        o.rig.go_live();
        o.opt_quote_provider = "other";
        const auto a = o.rig.svc->amend_draft(r.order_refs[2], 2, kNaN, 8.50);
        REQUIRE(a);
        CHECK(has(o.rig.svc->validate(*a), "bracket.option.quote", Issue::Refusal));
    }
    SECTION("live, after the entry fills: its active stop moved to the bid") {
        o.opt_ask = 9.90;
        o.rig.broker->tick();
        REQUIRE(o.rig.spin_until([&] { return o.rig.order(r.order_refs[0]).state == OrderState::Filled; }));
        o.opt_ask = 10.00;
        o.rig.go_live();
        const auto a = o.rig.svc->amend_draft(r.order_refs[2], 2, kNaN, 9.80);
        REQUIRE(a);
        const auto list = o.rig.svc->validate(*a);
        INFO(codes(list).toStdString());
        CHECK(has(list, "stop.side", Issue::Refusal));
        o.opt_quote_provider = "other";
        const auto b = o.rig.svc->amend_draft(r.order_refs[2], 2, kNaN, 8.50);
        REQUIRE(b);
        CHECK(has(o.rig.svc->validate(*b), "bracket.option.quote", Issue::Refusal));
    }
}

TEST_CASE("a live change to an option bracket on its own price is written only while the option's quote is fresh", "[trading][bracket][option]") {
    OptionRig o;
    const auto r = o.send_acked(o.premium_draft());
    REQUIRE(r.sent);
    REQUIRE(o.rig.spin_until([&] { return o.working(r); }));
    demo::DemoBroker::Faults slow;
    slow.delay_dispatch_ms = 300;
    o.rig.broker->set_faults(slow);
    o.rig.svc->set_ack_timeout_ms(5000);
    auto change = [&](int k, double limit, double stop) {
        const auto a = o.rig.svc->amend_draft(r.order_refs[k], 2, limit, stop);
        REQUIRE(a);
        QSet<QString> acks;
        for (const auto& i : o.rig.svc->validate(*a))
            if (i.level == Issue::Warning) acks.insert(i.code);
        QVector<Issue> list;
        const auto c = o.rig.svc->confirm(*a, acks, &list);
        INFO(codes(list).toStdString());
        REQUIRE(c);
        REQUIRE(o.rig.svc->submit(*c).sent);
    };
    auto settled = [&](int k) {
        return o.rig.spin_until([&] { return !o.rig.order(r.order_refs[k]).pending_amend; }, 2500);
    };
    SECTION("paper: no such check") {
        o.opt_bid_age = 4'000;
        change(0, 9.95, kNaN);
        o.rig.clock += 60'000;
        REQUIRE(o.rig.spin_until([&] { return o.rig.order(r.order_refs[0]).request.limit_price == Approx(9.95); }, 2500));
    }
    SECTION("live") {
        o.rig.go_live();
        o.opt_bid_age = 4'000;  // the bid 4 s old when confirmed; the limit is 5 s
        SECTION("the entry: its bid stale by the write, nothing written") {
            change(0, 9.95, kNaN);
            o.rig.clock += 2'000;
            REQUIRE(settled(0));
            CHECK(o.rig.order(r.order_refs[0]).request.limit_price == Approx(9.90));
            INFO(o.rig.order(r.order_refs[0]).message.toStdString());
            CHECK(o.rig.order(r.order_refs[0]).message.contains("option's quote went stale"));
        }
        SECTION("the held stop: its bid stale by the write, nothing written") {
            change(2, kNaN, 8.50);
            o.rig.clock += 2'000;
            REQUIRE(settled(2));
            CHECK(o.rig.order(r.order_refs[2]).request.stop_price == Approx(8.00));
            CHECK(o.rig.order(r.order_refs[2]).message.contains("option's quote went stale"));
        }
        SECTION("fresh when written: the change lands") {
            change(2, kNaN, 8.50);
            REQUIRE(o.rig.spin_until([&] { return o.rig.order(r.order_refs[2]).request.stop_price == Approx(8.50); }, 2500));
        }
    }
}

TEST_CASE("an option bracket on its own price may buy at the market, its stop not through the bid", "[trading][bracket][option]") {
    OptionRig o;
    auto d = o.premium_draft();
    d.entry.type = OrderType::Market;
    d.entry.limit_price = kNaN;
    SECTION("taken; it fills at the ask, and its exits are free then, with no condition") {
        const auto list = o.issues(d);
        INFO(codes(list).toStdString());
        CHECK_FALSE(refused(list));
        const auto r = o.send_acked(d);
        INFO(r.message.toStdString());
        REQUIRE(r.sent);
        REQUIRE(o.rig.spin_until([&] { return o.rig.order(r.order_refs[0]).state == OrderState::Filled; }));
        CHECK(o.rig.order(r.order_refs[0]).avg_fill() == Approx(10.00));
        for (int k = 1; k < 3; ++k) {
            CHECK_FALSE(o.rig.order(r.order_refs[k]).request.trigger);
            CHECK(o.rig.order(r.order_refs[k]).filled() == 0);
        }
    }
    SECTION("a stop at or above the bid would sell as soon as it buys: refused") {
        d.stop_price = 9.80;
        CHECK(has(o.issues(d), "stop_loss.stop.side", Issue::Refusal));
    }
    SECTION("no ask: said, as a notice") {
        o.opt_ask = kNaN;
        CHECK(has(o.issues(d), "bracket.option.ask", Issue::Notice));
    }
}

TEST_CASE("an option bracket isn't placed while the account is short the option, whichever its exits are on", "[trading][bracket][option]") {
    OptionRig o;
    // Short one: buying two would close it and open one, and the exits would then sell two into a new short.
    o.rig.broker->set_position(o.call.code, -1, 10.00, 100, true);
    o.rig.wait_position(o.call.code, -1);
    CHECK(has(o.issues(o.draft()), "bracket.option.short", Issue::Refusal));
    CHECK(has(o.issues(o.premium_draft()), "bracket.option.short", Issue::Refusal));
    // Long: a bracket adds to it, as before.
    o.rig.broker->set_position(o.call.code, 3, 10.00, 100, true);
    o.rig.wait_position(o.call.code, 3);
    CHECK_FALSE(has(o.issues(o.draft()), "bracket.option.short", Issue::Refusal));
    CHECK_FALSE(has(o.issues(o.premium_draft()), "bracket.option.short", Issue::Refusal));
}

TEST_CASE("an option bracket isn't placed while the account could become short the option before it fills", "[trading][bracket][option]") {
    OptionRig o;
    SECTION("a sell of it from outside the app is working") {
        market::OrderUpdate u;
        u.handle = {"demo", {}, "901"};
        u.state = OrderState::Working;
        u.account = "DEMO001";
        u.perm_ref = "p901";
        u.app_owned = false;
        u.details = market::OrderDetails{o.call.code, Side::Sell, 1, market::OrderType::Limit, 20.0, market::Tif::Day};
        o.rig.hub.publish(market::OrdersTopic{"demo"}, u);
        REQUIRE(o.rig.spin_until([&] { return o.rig.svc->order("ext:demo:p901") != nullptr; }));
        CHECK(has(o.issues(o.draft()), "bracket.option.short", Issue::Refusal));
        CHECK(has(o.issues(o.premium_draft()), "bracket.option.short", Issue::Refusal));
    }
    SECTION("a sell to close of it is working: no short can come of it") {
        o.rig.broker->set_position(o.call.code, 3, 10.00, 100, true);
        o.rig.wait_position(o.call.code, 3);
        const auto sold = o.rig.send(o.rig.place(o.call, Side::Sell, 1, 20.00));
        INFO(sold.message.toStdString());
        REQUIRE(sold.sent);
        REQUIRE(o.rig.spin_until([&] { return o.rig.order(sold.order_ref).state == OrderState::Working; }));
        CHECK(o.rig.order(sold.order_ref).request.effect == market::PositionEffect::Close);
        const auto list = o.issues(o.premium_draft());
        INFO(codes(list).toStdString());
        CHECK_FALSE(has(list, "bracket.option.short", Issue::Refusal));
    }
    SECTION("a fill on it the broker's positions don't show yet") {
        const auto bought = o.rig.send(o.rig.place(o.call, Side::Buy, 1, 9.50));
        REQUIRE(bought.sent);
        REQUIRE(o.rig.spin_until([&] { return o.rig.order(bought.order_ref).state == OrderState::Working; }));
        market::Execution x;
        x.account = "DEMO001";
        x.order_ref = bought.order_ref;
        x.exec_id = "qb2-late-fill";
        x.symbol = o.call.code;
        x.side = Side::Buy;
        x.qty = 1;
        x.price = 9.50;
        x.time = QDateTime::currentMSecsSinceEpoch();
        x.received = x.time + 60'000;  // after the position list the service holds
        x.broker_order_id = o.rig.order(bought.order_ref).broker_order_id;
        o.rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
        REQUIRE(o.rig.spin_until([&] { return o.rig.order(bought.order_ref).filled() > 0; }));
        CHECK(has(o.issues(o.premium_draft()), "bracket.option.fill", Issue::Refusal));
    }
}

TEST_CASE("a live option bracket's stop is checked on the broker's own streaming quote for the option", "[trading][bracket][option]") {
    OptionRig o;
    auto d = o.premium_draft();
    SECTION("on paper another source's quote will do") {
        o.opt_quote_provider = "other";
        CHECK_FALSE(has(o.issues(d), "bracket.option.quote", Issue::Refusal));
    }
    SECTION("live") {
        o.rig.go_live();
        SECTION("the broker's own, streaming: taken") {
            const auto list = o.issues(d);
            INFO(codes(list).toStdString());
            CHECK_FALSE(has(list, "bracket.option.quote", Issue::Refusal));
        }
        SECTION("another source's: refused") {
            o.opt_quote_provider = "other";
            CHECK(has(o.issues(d), "bracket.option.quote", Issue::Refusal));
        }
        SECTION("the broker's, but not streaming now: refused") {
            o.opt_feed = "offline";
            CHECK(has(o.issues(d), "bracket.option.quote", Issue::Refusal));
        }
        SECTION("the broker's, but its bid older than the live limit: refused, whatever the entry") {
            o.opt_bid_age = 6'000;
            const auto list = o.issues(d);
            INFO(codes(list).toStdString());
            CHECK(has(list, "bracket.option.quote", Issue::Refusal));
        }
        SECTION("the broker's, but no bid (a far out-of-the-money option): refused") {
            o.opt_bid = 0;
            CHECK(has(o.issues(d), "bracket.option.quote", Issue::Refusal));
        }
        SECTION("strict when confirmed, its bid old by the submit: not sent") {
            QSet<QString> acks;
            for (const auto& i : o.issues(d))
                if (i.level == Issue::Warning) acks.insert(i.code);
            const auto c = o.rig.svc->confirm_bracket(d, acks);
            REQUIRE(c);
            o.opt_bid_age = 6'000;
            const auto r = o.rig.svc->submit_bracket(*c);
            CHECK_FALSE(r.sent);
            CHECK(has(r.issues, "bracket.option.quote", Issue::Refusal));
            spin(30);
            CHECK(o.rig.broker->dispatched() == 0);
        }
        SECTION("no quote: refused") {
            o.have_opt = false;
            CHECK(has(o.issues(d), "bracket.option.quote", Issue::Refusal));
        }
        SECTION("confirmed on the broker's own quote, then it comes from elsewhere: not sent") {
            QSet<QString> acks;
            for (const auto& i : o.issues(d))
                if (i.level == Issue::Warning) acks.insert(i.code);
            QVector<Issue> list;
            const auto c = o.rig.svc->confirm_bracket(d, acks, &list);
            INFO(codes(list).toStdString());
            REQUIRE(c);
            o.opt_quote_provider = "other";
            const auto r = o.rig.svc->submit_bracket(*c);
            CHECK_FALSE(r.sent);
            CHECK(has(r.issues, "bracket.option.quote", Issue::Refusal));
            spin(30);
            CHECK(o.rig.broker->dispatched() == 0);
        }
    }
}

TEST_CASE("a live option bracket on its own price is written only while the option's quote it was checked on is fresh", "[trading][bracket][option]") {
    OptionRig o;
    demo::DemoBroker::Faults slow;
    slow.delay_dispatch_ms = 300;  // the router writes the three a little later, as IB's contract lookup does
    o.rig.broker->set_faults(slow);
    o.rig.svc->set_ack_timeout_ms(5000);  // the rig's 200 ms would end the wait before the router writes
    auto d = o.premium_draft();
    auto none_written = [&](const swa::orders::BracketSubmitResult& r) {
        REQUIRE(o.rig.spin_until([&] { return o.rig.order(r.order_refs[0]).state != OrderState::Submitting; }, 2500));
        for (const auto& ref : r.order_refs) CHECK(o.rig.order(ref).state == OrderState::Rejected);
        CHECK(o.rig.order(r.order_refs[0]).message.contains("option's quote went stale"));
        CHECK(o.rig.broker->dispatched() == 0);
    };
    auto all_written = [&](const swa::orders::BracketSubmitResult& r) {
        REQUIRE(o.rig.spin_until([&] { return o.working(r); }, 2500));
        CHECK(o.rig.broker->dispatched() == 3);
    };
    SECTION("on paper there is no such check") {
        o.opt_bid_age = 4'000;
        const auto r = o.send_acked(d);
        REQUIRE(r.sent);
        o.rig.clock += 60'000;
        all_written(r);
    }
    SECTION("live") {
        o.rig.go_live();
        SECTION("fresh when written: all three go out") {
            const auto r = o.send_acked(d);
            INFO(r.message.toStdString());
            REQUIRE(r.sent);
            all_written(r);
        }
        SECTION("a limit entry and a stop: the bid goes stale while it waits, and none of the three is written") {
            o.opt_bid_age = 4'000;  // the bid 4 s old, the ask fresh; the limit is 5 s
            const auto r = o.send_acked(d);
            INFO(r.message.toStdString());
            REQUIRE(r.sent);
            o.rig.clock += 2'000;  // the bid 6 s old when the router writes, the ask 2 s
            none_written(r);
        }
        SECTION("a limit entry and a stop-limit: the bid goes stale while it waits, and none of the three is written") {
            d.stop_type = OrderType::StopLimit;
            d.stop_limit_price = 7.90;
            o.opt_bid_age = 4'000;
            const auto r = o.send_acked(d);
            INFO(r.message.toStdString());
            REQUIRE(r.sent);
            o.rig.clock += 2'000;
            none_written(r);
        }
        SECTION("a limit entry: an old ask alone doesn't stop it") {
            o.opt_ask_age = 4'000;
            const auto r = o.send_acked(d);
            INFO(r.message.toStdString());
            REQUIRE(r.sent);
            o.rig.clock += 2'000;
            all_written(r);
        }
        SECTION("a market entry and a stop-limit: the bid goes stale while it waits, and none of the three is written") {
            d.entry.type = OrderType::Market;
            d.entry.limit_price = kNaN;
            d.stop_type = OrderType::StopLimit;
            d.stop_limit_price = 7.90;
            o.opt_bid_age = 4'000;
            const auto r = o.send_acked(d);
            INFO(r.message.toStdString());
            REQUIRE(r.sent);
            o.rig.clock += 2'000;
            none_written(r);
        }
        SECTION("the broker reconnects while it waits: none of the three is written") {
            const auto r = o.send_acked(d);
            INFO(r.message.toStdString());
            REQUIRE(r.sent);
            o.rig.broker->reconnect();
            REQUIRE(o.rig.spin_until([&] { return o.rig.order(r.order_refs[0]).state != OrderState::Submitting; }, 2500));
            for (const auto& ref : r.order_refs) CHECK(o.rig.order(ref).state != OrderState::Working);
            CHECK(o.rig.broker->dispatched() == 0);
        }
        SECTION("a market entry: the ask goes stale while it waits, and none of the three is written") {
            d.entry.type = OrderType::Market;
            d.entry.limit_price = kNaN;
            o.opt_ask_age = 4'000;
            const auto r = o.send_acked(d);
            INFO(r.message.toStdString());
            REQUIRE(r.sent);
            o.rig.clock += 2'000;
            REQUIRE(o.rig.spin_until([&] { return o.rig.order(r.order_refs[0]).state != OrderState::Submitting; }, 2500));
            for (const auto& ref : r.order_refs) CHECK(o.rig.order(ref).state == OrderState::Rejected);
            CHECK(o.rig.order(r.order_refs[0]).message.contains("went stale"));
            CHECK(o.rig.broker->dispatched() == 0);
        }
    }
}

TEST_CASE("the journal keeps what an option bracket's exits are on, and reads a bracket from before as the underlying's", "[trading][bracket][option][store]") {
    SECTION("on the option's own price") {
        OptionRig o;
        const auto r = o.send_acked(o.premium_draft());
        REQUIRE(r.sent);
        REQUIRE(o.rig.spin_until([&] { return o.working(r); }));
        o.restart_with();
        for (const auto& ref : r.order_refs) {
            CHECK(o.rig.order(ref).request.exit_basis == market::ExitBasis::Premium);
            CHECK_FALSE(o.rig.order(ref).request.trigger);
        }
        CHECK(o.rig.svc->bracket_problem(r.bracket_id).isEmpty());
    }
    SECTION("a B10 bracket, written before the basis was kept") {
        OptionRig o;
        const auto r = o.send(o.draft());
        REQUIRE(r.sent);
        REQUIRE(o.rig.spin_until([&] { return o.working(r); }));
        o.restart_with(R"(UPDATE order_op SET payload_json = replace(payload_json, ',"exit_basis":"underlying"', ''))");
        {
            std::lock_guard l(o.rig.user->mutex());
            auto s = o.rig.user->db().prepare("SELECT COUNT(*) FROM order_op WHERE payload_json LIKE '%exit_basis%'");
            REQUIRE(s.step());
            CHECK(s.i64(0) == 0);  // as B10 wrote them
        }
        for (const auto& ref : r.order_refs) CHECK(o.rig.order(ref).request.exit_basis == market::ExitBasis::Underlying);
        CHECK(o.rig.svc->bracket_problem(r.bracket_id).isEmpty());
        // Its levels still move, by the underlying's rules.
        const auto a = o.rig.svc->amend_draft(r.order_refs[1], 2, kNaN, kNaN, 586.00);
        REQUIRE(a);
        const auto list = o.rig.svc->validate(*a);
        INFO(codes(list).toStdString());
        CHECK_FALSE(refused(list));
    }
    SECTION("a stock's bracket stays its own") {
        TradeRig rig;
        swa::orders::BracketDraft d;
        d.entry = rig.request(TradeRig::stock(), Side::Buy, 1, 9.90);
        d.target_price = 10.50;
        d.stop_price = 9.50;
        QSet<QString> acks;
        for (const auto& i : rig.svc->validate_bracket(d))
            if (i.level == Issue::Warning) acks.insert(i.code);
        auto c = rig.svc->confirm_bracket(d, acks);
        REQUIRE(c);
        const auto r = rig.svc->submit_bracket(*c);
        REQUIRE(r.sent);
        rig.restart();
        for (const auto& ref : r.order_refs) CHECK(rig.order(ref).request.exit_basis == market::ExitBasis::Own);
    }
}

TEST_CASE("an option bracket whose orders don't fit together is never changed, and can still be cancelled", "[trading][bracket][option]") {
    OptionRig o;
    const auto r = o.send_acked(o.premium_draft());
    REQUIRE(r.sent);
    REQUIRE(o.rig.spin_until([&] { return o.working(r); }));
    SECTION("its stop says the underlying's price, its other orders the option's") {
        o.restart_with(QString(R"(UPDATE order_op SET payload_json = replace(payload_json, '"exit_basis":"premium"', '"exit_basis":"underlying"') WHERE order_ref = '%1')")
                           .arg(r.order_refs[2]));
    }
    SECTION("its orders say a kind this build doesn't know") {
        o.restart_with(R"(UPDATE order_op SET payload_json = replace(payload_json, '"exit_basis":"premium"', '"exit_basis":"sideways"'))");
        CHECK(o.rig.order(r.order_refs[0]).request.exit_basis == market::ExitBasis::Unknown);
    }
    REQUIRE(o.rig.spin_until([&] { return o.working(r); }));
    CHECK_FALSE(o.rig.svc->bracket_problem(r.bracket_id).isEmpty());
    const auto tp = o.rig.svc->amend_draft(r.order_refs[1], 2, 12.50);
    REQUIRE(tp);
    CHECK(has(o.rig.svc->validate(*tp), "bracket.amend.shape", Issue::Refusal));
    const auto sl = o.rig.svc->amend_draft(r.order_refs[2], 2, kNaN, 7.50);
    REQUIRE(sl);
    CHECK(has(o.rig.svc->validate(*sl), "bracket.amend.shape", Issue::Refusal));
    const auto e = o.rig.svc->amend_draft(r.order_refs[0], 2, 9.85);
    REQUIRE(e);
    CHECK(has(o.rig.svc->validate(*e), "bracket.amend.shape", Issue::Refusal));
    swa::orders::Draft cancel;
    cancel.kind = market::OrderOp::Cancel;
    cancel.target_ref = r.order_refs[0];
    CHECK_FALSE(refused(o.rig.svc->validate(cancel)));
    CHECK(o.rig.svc->cancel(r.order_refs[0]).sent);
    for (const auto& ref : r.order_refs) REQUIRE(o.rig.spin_until([&] { return o.rig.order(ref).state == OrderState::Cancelled; }));
}

TEST_CASE("an option bracket missing an order is never changed, and its entry can still be cancelled", "[trading][bracket][option]") {
    OptionRig o;
    const auto r = o.send_acked(o.premium_draft());
    REQUIRE(r.sent);
    REQUIRE(o.rig.spin_until([&] { return o.working(r); }));
    o.restart_with(QString("DELETE FROM order_event WHERE order_ref = '%1'; DELETE FROM order_op WHERE order_ref = '%1'").arg(r.order_refs[2]));
    REQUIRE(o.rig.spin_until([&] { return o.rig.order(r.order_refs[0]).state == OrderState::Working; }));
    CHECK_FALSE(o.rig.svc->bracket_problem(r.bracket_id).isEmpty());
    const auto e = o.rig.svc->amend_draft(r.order_refs[0], 2, 9.85);
    REQUIRE(e);
    const auto list = o.rig.svc->validate(*e);
    INFO(codes(list).toStdString());
    CHECK(has(list, "bracket.amend.shape", Issue::Refusal));
    CHECK(o.rig.svc->cancel(r.order_refs[0]).sent);
    REQUIRE(o.rig.spin_until([&] { return o.rig.order(r.order_refs[0]).state == OrderState::Cancelled; }));
}

TEST_CASE("a change to an option bracket on its own price keeps its prices in order on the option's price", "[trading][bracket][option]") {
    OptionRig o;
    const auto r = o.send_acked(o.premium_draft());
    REQUIRE(r.sent);
    REQUIRE(o.rig.spin_until([&] { return o.working(r); }));
    auto check = [&](const QString& ref, double limit, double stop, const char* code, bool refused_now) {
        const auto a = o.rig.svc->amend_draft(ref, 2, limit, stop);
        REQUIRE(a);
        const auto list = o.rig.svc->validate(*a);
        INFO(codes(list).toStdString());
        CHECK(has(list, code, Issue::Refusal) == refused_now);
    };
    SECTION("before the entry fills") {
        check(r.order_refs[1], 12.50, kNaN, "bracket.target", false);
        check(r.order_refs[1], 9.50, kNaN, "bracket.target", true);  // below the entry
        check(r.order_refs[2], kNaN, 8.50, "bracket.stop", false);
        check(r.order_refs[2], kNaN, 9.95, "bracket.stop", true);    // above the entry
        check(r.order_refs[0], 12.50, kNaN, "bracket.target", true); // the entry above the take profit
        check(r.order_refs[0], 9.85, kNaN, "bracket.target", false);
        // Not through the triggers' rule: these exits have none.
        const auto a = o.rig.svc->amend_draft(r.order_refs[2], 2, kNaN, 8.50);
        REQUIRE(a);
        CHECK_FALSE(has(o.rig.svc->validate(*a), "trigger.data", Issue::Refusal));
    }
    SECTION("after the entry fills only the exits' order holds") {
        o.opt_ask = 9.90;
        o.rig.broker->tick();
        REQUIRE(o.rig.spin_until([&] { return o.rig.order(r.order_refs[0]).state == OrderState::Filled; }));
        o.opt_ask = 10.00;
        check(r.order_refs[1], 9.85, kNaN, "bracket.target", false);
        check(r.order_refs[2], kNaN, 12.50, "bracket.exits.order", true);
    }
    SECTION("a change can't turn an exit on the option's price into one on another") {
        auto a = o.rig.svc->amend_draft(r.order_refs[1], 2, 12.50);
        REQUIRE(a);
        a->request.exit_basis = market::ExitBasis::Underlying;
        CHECK(has(o.rig.svc->validate(*a), "amend.basis", Issue::Refusal));
    }
}

TEST_CASE("QB2 moves the user store to version 5, so a build from before won't trade on its folder", "[trading][store][option]") {
    TradeRig rig;
    CHECK(store::UserStore::known_version() >= 5);
    CHECK(rig.user->db().user_version() == store::UserStore::known_version());
    // A folder B10 left at version 4 moves on, with its copy of the version before.
    const QString path = rig.dir.path() + "/user2.db";
    rig.svc.reset();
    rig.journal->flush();
    rig.journal.reset();
    rig.user.reset();
    {
        auto db = store::Db::open(path);
        REQUIRE(db);
        REQUIRE(make_user_store_v5(*db));
        db->set_user_version(4);  // v5 changed no table
    }
    rig.user = store::UserStore::open(path);
    REQUIRE(rig.user);
    CHECK_FALSE(rig.user->newer_than_build());
    CHECK(rig.user->opened_version() == 4);
    CHECK(rig.user->db().user_version() == store::UserStore::known_version());
    CHECK(QFileInfo::exists(path + ".bak-v4"));
    rig.make_service();
    // B10's build, which knows version 4, refuses trading on it: the newer-store test above shows how.
}

// ================================================================ the ticket
namespace {

QDate in_days(int n) { return QDate::currentDate().addDays(n); }

// Two expiries of TESTU options a month and two out, strikes 570 to 590 by 5.
struct UndChain final : market::IOptionChainProvider {
    QVector<double> ks{570, 575, 580, 585, 590};
    QString name{"fake"};  // the chain caches contracts by provider id: another provider, another id
    QVector<QDate> days{in_days(30), in_days(58)};
    bool hold{false};  // a slow answer: the contracts wait in `held`
    bool fail{false};  // the contracts can't be had
    std::function<void()> held;
    QString id() const override { return name; }
    QString feed() const override { return "test"; }
    void expiries(const Instrument&, quint64 gen, std::function<void(market::ChainSpec)> done) override {
        market::ChainSpec s;
        s.provider = id();
        s.feed = feed();
        s.generation = gen;
        s.expiries = days;
        s.strikes = ks;
        s.roots = {{kUnd, 100, true}};
        done(s);
    }
    void contracts(const Instrument&, const QDate& expiry, const QString& root, quint64 gen,
                   std::function<void(market::ChainContracts)> done) override {
        market::ChainContracts r;
        r.generation = gen;
        if (fail) {
            r.error = market::FetchError::Disconnected;
            done(r);
            return;
        }
        for (double k : ks)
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
        if (hold) held = [done, r] { done(r); };
        else done(r);
    }
};

BarRec bar_at(Millis t, double o, double h, double l, double c) { return bar(t, o, h, l, c, 1000, 300000); }

// The chart of TESTU with the order service, an option chain and the demo broker that holds conditions.
struct OptionUi {
    OptionRig o;
    TempStores s;
    market::MarketCalendar cal{*s.market, SWA_TEST_TZDATA};
    market::InstrumentMaster master{*s.market};
    history::HistoryService hist{*s.market, cal, master, o.rig.hub};
    indicators::IndicatorHost host{hist, master, cal, SWA_TEST_TZDATA};
    std::unique_ptr<UndChain> fake = std::make_unique<UndChain>();
    options::OptionChainService chain{o.rig.hub, master, cal};
    ui::AppContext ctx;
    std::unique_ptr<ui::ChartWindow> w;

    explicit OptionUi(bool with_conditions = true) : o(with_conditions) {
        Instrument u = underlying(0);
        o.und = u;
        o.und.id = master.ensure(u);
        o.und.kind = InstrumentKind::Etf;
        chain.set_provider(fake.get());
        ctx.hub = &o.rig.hub;
        ctx.market = s.market.get();
        ctx.user = s.user.get();
        ctx.calendar = &cal;
        ctx.master = &master;
        ctx.history = &hist;
        ctx.indicators = &host;
        ctx.orders = o.rig.svc.get();
        ctx.chain = &chain;
        ctx.chain_provider = "fake";
        w = std::make_unique<ui::ChartWindow>(ctx, "chart-option-bracket");
        w->resize(1000, 520);
        w->set_instrument(o.und);
        w->clock = [this] { return o.rig.clock; };
        bars();
        w->view()->set_render_log(true);
    }
    // 60 bars of 576 to 584 around 580.
    void bars() {
        auto series = std::make_shared<BarSeries>();
        for (int k = 0; k < 60; ++k) series->bars.push_back(bar_at(1'800'000'000'000 + k * 300000LL, 580.0, 584.0, 576.0, 580.02));
        series->interval = Interval::M5;
        w->view()->set_series(series, false);
    }
    ui::BracketTicket* ticket() const { return w->bracket_ticket(); }
    const chart::OrderLine* line(const QString& ref) const {
        for (const auto& l : w->view()->order_overlay().lines)
            if (l.order_ref == ref) return &l;
        return nullptr;
    }
    // The ticket in its option mode, with a contract chosen and its quote read.
    void option_ticket(Side side = Side::Buy) {
        w->start_option_bracket(side);
        REQUIRE(ticket());
        REQUIRE(wait_until([&] { return ticket()->plan().contract.valid() && std::isfinite(ticket()->plan().option_limit); }, 3000));
        ticket()->option_quote_moved();
    }
};

// Typed into a spin box as the owner types: its text, not committed (no Enter), so its value hasn't changed.
void type_into(QAbstractSpinBox* b, const QString& text) {
    b->selectAll();
    for (const QChar ch : text) {
        QKeyEvent press(QEvent::KeyPress, ch.unicode(), Qt::NoModifier, QString(ch));
        QApplication::sendEvent(b, &press);
        QKeyEvent release(QEvent::KeyRelease, ch.unicode(), Qt::NoModifier, QString(ch));
        QApplication::sendEvent(b, &release);
    }
}

QAction* action(QMenu& m, const QString& name) {
    for (auto* a : m.actions())
        if (a->objectName() == name) return a;
    return nullptr;
}

}  // namespace

TEST_CASE("the ticket's option mode: the contract from the chain, the levels on the underlying, the ≈ prices", "[ui][bracket][option]") {
    OptionUi c;
    c.option_ticket();
    auto* t = c.ticket();
    const auto& p = t->plan();
    CHECK(p.option);
    CHECK(t->options_button()->isChecked());
    CHECK(t->expiry_box()->count() == 2);
    CHECK(t->expiry_box()->currentData().toDate() == in_days(30));
    CHECK(t->strike_box()->currentData().toDouble() == Approx(580));  // the strike nearest the underlying
    CHECK(p.contract.right == QChar('C'));
    CHECK(p.contract.underlying == c.o.und.id);
    CHECK(p.option_limit == Approx(9.90));  // the mid, on the option's ladder
    // The levels around the underlying now, on the grid, the target above and the stop below for a call.
    CHECK(p.reference == Approx(580.02));
    CHECK(p.target > p.reference);
    CHECK(p.stop < p.reference);
    CHECK(market::on_trigger_grid(p.target));
    CHECK(market::on_trigger_grid(p.stop));
    // The estimates: worth more at the target, less at the stop.
    REQUIRE(std::isfinite(t->implied_vol()));
    CHECK(p.target_estimate > p.option_limit);
    CHECK(p.stop_estimate < p.option_limit);
    CHECK_FALSE(t->held_note()->isHidden());
    CHECK(t->held_note()->text().contains("Held by"));
    CHECK(t->estimate_note()->text().contains("IV"));
    CHECK(t->quantity_box()->suffix().isEmpty());  // the unit is beside the box, out of the way of typing
    CHECK(t->quantity_unit()->text() == "contracts");
    // Ready: the service passes the bracket.
    INFO(codes(t->issues()).toStdString());
    CHECK(t->review_button()->isEnabled());
    // Its lines are the underlying's: the entry without a grip, each exit with its level and ≈ price.
    const auto* tp = c.line(ui::kDraftTargetRef);
    REQUIRE(tp);
    CHECK(tp->price == Approx(p.target));
    CHECK(tp->text.contains(QString::fromUtf8("TESTU ≥")));
    CHECK(tp->text.contains("580C"));
    CHECK(tp->pnl.startsWith(QString::fromUtf8("≈ ")));
    const auto* entry = c.line(ui::kDraftEntryRef);
    REQUIRE(entry);
    CHECK_FALSE(entry->grip);
    CHECK(entry->price == Approx(580.02));

    SECTION("Put buys the put at the same strike, the levels on the other side") {
        CHECK(t->sell_button()->text() == "Put");
        t->sell_button()->click();
        REQUIRE(wait_until([&] { return t->plan().contract.right == QChar('P'); }, 3000));
        CHECK(t->plan().target < t->plan().reference);
        CHECK(t->plan().stop > t->plan().reference);
        CHECK(c.line(ui::kDraftTargetRef)->text.contains(QString::fromUtf8("TESTU ≤")));
    }
    SECTION("a dragged level moves on the grid and the estimate follows") {
        const double before = t->plan().target_estimate, from = t->plan().target;
        t->set_line_price(ui::kDraftTargetRef, from + 2.004);  // further up: a call is worth more there
        CHECK(t->plan().target == Approx(from + 2.00));
        CHECK(t->plan().target_estimate > before);
        CHECK(c.line(ui::kDraftTargetRef)->price == Approx(from + 2.00));
        t->set_line_price(ui::kDraftEntryRef, 579.00);  // the entry's line has no grip: nothing moves
        CHECK(t->plan().reference == Approx(580.02));
    }
    SECTION("limit exits start at their estimates") {
        t->exit_type_box()->setCurrentIndex(t->exit_type_box()->findData(int(OrderType::Limit)));
        CHECK_FALSE(t->target_limit_box()->isHidden());
        CHECK(t->plan().target_exit_limit == Approx(t->plan().target_estimate).margin(0.06));
        CHECK(t->plan().stop_exit_limit == Approx(t->plan().stop_estimate).margin(0.06));
        CHECK(has(t->issues(), "bracket.option.limit", Issue::Warning));
    }
    SECTION("a price being typed isn't put back by a tick") {
        type_into(t->target_box(), "586");
        type_into(t->option_limit_box(), "9.5");
        REQUIRE(t->target_box()->cleanText() == "586");
        c.o.opt_bid = 9.70;  // the option's quote moves, and the underlying's is read again
        t->option_quote_moved();
        CHECK(t->target_box()->cleanText() == "586");
        CHECK(t->option_limit_box()->cleanText() == "9.5");
    }
    SECTION("a typed level's ≈ price follows it at once") {
        const double before = t->plan().target_estimate;
        t->target_box()->setValue(t->plan().target + 2.00);
        CHECK(t->plan().target_estimate > before);
    }
    SECTION("each limit exit's limit on its own: one typed, the other still follows its estimate") {
        t->exit_type_box()->setCurrentIndex(t->exit_type_box()->findData(int(OrderType::Limit)));
        t->stop_exit_limit_box()->setValue(5.00);
        REQUIRE(t->plan().stop_exit_limit == Approx(5.00));
        const double before = t->plan().target_exit_limit;
        t->target_box()->setValue(t->plan().target + 2.00);
        CHECK(t->plan().target_exit_limit > before);         // at its estimate, now higher
        CHECK(t->plan().stop_exit_limit == Approx(5.00));    // as typed
    }
    SECTION("back to shares: a stock draft again") {
        t->shares_button()->click();
        CHECK_FALSE(t->plan().option);
        CHECK(t->quantity_box()->suffix().isEmpty());
        CHECK(t->quantity_unit()->text() == "shares");
        CHECK(t->held_note()->isHidden());
    }
}

TEST_CASE("the ticket's confirmation names each exit's level, and the bracket goes out with it", "[ui][bracket][option]") {
    OptionUi c;
    c.option_ticket();
    auto* t = c.ticket();
    REQUIRE(t->review_button()->isEnabled());
    QStringList rows;
    QString how;
    t->on_confirm_dialog = [&](ui::BracketConfirmDialog* d) {
        rows = d->rows();
        if (auto* l = d->findChild<QLabel*>("bracket_confirm_how")) how = l->text();
        QTimer::singleShot(0, d, [d] { d->place_button()->click(); });
    };
    const double target = t->plan().target, stop = t->plan().stop;
    t->review_button()->click();
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].startsWith("1 | Entry | BUY | 1 | Limit 9.90"));
    CHECK(rows[1].contains(QString::fromUtf8("When TESTU ≥ %1").arg(QString::number(target, 'f', 2))));
    CHECK(rows[1].contains("| Market |"));
    CHECK(rows[2].contains(QString::fromUtf8("When TESTU ≤ %1").arg(QString::number(stop, 'f', 2))));
    CHECK(how.contains("last trade"));
    CHECK(how.contains("regular hours only"));
    CHECK(how.contains("with this app closed"));
    REQUIRE(c.o.rig.svc->orders().size() == 3);
    int with_trigger = 0;
    for (const auto& ord : c.o.rig.svc->orders()) {
        CHECK(ord.request.instrument.is_option());
        if (ord.request.trigger) {
            ++with_trigger;
            CHECK(ord.request.trigger->symbol == kUnd);
            CHECK(ord.request.trigger->instrument == c.o.und.id);
            // The levels sent are the levels confirmed.
            if (ord.request.bracket_role == market::BracketRole::TakeProfit) CHECK(ord.request.trigger->price == Approx(target));
            if (ord.request.bracket_role == market::BracketRole::StopLoss) CHECK(ord.request.trigger->price == Approx(stop));
        }
    }
    CHECK(with_trigger == 2);
}

TEST_CASE("the ticket estimates only from live quotes, says why when it can't, and its limit exits are then typed", "[ui][bracket][option][estimate]") {
    OptionUi c;
    c.option_ticket();
    auto* t = c.ticket();
    REQUIRE(std::isfinite(t->plan().target_estimate));
    auto blank = [](QDoubleSpinBox* b) { return b->cleanText().isEmpty(); };
    auto limits = [&] { t->exit_type_box()->setCurrentIndex(t->exit_type_box()->findData(int(OrderType::Limit))); };
    auto no_estimate = [&] {
        CHECK(std::isnan(t->plan().target_estimate));
        CHECK(std::isnan(t->plan().stop_estimate));
        CHECK_FALSE(t->summary()->text().contains("Risk"));
        CHECK_FALSE(c.line(ui::kDraftTargetRef)->pnl.contains(QString::fromUtf8("≈")));
    };

    SECTION("a stale, a delayed and a snapshot option quote, and a stale underlying") {
        QString why;
        SECTION("stale") { c.o.opt_age = 60000; why = "No estimate for TESTU from the option's quote: quote 1 min old, not live."; }
        SECTION("delayed") { c.o.opt_delayed = true; why = "No estimate for TESTU from the option's quote: quote is delayed, not live."; }
        SECTION("snapshot") { c.o.opt_stream = false; why = "No estimate for TESTU from the option's quote: quote is a snapshot, not live."; }
        SECTION("the underlying") { c.o.und_age = 60000; why = "No estimate for TESTU from its quote: quote 1 min old, not live."; }
        t->option_quote_moved();
        no_estimate();
        CHECK(t->estimate_note()->text() == why);
    }
    SECTION("a quote that grows old with no tick loses its estimate, and gets it back") {
        c.o.opt_age = 60000;
        REQUIRE(wait_until([&] { return std::isnan(t->plan().target_estimate); }, 3000));
        no_estimate();
        c.o.opt_age = 0;
        REQUIRE(wait_until([&] { return std::isfinite(t->plan().target_estimate); }, 3000));
        CHECK(t->estimate_note()->text().contains("IV"));
    }
    SECTION("limit exits with no live quote stay empty, and nothing is sent until both are typed") {
        c.o.opt_age = 60000;
        t->option_quote_moved();
        limits();
        CHECK(std::isnan(t->plan().target_exit_limit));
        CHECK(std::isnan(t->plan().stop_exit_limit));
        CHECK(blank(t->target_limit_box()));
        CHECK(blank(t->stop_exit_limit_box()));
        CHECK(t->estimate_note()->text().endsWith("Type the exits' limits."));
        CHECK(refused(t->issues()));
        CHECK_FALSE(t->review_button()->isEnabled());
        t->target_limit_box()->setValue(13.00);
        CHECK(refused(t->issues()));
        t->stop_exit_limit_box()->setValue(8.00);
        INFO(codes(t->issues()).toStdString());
        CHECK_FALSE(refused(t->issues()));
        CHECK_FALSE(t->estimate_note()->text().contains("Type the exits"));
        // The quote comes back: what was typed stays.
        c.o.opt_age = 0;
        t->option_quote_moved();
        REQUIRE(std::isfinite(t->plan().target_estimate));
        CHECK(t->plan().target_exit_limit == Approx(13.00));
        CHECK(t->plan().stop_exit_limit == Approx(8.00));
        CHECK(t->target_limit_box()->value() == Approx(13.00));
    }
    SECTION("a limit already there stays when the quote stops being live, unless its level moves") {
        limits();
        const double tp = t->plan().target_exit_limit, sl = t->plan().stop_exit_limit;
        REQUIRE(std::isfinite(tp));
        REQUIRE(std::isfinite(sl));
        c.o.opt_age = 60000;
        t->option_quote_moved();
        CHECK(t->plan().target_exit_limit == Approx(tp));
        CHECK(t->plan().stop_exit_limit == Approx(sl));
        t->set_line_price(ui::kDraftStopRef, t->plan().stop - 3.00);
        CHECK(std::isnan(t->plan().stop_exit_limit));  // it was the estimate at another level
        CHECK(blank(t->stop_exit_limit_box()));
        CHECK(t->plan().target_exit_limit == Approx(tp));
        CHECK_FALSE(t->review_button()->isEnabled());
        c.o.opt_age = 0;
        t->option_quote_moved();
        CHECK(t->plan().stop_exit_limit < sl);
    }
    SECTION("the confirmation without an estimate shows no figure, and says why") {
        c.o.opt_age = 60000;
        t->option_quote_moved();
        INFO(codes(t->issues()).toStdString());
        REQUIRE(t->review_button()->isEnabled());  // market exits, a paper account
        QStringList texts;
        t->on_confirm_dialog = [&](ui::BracketConfirmDialog* d) {
            for (auto* l : d->findChildren<QLabel*>()) texts << l->text();
            QTimer::singleShot(0, d, [d] { d->reject(); });
        };
        t->review_button()->click();
        REQUIRE_FALSE(texts.isEmpty());
        CHECK_FALSE(texts.contains("Loss if filled at stop"));
        CHECK_FALSE(texts.contains("Gain at target"));
        CHECK(texts.join("\n").contains("quote 1 min old, not live. The loss at the stop and the gain at the target can't be shown."));
    }
}

TEST_CASE("only the owner's typing or a live quote sets a limit exit", "[ui][bracket][option][estimate]") {
    OptionUi c;
    c.option_ticket();
    auto* t = c.ticket();
    REQUIRE(std::isfinite(t->plan().target_estimate));
    auto* tp = t->target_limit_box();
    auto* sl = t->stop_exit_limit_box();
    auto type = [](QDoubleSpinBox* b, const QString& text) {  // as the keyboard does, without the commit
        auto* e = b->findChild<QLineEdit*>();
        e->setText(text);
        Q_EMIT e->textEdited(text);
    };
    auto stale = [&](bool on) {
        c.o.opt_age = on ? 60000 : 0;
        t->option_quote_moved();
    };
    auto limits = [&] { t->exit_type_box()->setCurrentIndex(t->exit_type_box()->findData(int(OrderType::Limit))); };

    SECTION("the wheel over a box without focus, or a step in an empty one, sets nothing") {
        stale(true);
        limits();
        for (auto* b : t->findChildren<QAbstractSpinBox*>()) {
            QWheelEvent wheel(QPointF(5, 5), b->mapToGlobal(QPointF(5, 5)), QPoint(), QPoint(0, 120), Qt::NoButton, Qt::NoModifier,
                              Qt::NoScrollPhase, false);
            const QString before = b->text();
            b->clearFocus();
            QApplication::sendEvent(b, &wheel);
            CHECK(b->text() == before);
        }
        for (auto* b : {tp, sl}) b->stepBy(1);
        CHECK(std::isnan(t->plan().target_exit_limit));
        CHECK(std::isnan(t->plan().stop_exit_limit));
        CHECK_FALSE(t->review_button()->isEnabled());
    }
    SECTION("the value already there, typed again, is the owner's") {
        limits();
        stale(true);
        CHECK(t->estimate_note()->text().endsWith("The limits you haven't typed are from the last live quotes."));
        const double was = t->plan().target_exit_limit;
        type(tp, tp->text());
        Q_EMIT tp->editingFinished();
        c.o.opt_bid += 1.00;
        c.o.opt_ask += 1.00;
        const double other = t->plan().stop_exit_limit;
        stale(false);
        CHECK(t->plan().target_exit_limit == Approx(was));
        CHECK(t->plan().stop_exit_limit > other);  // the other still follows
    }
    SECTION("0 is no limit: it follows the estimate again, or is asked for") {
        limits();
        tp->setValue(12.00);
        REQUIRE(t->plan().target_exit_limit == Approx(12.00));
        stale(true);
        tp->setValue(0);
        CHECK(std::isnan(t->plan().target_exit_limit));
        CHECK(t->estimate_note()->text().endsWith("Type the exits' limits."));
        CHECK_FALSE(t->review_button()->isEnabled());
        stale(false);
        CHECK(std::isfinite(t->plan().target_exit_limit));
        CHECK(tp->value() == Approx(t->plan().target_exit_limit));
    }
    SECTION("another strike or side with no live quote empties both limits, typed or not") {
        limits();
        tp->setValue(12.00);
        stale(true);
        SECTION("strike") {
            auto* k = t->strike_box();
            REQUIRE(k->count() > 1);
            k->setCurrentIndex(k->currentIndex() == 0 ? 1 : 0);
        }
        SECTION("side") { t->findChild<QPushButton*>("bracket_sell")->click(); }
        CHECK(std::isnan(t->plan().target_exit_limit));
        CHECK(std::isnan(t->plan().stop_exit_limit));
        CHECK_FALSE(t->review_button()->isEnabled());
    }
    SECTION("the portfolio's display freshness doesn't make an old quote live") {
        c.o.rig.svc->set_freshness_ms(600000);
        stale(true);
        CHECK(std::isnan(t->plan().target_estimate));
        limits();
        CHECK(std::isnan(t->plan().target_exit_limit));
    }
    SECTION("text typed and not committed is what Review confirms, and the dialog's figures are at the limits") {
        limits();
        sl->setValue(1.00);
        for (auto* b : t->findChildren<QCheckBox*>())
            if (b->objectName() != t->findChild<QCheckBox*>("bracket_trigger_rth")->objectName()) b->setChecked(true);
        spin(50);
        INFO(codes(t->issues()).toStdString());
        REQUIRE(t->review_button()->isEnabled());
        type(tp, "13.00");
        QString all;
        t->on_confirm_dialog = [&](ui::BracketConfirmDialog* d) {
            for (auto* l : d->findChildren<QLabel*>()) all += l->text() + "\n";
            // The quotes move behind the dialog: nothing in it, or in what is sent, does.
            c.o.opt_bid += 2.00;
            c.o.opt_ask += 2.00;
            t->option_quote_moved();
            QTimer::singleShot(0, d, [d] { d->reject(); });
        };
        t->review_button()->click();
        INFO(all.toStdString());
        CHECK(t->plan().target_exit_limit == Approx(13.00));
        CHECK(all.contains("(at its limit 13.00, the least it sells for"));
        CHECK(all.contains("(at its limit 1.00, the least it sells for"));
    }
}

TEST_CASE("the chart ticket and Quick Trade confirm the same option bracket with the same words", "[ui][bracket][option][quicktrade]") {
    OptionUi c;
    c.o.rig.clock = QDateTime::currentMSecsSinceEpoch();  // Quick Trade judges a quote's age on the wall clock
    c.option_ticket();
    auto* t = c.ticket();
    REQUIRE(t->review_button()->isEnabled());
    auto read = [](ui::BracketConfirmDialog* d, QStringList& out) {
        for (auto* l : d->findChildren<QLabel*>())
            if (l->objectName() != "confirm_countdown") out << l->text();
        out << d->rows();
        QTimer::singleShot(0, d, [d] { d->reject(); });
    };
    QStringList from_ticket, from_panel;
    QString left_ticket, left_panel;
    c.o.rig.clock = QDateTime::currentMSecsSinceEpoch();
    t->option_quote_moved();
    t->on_confirm_dialog = [&](ui::BracketConfirmDialog* d) {
        left_ticket = d->countdown()->text();
        read(d, from_ticket);
    };
    t->review_button()->click();
    REQUIRE_FALSE(from_ticket.isEmpty());

    ui::QuickTradePanel qt(c.ctx);
    qt.show();
    qt.load(t->plan().contract, ui::Follow::Mid);
    REQUIRE(wait_until([&] { return qt.form()->contract().has_value(); }, 3000));
    qt.set_tpsl(true);
    if (qt.tpsl_basis() != ui::TpslBasis::Stock) REQUIRE(qt.choose_basis(ui::TpslBasis::Stock));
    REQUIRE(wait_until([&] { return qt.underlying_form()->contract().has_value(); }, 3000));
    qt.tp_box()->setValue(t->plan().target);
    qt.sl_box()->setValue(t->plan().stop);
    c.o.rig.clock = QDateTime::currentMSecsSinceEpoch();
    qt.set_tpsl(true);
    INFO(qt.status_text().toStdString());
    REQUIRE(qt.tp_level() == Approx(t->plan().target));
    REQUIRE(qt.sl_level() == Approx(t->plan().stop));
    REQUIRE(qt.buy_button()->isEnabled());
    qt.on_bracket_dialog = [&](ui::BracketConfirmDialog* d) {
        left_panel = d->countdown()->text();
        read(d, from_panel);
    };
    qt.buy_button()->click();
    REQUIRE_FALSE(from_panel.isEmpty());
    CHECK(from_panel.join("\n").toStdString() == from_ticket.join("\n").toStdString());
    CHECK(from_ticket.contains("Loss if filled at stop"));
    CHECK(left_ticket == "Expires in 30 s");
    CHECK(left_panel == left_ticket);
}

TEST_CASE("a confirmation's countdown is the time the service has left", "[ui][bracket][trading]") {
    OptionRig o;  // its service's clock is not the wall clock
    auto left = [&](Millis expires_in) { return ui::confirm_deadline(*o.rig.svc, o.rig.clock + expires_in) - now_ms(); };
    CHECK(std::abs(left(12000) - 12000) < 1000);
    CHECK(left(-5000) <= 0);
    CHECK(left(90000) <= swa::orders::OrderService::kConfirmationMs);
}

TEST_CASE("the ticket's chain follows the app's when Settings changes its provider", "[ui][bracket][option]") {
    OptionUi c;
    c.option_ticket();
    auto* t = c.ticket();
    REQUIRE(t->strike_box()->count() == 5);
    auto next = std::make_unique<UndChain>();
    next->ks = {595, 600, 605};
    next->name = "fake2";
    // As the app does: the shared chain takes the new provider, then the old one is destroyed.
    c.chain.set_provider(next.get());
    c.fake.reset();
    REQUIRE(wait_until([&] { return t->strike_box()->count() == 3; }, 3000));
    CHECK(t->strike_box()->itemData(0).toDouble() == Approx(595));
    // Another expiry is asked of the new provider (the old one's memory is gone).
    t->expiry_box()->setCurrentIndex(1);
    REQUIRE(wait_until([&] { return t->plan().contract.valid() && t->plan().contract.expiry == in_days(58); }, 3000));
    CHECK(t->plan().contract.strike == Approx(595));
    c.fake = std::move(next);
}

TEST_CASE("strikes around a price: so many below it, as many at or above it", "[options]") {
    const QVector<double> ks{90, 95, 100, 105, 110, 115};
    using R = QPair<int, int>;
    CHECK(swa::options::strikes_around(ks, 101, 2) == R{1, 5});    // 95 100 | 105 110
    CHECK(swa::options::strikes_around(ks, 105, 2) == R{1, 5});    // the price's own strike is at it, not below
    CHECK(swa::options::strikes_around(ks, 105.01, 2) == R{2, 6});
    CHECK(swa::options::strikes_around(ks, 91, 2) == R{0, 3});     // the list's ends: fewer, not more of the other side
    CHECK(swa::options::strikes_around(ks, 200, 2) == R{4, 6});
    CHECK(swa::options::strikes_around(ks, 1, 2) == R{0, 2});
    CHECK(swa::options::strikes_around(ks, kNaN, 2) == R{0, 6});
    CHECK(swa::options::strikes_around({}, 100, 2) == R{0, 0});
}

TEST_CASE("the ticket lists five strikes below the underlying and five at or above it", "[ui][bracket][option]") {
    OptionUi c;
    c.fake->ks.clear();
    for (double k = 520; k <= 640; k += 5) c.fake->ks.push_back(k);
    c.option_ticket();
    auto* t = c.ticket();
    auto listed = [&] {
        QVector<double> out;
        for (int i = 0; i < t->strike_box()->count(); ++i) out.push_back(t->strike_box()->itemData(i).toDouble());
        return out;
    };
    // The underlying is at 580.02.
    CHECK(listed() == QVector<double>{560, 565, 570, 575, 580, 585, 590, 595, 600, 605});
    CHECK(t->strike_box()->currentData().toDouble() == Approx(580));
    const auto id = t->plan().contract.id;
    auto moves_to = [&](double last) {
        c.o.und_last = last;
        c.o.und_bid = last - 0.02;
        c.o.und_ask = last + 0.02;
    };
    SECTION("the list follows the price; a strike the price is on is at it") {
        moves_to(590);
        CHECK(wait_until([&] { return listed() == QVector<double>{565, 570, 575, 580, 585, 590, 595, 600, 605, 610}; }, 3000));
        CHECK(t->plan().contract.id == id);
    }
    SECTION("a chosen strike the price has left stays listed and chosen, until another is picked") {
        moves_to(620);
        CHECK(wait_until([&] { return listed() == QVector<double>{580, 595, 600, 605, 610, 615, 620, 625, 630, 635, 640}; }, 3000));
        CHECK(t->strike_box()->currentData().toDouble() == Approx(580));
        CHECK(t->plan().contract.id == id);
        t->strike_box()->setCurrentIndex(t->strike_box()->findData(620.0));
        CHECK(t->plan().contract.strike == Approx(620));
        CHECK(wait_until([&] { return listed() == QVector<double>{595, 600, 605, 610, 615, 620, 625, 630, 635, 640}; }, 3000));
    }
    SECTION("the list doesn't change while it is open") {
        t->strike_box()->showPopup();
        REQUIRE(t->strike_box()->view()->isVisible());
        moves_to(620);
        spin(1300);
        CHECK(listed().front() == Approx(560));
        t->strike_box()->hidePopup();
        CHECK(wait_until([&] { return listed().back() == 640; }, 3000));
        CHECK(t->plan().contract.id == id);
    }
    SECTION("without a price every strike is listed and none chosen; the nearest is chosen once there is one") {
        moves_to(kNaN);
        t->chart_price = [] { return kNaN; };
        auto next = std::make_unique<UndChain>();
        next->ks = {595, 600, 605};
        next->name = "fake2";
        c.chain.set_provider(next.get());
        c.fake.reset();
        CHECK(wait_until([&] { return listed() == QVector<double>{595, 600, 605}; }, 3000));
        CHECK(t->strike_box()->currentIndex() == -1);
        CHECK_FALSE(t->plan().contract.valid());
        CHECK_FALSE(t->review_button()->isEnabled());
        moves_to(601);
        CHECK(wait_until([&] { return t->plan().contract.valid(); }, 3000));
        CHECK(t->plan().contract.strike == Approx(600));
        c.fake = std::move(next);
    }
}

TEST_CASE("the ticket highlights the chosen one of Shares and Options", "[ui][bracket][option]") {
    OptionUi c;
    c.w->show();
    c.option_ticket();
    auto* t = c.ticket();
    // The button's fill, beside its text.
    auto highlighted = [](QPushButton* b) {
        spin(20);
        const QImage img = b->grab().toImage();
        // A style may shade the colour (Fusion lightens it), so: nearer to the highlight than to a button's own.
        const QColor at = img.pixelColor(img.width() / 10, img.height() / 2);
        auto away = [&](QPalette::ColorRole role) {
            const QColor c = b->palette().color(role);
            return std::abs(at.red() - c.red()) + std::abs(at.green() - c.green()) + std::abs(at.blue() - c.blue());
        };
        return away(QPalette::Highlight) < away(QPalette::Button);
    };
    CHECK(highlighted(t->options_button()));
    CHECK_FALSE(highlighted(t->shares_button()));
    t->shares_button()->click();
    CHECK(highlighted(t->shares_button()));
    CHECK_FALSE(highlighted(t->options_button()));
}

TEST_CASE("the ticket's option entry can be Market: it pays ≈ the ask, and goes out as a market buy", "[ui][bracket][option]") {
    OptionUi c;
    c.option_ticket();
    auto* t = c.ticket();
    REQUIRE(t->review_button()->isEnabled());
    auto* type = t->option_entry_type_box();
    REQUIRE(type);
    CHECK(type->isVisibleTo(t));
    CHECK(type->currentText() == "Limit");
    CHECK(t->option_limit_box()->isEnabled());
    CHECK(t->plan().option_limit == Approx(9.90));  // the mid
    type->setCurrentIndex(type->findData(int(OrderType::Market)));
    CHECK(t->plan().option_entry_type == OrderType::Market);
    // The box can't be typed in, and shows the ask the entry is reckoned to pay; the cost is "≈" at the ask.
    CHECK_FALSE(t->option_limit_box()->isEnabled());
    CHECK(t->option_limit_box()->value() == Approx(10.00));
    CHECK(t->plan().option_entry_price() == Approx(10.00));
    CHECK(t->summary()->text().startsWith(QString::fromUtf8("≈ Cost $1,000.00")));
    CHECK(t->draft().entry.type == OrderType::Market);
    CHECK(std::isnan(t->draft().entry.limit_price));
    CHECK(c.line(ui::kDraftEntryRef)->text.endsWith(QString::fromUtf8("· MKT")));
    INFO(codes(t->issues()).toStdString());
    REQUIRE(t->review_button()->isEnabled());
    SECTION("back to Limit: the limit kept, the box open again") {
        type->setCurrentIndex(type->findData(int(OrderType::Limit)));
        CHECK(t->option_limit_box()->isEnabled());
        CHECK(t->option_limit_box()->value() == Approx(9.90));
        CHECK(t->draft().entry.type == OrderType::Limit);
        CHECK(t->draft().entry.limit_price == Approx(9.90));
    }
    SECTION("a typed limit is kept through ticks while Market, and back") {
        type->setCurrentIndex(type->findData(int(OrderType::Limit)));
        t->option_limit_box()->setValue(9.85);
        REQUIRE(t->plan().option_limit == Approx(9.85));
        type->setCurrentIndex(type->findData(int(OrderType::Market)));
        c.o.opt_bid = 10.20;
        c.o.opt_ask = 10.40;
        t->option_quote_moved();
        CHECK(t->option_limit_box()->value() == Approx(10.40));  // the box follows the ask
        CHECK(t->plan().option_limit == Approx(9.85));           // the typed limit doesn't move
        type->setCurrentIndex(type->findData(int(OrderType::Limit)));
        CHECK(t->option_limit_box()->value() == Approx(9.85));
        CHECK(t->draft().entry.limit_price == Approx(9.85));
    }
    SECTION("no ask: a dash, not a price, and the ticket says so") {
        c.o.opt_ask = kNaN;
        t->option_quote_moved();
        CHECK(std::isnan(t->plan().option_ask));
        CHECK(t->option_limit_box()->text() == QString::fromUtf8("—"));
        CHECK_FALSE(t->summary()->text().contains("Cost"));
        CHECK(has(t->issues(), "bracket.option.ask", Issue::Notice));
    }
    SECTION("another strike keeps Market, at the new contract's ask") {
        REQUIRE(t->strike_box()->count() > 1);
        const int now = t->strike_box()->currentIndex();
        c.o.opt_ask = 11.00;
        c.o.opt_bid = 10.80;
        t->strike_box()->setCurrentIndex(now == 0 ? 1 : now - 1);
        REQUIRE(wait_until([&] { return std::isfinite(t->plan().option_ask); }, 3000));
        CHECK(t->plan().option_entry_type == OrderType::Market);
        CHECK(type->currentText() == "Market");
        CHECK(t->plan().option_ask == Approx(11.00));
    }
    SECTION("Back from the confirmation: the ask now, not the one frozen while it was open") {
        t->on_confirm_dialog = [&](ui::BracketConfirmDialog* d) {
            c.o.opt_bid = 10.30;  // the option moves while the dialog is open
            c.o.opt_ask = 10.50;
            QTimer::singleShot(0, d, [d] { d->reject(); });
        };
        t->review_button()->click();
        CHECK(t->plan().option_ask == Approx(10.50));
        CHECK(t->option_limit_box()->value() == Approx(10.50));
        CHECK(t->summary()->text().startsWith(QString::fromUtf8("≈ Cost $1,050.00")));
    }
    SECTION("Shares and back to Options: a fresh option draft, at a limit") {
        t->shares_button()->click();
        t->options_button()->click();
        REQUIRE(wait_until([&] { return t->plan().contract.valid(); }, 3000));
        CHECK(t->plan().option_entry_type == OrderType::Limit);
        CHECK(type->currentText() == "Limit");
        CHECK(t->option_limit_box()->isEnabled());
    }
    SECTION("the confirmation names it, with its caution, and the market buy goes out") {
        QStringList rows, texts;
        t->on_confirm_dialog = [&](ui::BracketConfirmDialog* d) {
            rows = d->rows();
            for (auto* l : d->findChildren<QLabel*>()) texts << l->text();
            QTimer::singleShot(0, d, [d] { d->place_button()->click(); });
        };
        t->review_button()->click();
        REQUIRE(rows.size() == 3);
        CHECK(rows[0].startsWith("1 | Entry | BUY | 1 | Market |"));
        const QString all = texts.join("\n");
        CHECK(all.contains("A market entry buys at the option's ask"));
        CHECK(all.contains(QString::fromUtf8("≈ $1,000.00")));
        REQUIRE(wait_until([&] { return c.o.rig.svc->orders().size() == 3; }, 3000));
        int markets = 0;
        for (const auto& ord : c.o.rig.svc->orders())
            if (!ord.request.trigger) {
                CHECK(ord.request.type == OrderType::Market);
                CHECK(ord.request.side == Side::Buy);
                ++markets;
            }
        CHECK(markets == 1);
    }
}

TEST_CASE("the put bracket buys a put, and its exits sell it", "[ui][bracket][option]") {
    OptionUi c;
    c.option_ticket(Side::Sell);
    auto* t = c.ticket();
    REQUIRE(t->review_button()->isEnabled());
    CHECK(t->plan().contract.right == QChar('P'));
    QStringList rows;
    t->on_confirm_dialog = [&](ui::BracketConfirmDialog* d) {
        rows = d->rows();
        QTimer::singleShot(0, d, [d] { d->place_button()->click(); });
    };
    const double target = t->plan().target, stop = t->plan().stop;
    CHECK(target < t->plan().reference);  // a put gains as the underlying falls
    CHECK(stop > t->plan().reference);
    t->review_button()->click();
    INFO(rows.join("\n").toStdString());
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].startsWith("1 | Entry | BUY | 1 | Limit"));
    CHECK(rows[1].startsWith("2 | Take profit | SELL | 1 |"));
    CHECK(rows[1].contains(QString::fromUtf8("When TESTU ≤ %1").arg(QString::number(target, 'f', 2))));
    CHECK(rows[2].startsWith("3 | Stop loss | SELL | 1 |"));
    CHECK(rows[2].contains(QString::fromUtf8("When TESTU ≥ %1").arg(QString::number(stop, 'f', 2))));
    REQUIRE(c.o.rig.svc->orders().size() == 3);
    for (const auto& ord : c.o.rig.svc->orders()) {
        CHECK(ord.request.instrument.is_option());
        CHECK(ord.request.instrument.right == QChar('P'));
        CHECK(ord.request.side == (ord.request.trigger ? Side::Sell : Side::Buy));
    }
}

TEST_CASE("option brackets are offered only where the broker holds their exits", "[ui][bracket][option]") {
    SECTION("the demo with conditions: the menu items and the ticket's toggle") {
        OptionUi c;
        QMenu m;
        c.w->fill_bracket_menu(&m, std::nullopt);
        // Both items buy their option: neither says "Sell".
        REQUIRE(action(m, "bracket_call_option"));
        REQUIRE(action(m, "bracket_put_option"));
        CHECK(action(m, "bracket_call_option")->text() == QString::fromUtf8("Buy option bracket · call"));
        CHECK(action(m, "bracket_put_option")->text() == QString::fromUtf8("Buy option bracket · put"));
        c.w->start_bracket(Side::Buy, std::nullopt);
        REQUIRE(c.ticket());
        CHECK(c.ticket()->options_offered());
        // The side buttons read Buy and Sell for shares, Call and Put for options, and back.
        auto* t = c.ticket();
        CHECK(t->buy_button()->text() == "Buy");
        CHECK(t->sell_button()->text() == "Sell");
        t->set_option_mode(true);
        CHECK(t->buy_button()->text() == "Call");
        CHECK(t->sell_button()->text() == "Put");
        CHECK(t->sell_button()->toolTip() == "Buy a put: it gains as TESTU falls.");
        t->set_option_mode(false);
        CHECK(t->buy_button()->text() == "Buy");
        CHECK(t->sell_button()->text() == "Sell");
        CHECK(t->sell_button()->toolTip().isEmpty());
    }
    SECTION("without conditions: neither") {
        OptionUi c(false);
        QMenu m;
        c.w->fill_bracket_menu(&m, std::nullopt);
        CHECK_FALSE(action(m, "bracket_call_option"));
        CHECK_FALSE(action(m, "bracket_put_option"));
        c.w->start_bracket(Side::Buy, std::nullopt);
        REQUIRE(c.ticket());
        QString why;
        CHECK_FALSE(c.ticket()->options_offered(&why));
        CHECK(why.contains("can't hold"));
        c.ticket()->set_option_mode(true);
        CHECK_FALSE(c.ticket()->plan().option);
    }
}

TEST_CASE("Settings → Trading keeps what option bracket exits watch", "[ui][bracket][option][settings]") {
    OptionUi c;
    ui::TradingPage page(c.ctx);
    REQUIRE(page.bracket_trigger_method());
    CHECK(page.bracket_trigger_method()->currentData().toInt() == int(TriggerMethod::Last));
    CHECK(page.bracket_trigger_rth()->isChecked());
    page.bracket_trigger_method()->setCurrentIndex(page.bracket_trigger_method()->findData(int(TriggerMethod::Midpoint)));
    page.bracket_trigger_rth()->setChecked(false);
    page.save();
    const auto d = ui::BracketDefaults::load(c.s.user.get());
    CHECK(d.trigger_method == TriggerMethod::Midpoint);
    CHECK_FALSE(d.trigger_rth);
    // A new option bracket starts from them.
    c.option_ticket();
    CHECK(c.ticket()->plan().method == TriggerMethod::Midpoint);
    CHECK_FALSE(c.ticket()->plan().regular_hours_only);
    CHECK(has(c.ticket()->issues(), "bracket.option.hours", Issue::Notice));
    // A damaged value keeps the safer default.
    c.s.user->set_setting(store::keys::bracket_trigger_method.name, "sometimes");
    c.s.user->set_setting(store::keys::bracket_trigger_rth.name, "maybe");
    const auto e = ui::BracketDefaults::load(c.s.user.get());
    CHECK(e.trigger_method == TriggerMethod::Last);
    CHECK(e.trigger_rth);
}

// ================================================================ working exits on the underlying's chart
TEST_CASE("a working option bracket's exits are drawn on the underlying's chart at their levels", "[ui][bracket][option][chart]") {
    OptionUi c;
    c.o.rig.clock += 7 * 3600000LL;  // Friday 15 January 2027, 10:00 in New York: the options market is open
    auto d = c.o.draft(true, 583.00, 577.25);
    d.entry.instrument = option_on(c.o.und, 'C', 580, in_days(30), c.master.ensure(option_on(c.o.und, 'C', 580, in_days(30))));
    c.o.rig.broker->resolve(d.entry.instrument, [&](market::BrokerContract bc) { d.entry.contract = bc; });
    d.option->underlying = c.o.und;
    const auto r = c.o.send(d);
    INFO(r.message.toStdString());
    REQUIRE(r.sent);
    REQUIRE(c.o.rig.spin_until([&] { return c.o.working(r); }));
    REQUIRE(wait_until([&] { return c.line(r.order_refs[1]) && c.line(r.order_refs[2]); }, 3000));
    CHECK(c.line(r.order_refs[0]) == nullptr);  // the entry's price is the option's: no line on the stock
    const auto* tp = c.line(r.order_refs[1]);
    CHECK(tp->price == Approx(583.00));
    CHECK(tp->text == QString::fromUtf8("TP TESTU ≥ 583.00 → SELL 2 580C MKT"));
    CHECK(tp->state == "HELD");
    CHECK(tp->grip);
    CHECK(tp->pnl.startsWith(QString::fromUtf8("≈ ")));
    const auto* sl = c.line(r.order_refs[2]);
    CHECK(sl->price == Approx(577.25));
    CHECK(sl->text.startsWith(QString::fromUtf8("SL TESTU ≤ 577.25")));
    // O1: display only, so a quiet option's older quote and a snapshot still give the "≈"; delayed data and a closed market
    // don't.
    auto pnl = [&](const std::function<void()>& change) {
        change();
        Q_EMIT c.o.rig.svc->orders_changed();  // the lines are built again (a timer does it every 30 s too)
        spin(20);
        return c.line(r.order_refs[1])->pnl;
    };
    const Millis open = c.o.rig.clock;
    CHECK(pnl([&] { c.o.opt_age = 60000; }).startsWith(QString::fromUtf8("≈ ")));
    CHECK(pnl([&] { c.o.opt_age = 0; c.o.opt_stream = false; }).startsWith(QString::fromUtf8("≈ ")));
    CHECK(pnl([&] { c.o.opt_stream = true; c.o.opt_delayed = true; }).isEmpty());
    CHECK(pnl([&] { c.o.opt_delayed = false; c.o.und_delayed = true; }).isEmpty());
    CHECK(pnl([&] { c.o.und_delayed = false; c.o.rig.clock = open + 12 * 3600000LL; }).isEmpty());  // 22:00 New York
    CHECK(pnl([&] { c.o.rig.clock = open; }).startsWith(QString::fromUtf8("≈ ")));
    // The card is the option bracket's, its exits by their levels.
    c.w->show_bracket_card(r.bracket_id);
    REQUIRE(c.w->bracket_card());
    const QString card = c.w->bracket_card()->text();
    CHECK(card.contains("Option bracket"));
    CHECK(card.contains(QString::fromUtf8("TESTU ≥ 583.00")));
    // The option's own chart (none here) would not draw them: the lines go by the level's symbol.
    ui::ChartOrdersEnv env;
    CHECK(ui::chart_orders(c.o.rig.svc->orders(), d.entry.instrument.code, "demo", "DEMO001", env).lines.isEmpty());

    SECTION("a modify from the Orders panel confirms the exit with what it waits for") {
        swa::orders::Confirmation conf;
        conf.draft.kind = market::OrderOp::Amend;
        conf.draft.request = c.o.rig.order(r.order_refs[1]).request;
        conf.paper = market::PaperFlag::Paper;
        conf.account = "DEMO001";
        ui::OrderConfirmDialog dlg(conf, {}, nullptr);
        QStringList texts;
        for (auto* l : dlg.findChildren<QLabel*>()) texts << l->text();
        INFO(texts.join(" | ").toStdString());
        CHECK(texts.contains("When"));
        CHECK(texts.contains(QString::fromUtf8("TESTU ≥ 583.00 · last trade · regular hours only")));
    }
    SECTION("exits whose conditions were changed in TWS to another contract: off the stock's chart, the card stays") {
        for (int k = 1; k < 3; ++k) {
            auto req = c.o.rig.order(r.order_refs[k]).request;
            req.trigger->symbol.clear();  // what the service keeps when the broker names another contract
            req.trigger->contract_ref = "5";
            CHECK_FALSE(ui::drawn_at_trigger(req));
            CHECK(std::isnan(ui::line_price(req)));  // a market exit: no level of its own to draw
        }
        CHECK(ui::bracket_chart_symbol(d.entry) == kUnd);
    }
    SECTION("a dragged level asks in the underlying's terms and moves only the level") {
        const auto m = ui::line_move(c.o.rig.order(r.order_refs[1]).request, 584.004);
        CHECK(m.trigger == Approx(584.00));
        CHECK(m.line == Approx(584.00));
        CHECK(std::isnan(m.limit));
        CHECK(ui::move_question(c.o.rig.order(r.order_refs[1]).request, m, 2) == QString::fromUtf8("Move the target to <b>TESTU ≥ 584.00</b>?"));
        const auto amend = c.o.rig.svc->amend_draft(r.order_refs[1], 2, m.limit, m.stop, m.trigger);
        REQUIRE(amend);
        INFO(codes(c.o.rig.svc->validate(*amend)).toStdString());
        REQUIRE(c.o.rig.send(*amend).sent);
        REQUIRE(c.o.rig.spin_until([&] { return c.o.rig.order(r.order_refs[1]).request.trigger->price == Approx(584.00); }));
        REQUIRE(wait_until([&] { return c.line(r.order_refs[1]) && c.line(r.order_refs[1])->price == Approx(584.00); }, 3000));
    }
}

TEST_CASE("an order whose condition the app can't name is drawn at its own price on its own chart", "[ui][chart][option]") {
    std::deque<swa::orders::TrackedOrder> all(1);
    auto& o = all.front();
    o.order_ref = "ext:demo:9";
    o.broker = "demo";
    o.account = "DEMO001";
    o.state = OrderState::Working;
    o.app_owned = false;
    o.request.instrument = TradeRig::stock("TESTA");
    o.request.side = Side::Sell;
    o.request.type = OrderType::Limit;
    o.request.limit_price = 101.50;
    o.request.quantity = 10;
    market::PriceTrigger t;  // a condition set in TWS on a contract the app has no name for
    t.contract_ref = "5";
    t.at_or_above = true;
    t.price = 50;
    o.request.trigger = t;
    ui::ChartOrdersEnv env;
    env.decimals = 2;
    auto lines = [&](const QString& symbol) { return ui::chart_orders(all, symbol, "demo", "DEMO001", env).lines; };
    REQUIRE(lines("TESTA").size() == 1);
    CHECK(lines("TESTA").front().price == Approx(101.50));
    CHECK(ui::line_symbol(o.request) == "TESTA");
    // Named, it is drawn on the watched stock's chart at its level, and not on its own.
    o.request.trigger->symbol = "TESTU";
    CHECK(lines("TESTA").isEmpty());
    REQUIRE(lines("TESTU").size() == 1);
    CHECK(lines("TESTU").front().price == Approx(50));
}

TEST_CASE("an option bracket draft on the underlying's chart, as a picture", "[.screenshot][ui][bracket][option]") {
    // SWA_OPTION_BRACKET_SHOT=<png>: the option ticket and its lines over the underlying's chart (a call; the put with
    // SWA_OPTION_BRACKET_SIDE=put; a market entry with SWA_OPTION_BRACKET_ENTRY=market).
    const QString path = qEnvironmentVariable("SWA_OPTION_BRACKET_SHOT");
    if (path.isEmpty()) return;
    OptionUi c;
    c.s.user->set_setting(store::keys::bracket_stop_atr.name, 0.3);
    c.s.user->set_setting(store::keys::bracket_target_atr.name, 0.5);
    c.w->resize(1100, 760);
    c.option_ticket(qEnvironmentVariable("SWA_OPTION_BRACKET_SIDE") == "put" ? Side::Sell : Side::Buy);
    REQUIRE(wait_until([&] { return c.ticket()->review_button()->isEnabled(); }, 3000));
    if (qEnvironmentVariable("SWA_OPTION_BRACKET_ENTRY") == "market") {
        auto* type = c.ticket()->option_entry_type_box();
        type->setCurrentIndex(type->findData(int(OrderType::Market)));
    }
    c.w->show();
    spin(80);
    c.bars();
    (void)c.w->view()->grab();
    CHECK(c.w->grab().save(path));
}

TEST_CASE("the ticket grows with its texts and rows, and scrolls above its buttons on a short chart", "[ui][bracket][option]") {
    OptionUi c;
    c.w->resize(1000, 1000);
    c.w->show();
    c.option_ticket();
    auto* t = c.ticket();
    auto squeezed = [&] {
        spin(50);
        QStringList out;
        for (auto* b : t->findChildren<QWidget*>())
            if ((qobject_cast<QAbstractSpinBox*>(b) || qobject_cast<QComboBox*>(b)) && b->isVisible() && b->height() < b->sizeHint().height())
                out << QString("%1 %2 of %3").arg(b->objectName()).arg(b->height()).arg(b->sizeHint().height());
        for (auto* b : t->findChildren<QLabel*>())  // no text cut off
            if (b->isVisible() && b->wordWrap() && b->height() < b->heightForWidth(b->width())) out << b->text().left(30);
        return out.join(", ").toStdString();
    };
    auto* bar = t->findChild<QScrollArea*>()->verticalScrollBar();
    CHECK(squeezed() == "");
    const int live = t->height();
    // After hours: the reason there is no estimate, then the limits' rows, their warning and "Type the exits' limits."
    c.o.opt_age = 700000;
    t->option_quote_moved();
    CHECK(squeezed() == "");
    CHECK(t->height() >= live);  // the buttons don't move up under the pointer
    t->exit_type_box()->setCurrentIndex(t->exit_type_box()->findData(int(OrderType::Limit)));
    CHECK(squeezed() == "");
    CHECK(t->height() > live);
    CHECK(bar->maximum() == 0);
    // A chart too short for it: it stays inside, the buttons stay in view, and the rest scrolls at full size.
    c.w->resize(1000, 420);
    CHECK(squeezed() == "");
    CHECK(t->geometry().bottom() < c.w->view()->height());
    CHECK(bar->maximum() > 0);
    CHECK(t->rect().contains(QRect(t->review_button()->mapTo(t, QPoint(0, 0)), t->review_button()->size())));
    c.w->resize(1000, 1000);
    CHECK(squeezed() == "");
    CHECK(bar->maximum() == 0);
    // The rows gone again, so is their room.
    const int tall = t->height();
    t->exit_type_box()->setCurrentIndex(t->exit_type_box()->findData(int(OrderType::Market)));
    CHECK(squeezed() == "");
    CHECK(t->height() < tall);
}

// ================================================================ the order ticket's expiry and strike lists
TEST_CASE("the first strike past a price is never the price's own", "[options]") {
    const QVector<double> ks{90, 95, 100, 105};
    using swa::options::strike_beyond;
    CHECK(strike_beyond(ks, 97, true) == 2);
    CHECK(strike_beyond(ks, 97, false) == 1);
    CHECK(strike_beyond(ks, 100, true) == 3);
    CHECK(strike_beyond(ks, 100, false) == 1);
    CHECK(strike_beyond(ks, 105, true) == -1);
    CHECK(strike_beyond(ks, 90, false) == -1);
    CHECK(strike_beyond(ks, kNaN, true) == -1);
    CHECK(strike_beyond(ks, kNaN, false) == -1);
    CHECK(strike_beyond({}, 100, true) == -1);
}

namespace {

// The chart's menu and the order ticket it opens, over a chain of strikes 520 to 640 by 5.
struct PickUi {
    OptionUi c;
    std::unique_ptr<ui::OrderTicket> t;
    PickUi() {
        c.fake->ks.clear();
        for (double k = 520; k <= 640; k += 5) c.fake->ks.push_back(k);
        t = std::make_unique<ui::OrderTicket>(c.ctx);
        c.ctx.open_ticket = [this](const ui::TicketRequest& r) {
            if (r.amend_ref.isEmpty()) t->open(r);
            else t->open_amend(r.amend_ref);
        };
    }
    void click(const QString& name) {
        QMenu m;
        c.w->fill_trade_menu(&m);
        REQUIRE(action(m, name));
        action(m, name)->trigger();
    }
    void buy(bool call) {
        click(call ? "buy_call" : "buy_put");
        REQUIRE(chosen());
    }
    bool chosen() {
        return wait_until([&] { return t->instrument().valid() && t->contract_resolved(); }, 3000);
    }
    void open(const Instrument& in, ui::TicketRequest::Side side = ui::TicketRequest::Side::Buy) {
        ui::TicketRequest r;
        r.instrument = in;
        r.side = side;
        t->open(r);
        REQUIRE(wait_until([&] { return t->contract_resolved(); }, 3000));
    }
    QVector<double> strikes() const {
        QVector<double> out;
        for (int i = 0; i < t->picker()->strike_box()->count(); ++i) out.push_back(t->picker()->strike_box()->itemData(i).toDouble());
        return out;
    }
    double strike() const { return t->picker()->strike_box()->currentData().toDouble(); }
    // As the owner picks a row: the list says it was activated.
    void pick(QComboBox* box, const QVariant& v) {
        const int i = box->findData(v);
        REQUIRE(i >= 0);
        box->setCurrentIndex(i);
        Q_EMIT box->activated(i);
    }
    void moves_to(double last) {
        c.o.und_last = last;
        c.o.und_bid = last - 0.02;
        c.o.und_ask = last + 0.02;
    }
    // The option's quotes are read as of now on the wall clock, which the ticket judges their age by.
    void live_quotes() { c.o.opt_age = c.o.rig.clock - now_ms(); }
};

}  // namespace

TEST_CASE("Buy call and Buy put on a chart open the order ticket on the nearest strike out of the money", "[ui][trading][option][picker]") {
    PickUi p;
    auto& t = *p.t;
    SECTION("a call: the strike above the price") {
        p.buy(true);
        CHECK(t.instrument().right == QChar('C'));
        CHECK(t.instrument().strike == Approx(585));  // TESTU is at 580.02
        CHECK(t.instrument().underlying == p.c.o.und.id);
        CHECK(t.side() == Side::Buy);
        CHECK(t.quantity_box()->value() == Approx(1));
        CHECK(t.quantity_box()->decimals() == 0);
        CHECK(t.limit_box()->value() == Approx(10.00));  // the ask
        CHECK(t.contract_label()->text() == t.instrument().display_name());
        CHECK_FALSE(t.picker()->isHidden());
        CHECK(p.strikes() == QVector<double>{560, 565, 570, 575, 580, 585, 590, 595, 600, 605});
        CHECK(p.strike() == Approx(585));
        // What would be sent is that option, in the chart's account.
        CHECK(t.draft().request.instrument.id == t.instrument().id);
        CHECK(t.draft().request.broker + "/" + t.draft().request.account == p.c.w->orders_account());
        INFO(codes(t.issues()).toStdString());
        CHECK(t.submit_button()->isEnabled());
    }
    SECTION("a put: the strike below the price") {
        p.buy(false);
        CHECK(t.instrument().right == QChar('P'));
        CHECK(t.instrument().strike == Approx(580));
        CHECK(t.side() == Side::Buy);
        CHECK(t.picker()->right_box()->currentText() == "Put");
    }
    SECTION("a price on a strike: the next one, on either side") {
        p.moves_to(580);
        p.buy(true);
        CHECK(t.instrument().strike == Approx(585));
        p.buy(false);
        CHECK(t.instrument().strike == Approx(575));
    }
    SECTION("an option expiring today isn't where it starts, and can be picked") {
        const QDate today = p.c.chain.today();
        p.c.fake->days = {today, today.addDays(2), today.addDays(9)};
        p.buy(true);
        CHECK(t.instrument().expiry == today.addDays(2));
        CHECK(t.picker()->expiry_box()->count() == 3);
        CHECK(t.picker()->expiry_box()->currentData().toDate() == today.addDays(2));
        p.pick(t.picker()->expiry_box(), today);
        REQUIRE(p.chosen());
        CHECK(t.instrument().expiry == today);
        CHECK(t.instrument().strike == Approx(585));
    }
    SECTION("the ticket is used again: a put after a call, then the stock's own") {
        p.buy(true);
        p.buy(false);
        CHECK(t.instrument().right == QChar('P'));
        p.open(p.c.o.und);
        CHECK(t.instrument().id == p.c.o.und.id);
        CHECK(t.picker()->isHidden());
        CHECK_FALSE(t.picker()->on());
    }
}

TEST_CASE("the ticket can't send anything until its option is chosen", "[ui][trading][option][picker]") {
    PickUi p;
    auto& t = *p.t;
    auto nothing_to_send = [&] {
        CHECK(t.picker()->choosing());
        CHECK_FALSE(t.instrument().valid());
        CHECK_FALSE(t.submit_button()->isEnabled());
        CHECK_FALSE(t.preview_button()->isEnabled());
        CHECK(has(t.issues(), "ticket.contract.choosing", Issue::Refusal));
        CHECK(t.position_button()->text().isEmpty());
        CHECK(t.ask_value()->text() == QString::fromUtf8("—"));
    };
    SECTION("while the strikes load") {
        p.c.fake->hold = true;
        p.click("buy_call");
        spin(50);
        nothing_to_send();
        CHECK(t.contract_label()->text() == "TESTU call");
        CHECK(t.status_text().contains("Loading"));
        REQUIRE(p.c.fake->held);
        p.c.fake->held();
        REQUIRE(p.chosen());
        CHECK(t.instrument().strike == Approx(585));
        CHECK(t.submit_button()->isEnabled());
    }
    SECTION("while a new expiry's strikes load: not the old contract either") {
        p.buy(true);
        REQUIRE(t.submit_button()->isEnabled());
        p.c.fake->hold = true;
        p.pick(t.picker()->expiry_box(), in_days(58));
        nothing_to_send();
        spin(50);
        nothing_to_send();
        REQUIRE(p.c.fake->held);
        p.c.fake->held();
        REQUIRE(p.chosen());
        CHECK(t.instrument().expiry == in_days(58));
    }
    SECTION("a put picked while the strikes load: the strike below the price") {
        p.c.fake->hold = true;
        p.click("buy_call");
        spin(50);
        p.pick(t.picker()->right_box(), false);
        nothing_to_send();
        CHECK(t.contract_label()->text() == "TESTU put");
        REQUIRE(p.c.fake->held);
        p.c.fake->held();
        REQUIRE(p.chosen());
        CHECK(t.instrument().right == QChar('P'));
        CHECK(t.instrument().strike == Approx(580));
    }
    SECTION("the strikes can't be had, and a put is picked: it asks again, for the put") {
        p.c.fake->fail = true;
        p.click("buy_call");
        spin(100);
        nothing_to_send();
        p.c.fake->fail = false;
        p.pick(t.picker()->right_box(), false);
        REQUIRE(p.chosen());
        CHECK(t.instrument().right == QChar('P'));
        CHECK(t.instrument().strike == Approx(580));
    }
    SECTION("the strikes can't be had: it says so, and picking the expiry again asks again") {
        p.c.fake->fail = true;
        p.click("buy_call");
        spin(100);
        nothing_to_send();
        CHECK(t.status_text() == market::fetch_error_text(market::FetchError::Disconnected));
        p.c.fake->fail = false;
        p.pick(t.picker()->expiry_box(), in_days(30));
        REQUIRE(p.chosen());
        CHECK(t.instrument().strike == Approx(585));
    }
    SECTION("without a price: every strike is listed, none is chosen, and one can be picked") {
        p.c.o.have_und = false;
        ui::TicketRequest r;
        r.instrument = p.c.o.und;
        r.pick = ui::TicketRequest::Pick::Call;
        t.open(r);
        REQUIRE(wait_until([&] { return p.strikes().size() == 25; }, 3000));
        nothing_to_send();
        CHECK(t.picker()->strike_box()->currentIndex() == -1);
        CHECK(t.status_text().contains("price"));
        SECTION("picked by hand") {
            p.pick(t.picker()->strike_box(), 600.0);
            REQUIRE(p.chosen());
            CHECK(t.instrument().strike == Approx(600));
        }
        SECTION("or chosen once there is a price") {
            p.c.o.have_und = true;
            REQUIRE(p.chosen());
            CHECK(t.instrument().strike == Approx(585));
        }
    }
}

TEST_CASE("another strike or expiry in the ticket is another order: its price starts again, its size stays", "[ui][trading][option][picker]") {
    PickUi p;
    auto& t = *p.t;
    p.buy(true);
    t.quantity_box()->setValue(3);
    t.limit_box()->setValue(7.50);
    const auto first = t.instrument().id;
    SECTION("a strike") {
        p.c.o.opt_ask = 6.00;
        p.pick(t.picker()->strike_box(), 595.0);
        REQUIRE(p.chosen());
        CHECK(t.instrument().id != first);
        CHECK(t.instrument().strike == Approx(595));
        CHECK(t.quantity_box()->value() == Approx(3));
        CHECK(t.limit_box()->value() == Approx(6.00));  // this contract's ask, not the 7.50 typed for the other
        CHECK(t.draft().request.instrument.id == t.instrument().id);
        CHECK(t.draft().request.contract.ref != QString());
    }
    SECTION("an expiry keeps the strike") {
        p.pick(t.picker()->strike_box(), 595.0);
        REQUIRE(p.chosen());
        p.pick(t.picker()->expiry_box(), in_days(58));
        REQUIRE(p.chosen());
        CHECK(t.instrument().strike == Approx(595));
        CHECK(t.instrument().expiry == in_days(58));
        CHECK(t.quantity_box()->value() == Approx(3));
    }
    SECTION("a put instead of the call keeps the expiry and the strike") {
        p.pick(t.picker()->expiry_box(), in_days(58));
        REQUIRE(p.chosen());
        p.pick(t.picker()->strike_box(), 595.0);
        REQUIRE(p.chosen());
        t.limit_box()->setValue(7.50);
        p.c.o.opt_ask = 6.00;
        p.pick(t.picker()->right_box(), false);
        REQUIRE(p.chosen());
        CHECK(t.instrument().right == QChar('P'));
        CHECK(t.instrument().strike == Approx(595));
        CHECK(t.instrument().expiry == in_days(58));
        CHECK(p.strike() == Approx(595));
        CHECK(t.contract_label()->text() == t.instrument().display_name());
        CHECK(t.quantity_box()->value() == Approx(3));
        CHECK(t.limit_box()->value() == Approx(6.00));  // the put's ask, not the 7.50 typed for the call
        CHECK(t.draft().request.instrument.id == t.instrument().id);
        const auto put = t.instrument().id;
        p.pick(t.picker()->right_box(), false);  // the same again changes nothing
        CHECK(t.instrument().id == put);
        p.pick(t.picker()->right_box(), true);
        REQUIRE(p.chosen());
        CHECK(t.instrument().right == QChar('C'));
        CHECK(t.instrument().strike == Approx(595));
    }
    SECTION("the contract's first quote is an old one: the price waits for the next, then stays") {
        p.c.o.opt_delayed = GENERATE(false, true);  // a delayed quote is never live, and settles it all the same
        p.c.o.opt_age = p.c.o.rig.clock - now_ms() + 3'600'000;
        p.c.o.opt_bid = 5.00;
        p.c.o.opt_ask = 6.00;
        p.pick(t.picker()->strike_box(), 595.0);
        REQUIRE(p.chosen());
        CHECK(t.limit_box()->value() == Approx(6.00));
        p.c.o.opt_ask = 5.50;
        p.live_quotes();
        REQUIRE(wait_until([&] { return std::abs(t.limit_box()->value() - 5.50) < 1e-9; }, 3000));
        p.c.o.opt_ask = 5.80;
        p.live_quotes();
        spin(1300);
        CHECK(t.limit_box()->value() == Approx(5.50));
    }
    SECTION("a price typed for the new contract is never put back") {
        p.pick(t.picker()->strike_box(), 595.0);
        REQUIRE(p.chosen());
        t.limit_box()->setValue(4.20);
        spin(1300);
        CHECK(t.limit_box()->value() == Approx(4.20));
    }
    SECTION("a stop is for one contract") {
        t.type_box()->setCurrentIndex(t.type_box()->findData(int(OrderType::StopLimit)));
        REQUIRE(t.type_box()->currentData().toInt() == int(OrderType::StopLimit));
        t.stop_box()->setValue(11.00);
        p.pick(t.picker()->strike_box(), 595.0);
        REQUIRE(p.chosen());
        CHECK(t.type_box()->currentData().toInt() == int(OrderType::StopLimit));
        CHECK(t.stop_box()->value() == Approx(0));
        CHECK(t.limit_box()->value() == Approx(0));
    }
    SECTION("the lists follow the price; the contract doesn't, and stays listed") {
        p.moves_to(620);
        CHECK(wait_until([&] { return p.strikes() == QVector<double>{585, 595, 600, 605, 610, 615, 620, 625, 630, 635, 640}; }, 3000));
        CHECK(t.instrument().id == first);
        CHECK(p.strike() == Approx(585));
        CHECK(t.limit_box()->value() == Approx(7.50));
    }
}

TEST_CASE("every new option order has the expiry and strike lists, and Modify has none", "[ui][trading][option][picker]") {
    PickUi p;
    auto& t = *p.t;
    p.buy(true);
    const Instrument call = t.instrument();
    SECTION("opened on a contract: the lists show it and change nothing") {
        p.buy(false);
        p.open(call, ui::TicketRequest::Side::Sell);
        CHECK(wait_until([&] { return p.strikes().size() == 10; }, 3000));
        CHECK_FALSE(t.picker()->isHidden());
        CHECK(t.instrument().id == call.id);
        CHECK(p.strike() == Approx(585));
        CHECK(t.picker()->right_box()->currentText() == "Call");  // it was a put's ticket before
        CHECK(t.side() == Side::Sell);
        spin(1300);
        CHECK(t.instrument().id == call.id);
    }
    SECTION("a contract the chain doesn't list stays alone and chosen") {
        const Instrument odd = option_on(p.c.o.und, 'C', 700, in_days(12), 77);
        p.open(odd);
        spin(100);
        CHECK(t.instrument().id == odd.id);
        CHECK(p.strikes() == QVector<double>{700});
        CHECK(t.picker()->expiry_box()->currentData().toDate() == in_days(12));
        CHECK(t.picker()->expiry_box()->count() == 3);
    }
    SECTION("Modify: a working order's contract doesn't change") {
        t.limit_box()->setValue(5.00);  // works, doesn't fill
        t.on_confirm_dialog = [](ui::OrderConfirmDialog* d) { QTimer::singleShot(0, d, [d] { d->place_button()->click(); }); };
        REQUIRE(t.submit_button()->isEnabled());
        t.submit_button()->click();
        INFO(t.status_text().toStdString());
        REQUIRE_FALSE(t.last_order_ref().isEmpty());
        const QString ref = t.last_order_ref();
        CHECK(p.c.o.rig.svc->order(ref)->request.instrument.id == call.id);
        REQUIRE(wait_until([&] { return p.c.o.rig.svc->order(ref)->working(); }, 3000));
        t.open_amend(ref);
        CHECK(t.amending());
        CHECK(t.picker()->isHidden());
        CHECK(t.instrument().id == call.id);
        spin(1300);
        CHECK(t.instrument().id == call.id);
        CHECK(t.limit_box()->value() == Approx(5.00));
    }
    SECTION("closed: it holds no demand, and shown again it goes on") {
        t.close();
        CHECK(t.picker()->on());
        t.show();
        p.moves_to(620);
        CHECK(wait_until([&] { return p.strikes().contains(640); }, 3000));
    }
}

TEST_CASE("the chart offers Buy call and Buy put only for a stock with an option chain", "[ui][trading][option][picker]") {
    PickUi p;
    auto offered = [&] {
        QMenu m;
        p.c.w->fill_trade_menu(&m);
        return action(m, "buy_call") && action(m, "buy_put");
    };
    QMenu m;
    p.c.w->fill_trade_menu(&m);
    REQUIRE(action(m, "buy_call"));
    CHECK(action(m, "buy_call")->text() == QString::fromUtf8("Buy TESTU call…"));
    CHECK(action(m, "buy_put")->text() == QString::fromUtf8("Buy TESTU put…"));
    CHECK(offered());
    p.c.chain.set_provider(nullptr);
    CHECK_FALSE(offered());
}

TEST_CASE("the order ticket with its expiry and strike lists, as a picture", "[.screenshot][ui][trading][option][picker-shot]") {
    // SWA_PICKER_SHOT=<png>
    const QString path = qEnvironmentVariable("SWA_PICKER_SHOT");
    if (path.isEmpty()) return;
    PickUi p;
    p.live_quotes();
    p.buy(true);
    spin(1200);
    CHECK(p.t->grab().save(path));
}
