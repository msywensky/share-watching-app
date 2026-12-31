// SPDX-License-Identifier: Apache-2.0
// Exits for a position already held (docs/add-exits-plan.md X2, decision 0024): a take profit and a stop loss with no entry,
// linked at the broker, and one exit alone (OrderRequest::closes_only). The order service over the demo broker: that the pair can
// only close, each check, the changes and cancels, the write-time quote check on a live account, a broker that takes only one
// of the two, the flags, and a restart in every state. The router's side is in broker_conformance.hpp. Synthetic only.
#include <catch_amalgamated.hpp>

#include "test_support.hpp"
#include "trading_rig.hpp"

#include "restart_equivalence.hpp"
#include "store/db.hpp"
#include "store/stores.hpp"

using namespace swa_test;
using swa::market::BracketRole;
using swa::market::ExitBasis;
using swa::market::OptionBracketMode;
using swa::market::OrderType;
using swa::market::PositionEffect;
using swa::orders::Draft;
using swa::orders::ExitsConfirmation;
using swa::orders::ExitsDraft;
using swa::orders::ExitsSubmitResult;
using swa::orders::OptionExits;
using Catch::Approx;

namespace {

constexpr int kTp = 0, kSl = 1;

bool refused(const QVector<Issue>& list) {
    return std::any_of(list.cbegin(), list.cend(), [](const Issue& i) { return i.level == Issue::Refusal; });
}

QSet<QString> warnings(const QVector<Issue>& list) {
    QSet<QString> acks;
    for (const auto& i : list)
        if (i.level == Issue::Warning) acks.insert(i.code);
    return acks;
}

QString text_of(const QVector<Issue>& list, const QString& code) {
    for (const auto& i : list)
        if (i.code == code) return i.text;
    return {};
}

demo::DemoBroker::Options linked_cancel() {
    demo::DemoBroker::Options o;
    o.exit_cancel_cancels_other = true;  // as IB's OCA group
    return o;
}

// DEMO1 at 10.00 x 10.05 and TESTU's options: a position, and exits on it.
struct ExitsRig {
    TradeRig rig;
    double und{580.00};      // the underlying's price, live from the demo broker (a call's exits watch it)
    Millis und_age{0};
    bool und_live{true};
    QString option_source{"demo"};  // whose quote the option's is

    explicit ExitsRig(demo::DemoBroker::Options o = {}) : rig(o) { quotes(); }

    static Instrument underlying() {
        Instrument in;
        in.id = 7;
        in.code = "TESTU";
        in.kind = InstrumentKind::Etf;
        return in;
    }
    static Instrument call(QChar right = 'C') {
        Instrument in = TradeRig::option(QString("TESTU270319") + right + "00580000");
        in.underlying = 7;
        in.option_root = "TESTU";
        in.expiry = QDate(2027, 3, 19);
        in.strike = 580;
        in.right = right;
        return in;
    }
    void quotes() {
        auto env = rig.make_env();
        const auto own = env.quote;
        env.quote = [this, own](const Instrument& in) -> std::optional<market::MarketQuote> {
            if (in.id != 7 && in.code != "TESTU") {
                auto q = own(in);
                if (q) q->provider = q->quote_provider = option_source;
                return q;
            }
            market::MarketQuote q;
            q.bid = und - 0.02;
            q.ask = und + 0.02;
            q.last = und;
            q.bid_time = q.ask_time = q.last_time = rig.clock - und_age;
            q.stream = und_live;
            q.provider = q.quote_provider = "demo";
            return q;
        };
        rig.svc->set_env(env);
        rig.broker->set_quote_fn([this](const Instrument& in) -> std::optional<std::pair<double, double>> {
            if (in.id == 7 || in.code == "TESTU") return std::pair{und - 0.02, und + 0.02};
            if (!rig.have_quote) return std::nullopt;
            return std::pair{rig.bid, rig.ask};
        });
    }
    void restart() {
        rig.restart();
        quotes();
        REQUIRE(rig.spin_until([this] { return rig.svc->positions_complete("demo"); }));
    }
    void hold(double qty, double avg = 9.00, const Instrument& in = TradeRig::stock()) {
        rig.broker->set_position(in.code, qty, avg, in.is_option() ? 100 : 1, in.is_option());
        rig.wait_position(in.code, qty);
    }
    ExitsDraft draft(double qty = 100, double target = 10.60, double stop = 9.60, const Instrument& in = TradeRig::stock()) {
        ExitsDraft d;
        d.broker = "demo";
        d.account = "DEMO001";
        d.instrument = in;
        rig.broker->resolve(in, [&d](market::BrokerContract c) { d.contract = c; });
        d.quantity = qty;
        d.target_price = target;
        d.stop_price = stop;
        if (in.is_option()) d.exit_basis = ExitBasis::Premium;
        return d;
    }
    // A long call's exits on the underlying: sold at the market when TESTU reaches 590 or 570.
    ExitsDraft watching(double qty = 2, QChar right = 'C') {
        const bool up = right == 'C';
        auto d = draft(qty, kNaN, kNaN, call(right));
        d.exit_basis = ExitBasis::Underlying;
        OptionExits o;
        o.underlying = underlying();
        rig.broker->resolve(o.underlying, [&o](market::BrokerContract c) { o.underlying_ref = c.ref; });
        o.target_level = up ? 590 : 570;
        o.stop_level = up ? 570 : 590;
        d.option = o;
        return d;
    }
    QVector<Issue> issues(const ExitsDraft& d, const QSet<QString>& acks = {}) { return rig.svc->validate_exits(d, acks); }
    ExitsConfirmation confirmed(const ExitsDraft& d) {
        QVector<Issue> list;
        const auto c = rig.svc->confirm_exits(d, warnings(issues(d)), &list);
        INFO(codes(list).toStdString());
        REQUIRE(c);
        return *c;
    }
    ExitsSubmitResult send(const ExitsDraft& d) { return rig.svc->submit_exits(confirmed(d)); }
    // Sent and acknowledged as working.
    ExitsSubmitResult placed(const ExitsDraft& d) {
        const auto r = send(d);
        INFO(r.message.toStdString());
        REQUIRE(r.sent);
        REQUIRE(rig.spin_until([&] { return state(r, kTp) == OrderState::Working && state(r, kSl) == OrderState::Working; }));
        return r;
    }
    const swa::orders::TrackedOrder& leg(const ExitsSubmitResult& r, int k) { return rig.order(r.order_refs[k]); }
    OrderState state(const ExitsSubmitResult& r, int k) { return leg(r, k).state; }
    void fill(const ExitsSubmitResult& r, int k, double qty, double price) { rig.broker->fill(leg(r, k).broker_order_id, qty, price); }
    QVector<Issue> cancel_issues(const QString& ref) {
        Draft d;
        d.kind = market::OrderOp::Cancel;
        d.target_ref = ref;
        return rig.svc->validate(d);
    }
    bool nothing_sent(const ExitsSubmitResult& r, int dispatched_before, size_t orders_before) {
        return !r.sent && rig.broker->dispatched() == dispatched_before && rig.svc->orders().size() == orders_before;
    }
};

}  // namespace

// ================================================================ the shape
TEST_CASE("two exits are a pair only when both say so and fit together", "[trading][exits]") {
    ExitsRig x;
    auto l = x.draft().legs();
    REQUIRE(market::exits_shape_problem(l[0], l[1]).isEmpty());
    auto problem = [&](auto change) {
        auto a = l;
        change(a[0], a[1]);
        return market::exits_shape_problem(a[0], a[1]);
    };
    using R = market::OrderRequest;
    CHECK_FALSE(problem([](R& tp, R&) { tp.exits_only = false; }).isEmpty());
    CHECK_FALSE(problem([](R&, R& sl) { sl.exits_only = false; }).isEmpty());
    CHECK_FALSE(problem([](R& tp, R& sl) { std::swap(tp, sl); }).isEmpty());
    CHECK_FALSE(problem([](R& tp, R&) { tp.side = Side::Buy; }).isEmpty());
    CHECK_FALSE(problem([](R& tp, R&) { tp.quantity = 40; }).isEmpty());
    CHECK_FALSE(problem([](R& tp, R&) { tp.contract.ref = "other"; }).isEmpty());
    CHECK_FALSE(problem([](R& tp, R&) { tp.parent_ref = "an entry"; }).isEmpty());
    CHECK_FALSE(problem([](R& tp, R&) { tp.type = OrderType::Market; }).isEmpty());
    CHECK_FALSE(problem([](R&, R& sl) { sl.type = OrderType::Limit; }).isEmpty());
    CHECK_FALSE(problem([](R& tp, R& sl) { tp.exit_basis = sl.exit_basis = ExitBasis::Premium; }).isEmpty());
    // A broker may lower one order's quantity as the other fills: not asked of a pair at work.
    l[1].quantity = 40;
    CHECK(market::exits_shape_problem(l[0], l[1], false).isEmpty());
    // Nor is one of them ever part of a bracket with an entry.
    auto entry = x.rig.request(TradeRig::stock(), Side::Buy, 100, 9.90);
    entry.bracket_role = BracketRole::Entry;
    CHECK_FALSE(market::bracket_shape_problem(entry, l[0], l[1]).isEmpty());
    // An option's exits sell it, and wait for the two sides of one price.
    auto w = x.watching().legs();
    CHECK(market::exits_shape_problem(w[0], w[1]).isEmpty());
    w[1].trigger->at_or_above = true;
    CHECK_FALSE(market::exits_shape_problem(w[0], w[1]).isEmpty());
    auto p = x.draft(2, 12, 8, ExitsRig::call()).legs();
    CHECK(market::exits_shape_problem(p[0], p[1]).isEmpty());
    p[0].side = p[1].side = Side::Buy;
    CHECK_FALSE(market::exits_shape_problem(p[0], p[1]).isEmpty());
}

TEST_CASE("the mark is in the hash and the journal of a pair's orders, and nowhere else", "[trading][exits][journal]") {
    ExitsRig x;
    const auto l = x.draft().legs();
    const auto j = swa::orders::request_to_json(l[0]);
    CHECK(j["exits_only"].toBool());
    CHECK(swa::orders::request_from_json(j).exits_only);
    auto unmarked = l[0];
    unmarked.exits_only = false;
    CHECK_FALSE(swa::orders::request_to_json(unmarked).contains("exits_only"));
    const auto one = x.draft().single(BracketRole::StopLoss).request;
    CHECK(swa::orders::request_from_json(swa::orders::request_to_json(one)).closes_only);
    CHECK_FALSE(swa::orders::request_to_json(unmarked).contains("closes_only"));
    CHECK_FALSE(swa::orders::request_to_json(l[0]).contains("closes_only"));
    CHECK(swa::orders::payload_hash(market::OrderOp::Place, l[0], {}) != swa::orders::payload_hash(market::OrderOp::Place, unmarked, {}));
}

// ================================================================ placing
TEST_CASE("a held position's exits are confirmed once, sent as a pair, and one's fill ends the other", "[trading][exits]") {
    ExitsRig x;
    x.hold(100);
    const int before = x.rig.broker->dispatched();
    const auto r = x.placed(x.draft());
    CHECK(x.rig.broker->dispatched() == before + 2);
    // The stop loss was written first (the demo numbers orders as they come).
    CHECK(x.leg(r, kSl).broker_order_id.toInt() < x.leg(r, kTp).broker_order_id.toInt());
    const auto &tp = x.leg(r, kTp), &sl = x.leg(r, kSl);
    CHECK(tp.request.type == OrderType::Limit);
    CHECK(tp.request.limit_price == Approx(10.60));
    CHECK(sl.request.type == OrderType::Stop);
    CHECK(sl.request.stop_price == Approx(9.60));
    for (const auto* o : {&tp, &sl}) {
        CHECK(o->request.exits_only);
        CHECK(o->request.bracket_id == r.bracket_id);
        CHECK(o->request.parent_ref.isEmpty());
        CHECK(o->request.effect == PositionEffect::Close);
        CHECK(o->request.side == Side::Sell);
        CHECK_FALSE(x.rig.svc->held(*o));  // at work now: there is no entry to wait for
    }
    CHECK(x.rig.svc->is_exit_pair(r.bracket_id));
    CHECK(x.rig.svc->bracket_problem(r.bracket_id).isEmpty());
    CHECK(x.rig.svc->bracket_flag(r.bracket_id).isEmpty());
    // The two hold the position once.
    CHECK(x.rig.svc->available_to_close("demo", "DEMO001", "DEMO1") == Approx(0));
    CHECK(x.rig.svc->bracket_exits_holding("demo", "DEMO001", "DEMO1") == Approx(100));
    CHECK(x.rig.svc->available_without_exits(r.bracket_id) == Approx(100));
    CHECK(has(x.rig.issues(x.rig.place(TradeRig::stock(), Side::Sell, 1, 11.00)), "close.over", Issue::Refusal));

    SECTION("the target fills: the stop is cancelled and the position is closed") {
        x.rig.bid = 10.60;
        x.rig.ask = 10.65;
        x.rig.broker->tick();
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kTp) == OrderState::Filled && x.state(r, kSl) == OrderState::Cancelled; }));
        x.rig.wait_position("DEMO1", 0);
        CHECK(x.rig.svc->bracket_flag(r.bracket_id).isEmpty());
    }
    SECTION("the stop fills: the target is cancelled") {
        x.rig.bid = 9.55;
        x.rig.ask = 9.60;
        x.rig.broker->tick();
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kSl) == OrderState::Filled && x.state(r, kTp) == OrderState::Cancelled; }));
        x.rig.wait_position("DEMO1", 0);
        CHECK(x.rig.svc->bracket_flag(r.bracket_id).isEmpty());
    }
    SECTION("a partial fill of one leaves the rest to the other, never more than the position") {
        x.fill(r, kTp, 40, 10.60);
        REQUIRE(x.rig.spin_until([&] { return x.leg(r, kTp).filled() == Approx(40) && x.leg(r, kSl).request.quantity == Approx(60); }));
        x.rig.wait_position("DEMO1", 60);
        CHECK(x.rig.svc->bracket_exits_holding("demo", "DEMO001", "DEMO1") == Approx(60));
        CHECK(x.rig.svc->bracket_flag(r.bracket_id).isEmpty());
        x.rig.bid = 9.55;
        x.rig.broker->tick();
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kSl) == OrderState::Filled; }));
        CHECK(x.leg(r, kSl).filled() == Approx(60));
        x.rig.wait_position("DEMO1", 0);
    }
}

TEST_CASE("exits for a short stock buy it back: the stop above the market, the target below", "[trading][exits]") {
    ExitsRig x;
    x.hold(-50, 10.40);
    auto d = x.draft(50, 9.40, 10.60);
    d.side = Side::Buy;
    CHECK_FALSE(refused(x.issues(d)));
    auto wrong = d;
    std::swap(wrong.target_price, wrong.stop_price);
    const auto list = x.issues(wrong);
    CHECK(has(list, "bracket.exits.order", Issue::Refusal));
    CHECK(has(list, "exits.stop.side", Issue::Refusal));
    CHECK(has(list, "exits.target.side", Issue::Refusal));
    const auto r = x.placed(d);
    x.rig.ask = 10.60;
    x.rig.bid = 10.55;
    x.rig.broker->tick();
    REQUIRE(x.rig.spin_until([&] { return x.state(r, kSl) == OrderState::Filled && x.state(r, kTp) == OrderState::Cancelled; }));
    x.rig.wait_position("DEMO1", 0);
}

TEST_CASE("a pair is recorded all or nothing, and one stopped after its intent may have been sent", "[trading][exits][crash]") {
    ExitsRig x;
    x.hold(100);
    const int before = x.rig.broker->dispatched();
    const size_t orders = x.rig.svc->orders().size();
    SECTION("a failed journal commit sends nothing") {
        x.rig.journal->fail_next_commit();
        const auto r = x.send(x.draft());
        CHECK(x.nothing_sent(r, before, orders));
        CHECK(r.bracket_id.isEmpty());
        CHECK(r.message.contains("journal"));
    }
    SECTION("stopped before the dispatch: two Unknown orders, still a pair, holding the position") {
        x.rig.svc->set_crash_hook([](auto p) { return p == swa::orders::OrderService::CrashPoint::AfterIntent; });
        const auto r = x.send(x.draft());
        CHECK_FALSE(r.sent);
        x.restart();
        for (int k : {kTp, kSl}) {
            CHECK(x.state(r, k) == OrderState::Unknown);
            CHECK(x.leg(r, k).maybe_sent);
        }
        CHECK(x.rig.svc->is_exit_pair(r.bracket_id));
        CHECK(x.rig.svc->available_to_close("demo", "DEMO001", "DEMO1") == Approx(0));
        // No second pair while it isn't known whether the first is there.
        CHECK(has(x.issues(x.draft()), "unknown.duplicate", Issue::Refusal));
    }
}

// ================================================================ the checks
TEST_CASE("a pair is refused unless it closes a position the account holds", "[trading][exits][validate]") {
    ExitsRig x;
    SECTION("no position") { CHECK(has(x.issues(x.draft()), "close.only", Issue::Refusal)); }
    SECTION("the other way round: sells on a short position would add to it") {
        x.hold(-100);
        CHECK(has(x.issues(x.draft()), "close.only", Issue::Refusal));
    }
    SECTION("positions not loaded") {
        x.hold(100);
        x.rig.broker->publish_positions_incomplete();
        x.rig.wait_positions_incomplete();
        CHECK(has(x.issues(x.draft()), "close.only", Issue::Refusal));
    }
    SECTION("more than is held") {
        x.hold(100);
        CHECK(has(x.issues(x.draft(101)), "close.over", Issue::Refusal));
        CHECK_FALSE(refused(x.issues(x.draft(100))));
    }
    SECTION("no size limit on a close") {
        x.hold(1000);
        x.rig.svc->set_limits({10, 10, 100, 5});
        const auto list = x.issues(x.draft(1000));
        INFO(codes(list).toStdString());
        CHECK_FALSE(refused(list));
        CHECK(has(list, "close.covered", Issue::Pass));
    }
    SECTION("another closing order holds part of it") {
        x.hold(100);
        const auto sale = x.rig.send(x.rig.place(TradeRig::stock(), Side::Sell, 40, 11.00));
        REQUIRE(sale.sent);
        REQUIRE(x.rig.spin_until([&] { return x.rig.order(sale.order_ref).state == OrderState::Working; }));
        CHECK(has(x.issues(x.draft(61)), "close.over", Issue::Refusal));
        CHECK(has(x.issues(x.draft(60)), "exits.others", Issue::Warning));
        CHECK_FALSE(refused(x.issues(x.draft(60))));
    }
}

TEST_CASE("a second pair takes only what the first leaves, and the same one twice in 5 s asks", "[trading][exits][validate]") {
    ExitsRig x;
    x.hold(100);
    x.placed(x.draft(40));
    CHECK(has(x.issues(x.draft(61)), "close.over", Issue::Refusal));
    const auto again = x.issues(x.draft(40));
    CHECK(has(again, "duplicate", Issue::Warning));
    CHECK(has(again, "exits.others", Issue::Warning));
    CHECK_FALSE(refused(again));
    // Another price is another pair; and 5 s on, no question.
    CHECK_FALSE(has(x.issues(x.draft(40, 10.60, 9.50)), "duplicate", Issue::Warning));
    CHECK_FALSE(has(x.issues(x.draft(40, 10.70, 9.60)), "duplicate", Issue::Warning));
    x.rig.clock += 5001;
    CHECK_FALSE(has(x.issues(x.draft(40)), "duplicate", Issue::Warning));
}

TEST_CASE("a pair's prices are on their own sides of the market now", "[trading][exits][validate]") {
    ExitsRig x;  // bid 10.00, ask 10.05
    x.hold(100);
    CHECK(has(x.issues(x.draft()), "exits.side", Issue::Pass));
    CHECK(has(x.issues(x.draft(100, 10.60, 10.00)), "exits.stop.side", Issue::Refusal));
    CHECK_FALSE(has(x.issues(x.draft(100, 10.60, 9.99)), "exits.stop.side", Issue::Refusal));
    CHECK(has(x.issues(x.draft(100, 10.00, 9.60)), "exits.target.side", Issue::Refusal));
    CHECK_FALSE(has(x.issues(x.draft(100, 10.01, 9.60)), "exits.target.side", Issue::Refusal));
    CHECK(has(x.issues(x.draft(100, 9.50, 9.60)), "bracket.exits.order", Issue::Refusal));
    // A gain can be locked in: a stop above the cost, below the market.
    x.hold(100, 5.00);
    CHECK_FALSE(refused(x.issues(x.draft(100, 10.60, 9.60))));
    // Off the ladder, or missing: named by its exit.
    CHECK(has(x.issues(x.draft(100, 10.605, 9.60)), "take_profit.price.tick", Issue::Refusal));
    CHECK(has(x.issues(x.draft(100, 10.60, kNaN)), "stop_loss.stop", Issue::Refusal));
    // A stop-limit asks about the gap, and its limit is on the stop's far side.
    auto d = x.draft();
    d.stop_type = OrderType::StopLimit;
    d.stop_limit_price = 9.55;
    CHECK(has(x.issues(d), "bracket.stoplimit", Issue::Warning));
    CHECK_FALSE(refused(x.issues(d)));
    d.stop_limit_price = 9.65;
    CHECK(has(x.issues(d), "stop_loss.stoplimit.side", Issue::Refusal));
    // Whole shares, said once for the two.
    const auto part = x.issues(x.draft(1.5));
    CHECK(std::count_if(part.cbegin(), part.cend(), [](const Issue& i) { return i.code.endsWith("quantity.whole"); }) == 1);
    SECTION("no quote on paper is a notice") {
        x.rig.have_quote = false;
        const auto list = x.issues(x.draft());
        CHECK(has(list, "stop.quote", Issue::Notice));
        CHECK_FALSE(refused(list));
    }
}

TEST_CASE("a broker's least distance between the stop, the target and the market", "[trading][exits][validate]") {
    demo::DemoBroker::Options o;
    o.min_oco_stop_distance = 0.10;
    ExitsRig x(o);
    x.hold(100);
    CHECK_FALSE(refused(x.issues(x.draft(100, 10.60, 9.90))));
    CHECK(has(x.issues(x.draft(100, 10.60, 9.91)), "exits.stop.distance", Issue::Refusal));
}

TEST_CASE("what a broker can't link is refused, with the reason", "[trading][exits][validate]") {
    demo::DemoBroker::Options o;
    SECTION("no pairs at all") {
        o.exit_pairs = false;
        ExitsRig x(o);
        x.hold(100);
        CHECK(has(x.issues(x.draft()), "exits.unsupported", Issue::Refusal));
        // One exit alone is an ordinary order.
        CHECK_FALSE(refused(x.rig.issues(x.draft().single(BracketRole::StopLoss))));
    }
    SECTION("option exits only in the ways it says") {
        o.premium_option_brackets = false;
        ExitsRig x(o);
        x.hold(2, 9.00, ExitsRig::call());
        CHECK(has(x.issues(x.draft(2, 12, 8, ExitsRig::call())), "exits.unsupported", Issue::Refusal));
        CHECK(has(x.issues(x.watching()), "exits.unsupported", Issue::Refusal));
    }
    SECTION("option-price exits on paper only") {
        o.premium_paper_only = true;
        ExitsRig x(o);
        x.hold(2, 9.00, ExitsRig::call());
        CHECK_FALSE(refused(x.issues(x.draft(2, 12, 8, ExitsRig::call()))));
        x.rig.go_live();
        CHECK(has(x.issues(x.draft(2, 12, 8, ExitsRig::call())), "exits.paper", Issue::Refusal));
    }
    SECTION("trading off for the account: only that is said") {
        ExitsRig x(o);
        x.hold(100);
        x.rig.svc->set_account_enabled("demo", "DEMO001", false);
        const auto list = x.issues(x.draft());
        REQUIRE(list.size() == 1);
        CHECK(list[0].code == "account.off");
    }
}

TEST_CASE("a filled bracket's exits count once against the shares short calls need", "[trading][exits][bracket][validate][option]") {
    ExitsRig x;
    x.hold(200);
    x.hold(-1, 1.00, TradeRig::option("DEMO1270319C00015000"));
    swa::orders::BracketDraft b;
    b.entry = x.rig.request(TradeRig::stock(), Side::Buy, 100, 10.10);
    b.target_price = 10.60;
    b.stop_price = 9.60;
    const auto c = x.rig.svc->confirm_bracket(b, warnings(x.rig.svc->validate_bracket(b, {})));
    REQUIRE(c);
    const auto r = x.rig.svc->submit_bracket(*c);
    REQUIRE(r.sent);
    x.rig.broker->tick();
    REQUIRE(x.rig.spin_until([&] { return x.rig.order(r.order_refs[0]).state == OrderState::Filled; }));
    x.rig.wait_position("DEMO1", 300);
    // 300 held, 100 in the exits, 100 for the call: 100 more can go. Counted twice, that would warn.
    CHECK_FALSE(has(x.rig.issues(x.rig.place(TradeRig::stock(), Side::Sell, 100, 11.00)), "cover.stock", Issue::Warning));
    x.hold(250);
    CHECK(has(x.rig.issues(x.rig.place(TradeRig::stock(), Side::Sell, 100, 11.00)), "cover.stock", Issue::Warning));
}

TEST_CASE("a pair, or a bracket's exits, count once against the shares short calls need", "[trading][exits][validate][option]") {
    ExitsRig x;
    x.hold(200);
    x.hold(-1, 1.00, TradeRig::option("DEMO1270319C00015000"));
    x.placed(x.draft(100));
    // 200 held, 100 for the call: the pair's 100 leaves it covered. Counted twice, even one more share warned... and the
    // last hundred, sold too, does leave the call uncovered.
    CHECK_FALSE(has(x.issues(x.draft(100, 10.70, 9.50)), "close.over", Issue::Refusal));
    CHECK(has(x.issues(x.draft(100, 10.70, 9.50)), "cover.stock", Issue::Warning));
    x.hold(300);
    CHECK_FALSE(has(x.issues(x.draft(100, 10.70, 9.50)), "cover.stock", Issue::Warning));
    CHECK_FALSE(has(x.rig.issues(x.rig.place(TradeRig::stock(), Side::Sell, 100, 11.00)), "cover.stock", Issue::Warning));
}

// ================================================================ between the confirmation and the write
TEST_CASE("nothing is sent when the position went away after the confirmation", "[trading][exits]") {
    ExitsRig x;
    x.hold(100);
    const auto c = x.confirmed(x.draft());
    const int before = x.rig.broker->dispatched();
    const size_t orders = x.rig.svc->orders().size();
    SECTION("closed") {
        x.hold(0);
        const auto r = x.rig.svc->submit_exits(c);
        CHECK(has(r.issues, "close.only", Issue::Refusal));
        CHECK(x.nothing_sent(r, before, orders));
    }
    SECTION("turned round") {
        x.hold(-100);
        CHECK(x.nothing_sent(x.rig.svc->submit_exits(c), before, orders));
    }
    SECTION("smaller than the pair") {
        x.hold(60);
        const auto r = x.rig.svc->submit_exits(c);
        CHECK(has(r.issues, "close.over", Issue::Refusal));
        CHECK(x.nothing_sent(r, before, orders));
    }
    SECTION("the confirmation expired, or isn't the one confirmed") {
        auto other = c;
        other.draft.stop_price = 9.50;
        CHECK(x.nothing_sent(x.rig.svc->submit_exits(other), before, orders));
        x.rig.clock += 30001;
        CHECK(x.nothing_sent(x.rig.svc->submit_exits(c), before, orders));
    }
    SECTION("another connection") {
        x.rig.broker->reconnect();
        x.rig.wait_reconnected();
        CHECK(x.nothing_sent(x.rig.svc->submit_exits(c), before, orders));
    }
}

TEST_CASE("a position that changes while the pair waits at the router: neither is written", "[trading][exits]") {
    ExitsRig x;
    x.hold(100);
    const int before = x.rig.broker->dispatched();
    demo::DemoBroker::Faults f;
    f.delay_dispatch_ms = 150;
    x.rig.broker->set_faults(f);
    const auto r = x.send(x.draft());
    CHECK(r.sent);  // handed over
    x.hold(0);
    REQUIRE(x.rig.spin_until([&] { return x.state(r, kTp) == OrderState::Rejected && x.state(r, kSl) == OrderState::Rejected; }));
    CHECK(x.rig.broker->dispatched() == before);
}

TEST_CASE("live exits need a fresh quote at the check and still at the write", "[trading][exits]") {
    ExitsRig x;
    x.hold(100);
    x.rig.go_live();
    auto d = x.draft();
    const bool limit = GENERATE(false, true);
    if (limit) {
        d.stop_type = OrderType::StopLimit;
        d.stop_limit_price = 9.50;
    }
    CAPTURE(limit);
    SECTION("no quote, a stale, a delayed or a snapshot one: refused") {
        CHECK_FALSE(refused(x.issues(d)));
        x.rig.quote_age = 60000;
        CHECK(has(x.issues(d), "stop.quote", Issue::Refusal));
        x.rig.quote_age = 0;
        x.rig.delayed = true;
        CHECK(has(x.issues(d), "stop.quote", Issue::Refusal));
        x.rig.delayed = false;
        x.rig.stream = false;
        CHECK(has(x.issues(d), "stop.quote", Issue::Refusal));
        x.rig.stream = true;
        x.rig.have_quote = false;
        CHECK(has(x.issues(d), "stop.quote", Issue::Refusal));
    }
    demo::DemoBroker::Faults slow;
    slow.delay_dispatch_ms = 150;
    SECTION("the quote goes stale before the write: neither is written") {
        const int before = x.rig.broker->dispatched();
        x.rig.broker->set_faults(slow);
        const auto r = x.send(d);
        x.rig.clock += 60000;
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kTp) == OrderState::Rejected && x.state(r, kSl) == OrderState::Rejected; }));
        CHECK(x.rig.broker->dispatched() == before);
        CHECK(x.leg(r, kSl).message.contains("stale"));
    }
    SECTION("so does a changed stop's; a changed target needs none") {
        const auto r = x.placed(d);
        const int before = x.rig.broker->dispatched();
        x.rig.broker->set_faults(slow);
        const auto a = x.rig.svc->amend_draft(r.order_refs[kSl], 100, limit ? 9.50 : kNaN, 9.70);
        REQUIRE(a);
        REQUIRE(x.rig.submit(*a).sent);
        x.rig.clock += 60000;  // before the event loop runs, so before the router writes
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kSl) == OrderState::Working; }));
        CHECK(x.rig.broker->dispatched() == before);
        CHECK(x.leg(r, kSl).request.stop_price == Approx(9.60));
        const auto t = x.rig.svc->amend_draft(r.order_refs[kTp], 100, 10.80);
        REQUIRE(t);
        REQUIRE(x.rig.send(*t).sent);
        x.rig.clock += 60000;
        REQUIRE(x.rig.spin_until([&] { return x.leg(r, kTp).request.limit_price == Approx(10.80); }));
        CHECK(x.rig.broker->dispatched() == before + 1);
    }
}

// ================================================================ changing one
TEST_CASE("each exit of a pair can be moved, also after the other has filled in part", "[trading][exits]") {
    ExitsRig x;
    x.hold(100);
    const auto r = x.placed(x.draft());
    const bool part = GENERATE(false, true);
    CAPTURE(part);
    if (part) {
        x.fill(r, kTp, 40, 10.60);
        REQUIRE(x.rig.spin_until([&] { return x.leg(r, kSl).request.quantity == Approx(60); }));
        x.rig.wait_position("DEMO1", 60);
    }
    auto move = [&](int k, double price) {
        const auto& o = x.leg(r, k);
        return *x.rig.svc->amend_draft(r.order_refs[k], o.request.quantity, k == kTp ? price : kNaN, k == kSl ? price : kNaN);
    };
    auto works = [&](int k, double price) {
        const auto d = move(k, price);
        INFO(codes(x.rig.issues(d)).toStdString());
        REQUIRE(x.rig.send(d).sent);
        REQUIRE(x.rig.spin_until([&] {
            const auto& o = x.leg(r, k);
            return !o.pending_amend && (k == kTp ? o.request.limit_price : o.request.stop_price) == Approx(price);
        }));
        CHECK(x.leg(r, k).request.exits_only);
    };
    works(kSl, 9.80);
    works(kTp, 10.40);
    CHECK(has(x.rig.issues(move(kSl, 10.00)), "stop.side", Issue::Refusal));
    CHECK(has(x.rig.issues(move(kTp, 9.90)), "exits.target.side", Issue::Refusal));
    CHECK(has(x.rig.issues(move(kSl, 10.45)), "bracket.exits.order", Issue::Refusal));
    // Never its quantity, its mark, or once the position is gone.
    auto more = move(kSl, 9.70);
    more.request.quantity += 1;
    CHECK(has(x.rig.issues(more), "bracket.quantity", Issue::Refusal));
    auto unmarked = move(kSl, 9.70);
    unmarked.request.exits_only = false;
    CHECK(has(x.rig.issues(unmarked), "amend.exits_only", Issue::Refusal));
    CHECK_FALSE(refused(x.rig.issues(move(kSl, 9.70))));
    x.hold(0);
    CHECK(has(x.rig.issues(move(kSl, 9.70)), "close.only", Issue::Refusal));
}

TEST_CASE("an exit isn't sent again at its full size when the other has just filled in part", "[trading][exits]") {
    // The fill is here, and the broker's report that it lowered the other exit isn't: the app still shows 100.
    ExitsRig x;
    x.hold(100);
    const auto r = x.placed(x.draft());
    const auto move = [&](int k) {
        return *x.rig.svc->amend_draft(r.order_refs[k], x.leg(r, k).request.quantity, k == kTp ? 10.70 : kNaN, k == kSl ? 9.70 : kNaN);
    };
    REQUIRE_FALSE(refused(x.rig.issues(move(kSl))));
    auto e = exec_for("part-1", x.leg(r, kTp).broker_order_id, {}, 40);
    e.side = Side::Sell;
    e.order_ref = r.order_refs[kTp];
    e.received = x.rig.svc->positions_as_of("demo") + 1;
    x.rig.hub.publish(market::ExecutionsTopic{"demo"}, e);
    REQUIRE(x.rig.spin_until([&] { return x.leg(r, kTp).filled() == Approx(40); }));
    REQUIRE(x.leg(r, kSl).request.quantity == Approx(100));
    CHECK(has(x.rig.issues(move(kSl)), "close.over", Issue::Refusal));
    CHECK_FALSE(x.rig.send(move(kSl)).sent);
    CHECK_FALSE(refused(x.rig.issues(move(kTp))));  // 60 left of its own 100: that is what is held
    CHECK(x.rig.svc->cancel(r.order_refs[kSl]).sent);
}

TEST_CASE("an exit for more than is held now can be cancelled, not changed", "[trading][exits]") {
    ExitsRig x;
    x.hold(100);
    const auto r = x.placed(x.draft());
    x.hold(40);
    CHECK(has(x.rig.issues(*x.rig.svc->amend_draft(r.order_refs[kSl], 100, kNaN, 9.70)), "close.over", Issue::Refusal));
    CHECK_FALSE(refused(x.cancel_issues(r.order_refs[kSl])));
}

TEST_CASE("an exit isn't changed while the other is in doubt, or where the broker allows no change", "[trading][exits]") {
    SECTION("the other's change isn't confirmed") {
        ExitsRig x;
        x.hold(100);
        const auto r = x.placed(x.draft());
        demo::DemoBroker::Faults f;
        f.drop_acks = true;
        x.rig.broker->set_faults(f);
        REQUIRE(x.rig.send(*x.rig.svc->amend_draft(r.order_refs[kTp], 100, 10.80)).sent);
        CHECK(has(x.rig.issues(*x.rig.svc->amend_draft(r.order_refs[kSl], 100, kNaN, 9.70)), "bracket.amend.pending", Issue::Refusal));
    }
    SECTION("the other was never confirmed") {
        ExitsRig x;
        x.hold(100);
        demo::DemoBroker::Faults f;
        f.bracket_refuse_leg = 1;
        x.rig.broker->set_faults(f);
        const auto r = x.send(x.draft());
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kSl) == OrderState::Working; }));
        CHECK(has(x.rig.issues(*x.rig.svc->amend_draft(r.order_refs[kSl], 100, kNaN, 9.70)), "bracket.incomplete", Issue::Refusal));
    }
    SECTION("a broker that replaces") {
        demo::DemoBroker::Options o;
        o.replace_mode = true;
        ExitsRig x(o);
        x.hold(100);
        const auto r = x.placed(x.draft());
        CHECK(has(x.rig.issues(*x.rig.svc->amend_draft(r.order_refs[kSl], 100, kNaN, 9.70)), "bracket.modify", Issue::Refusal));
    }
}

// ================================================================ cancelling one
TEST_CASE("cancelling an exit of a pair says what the position keeps", "[trading][exits]") {
    const auto ask = [](ExitsRig& x, const ExitsSubmitResult& r, int k) {
        const auto list = x.cancel_issues(r.order_refs[k]);
        CHECK_FALSE(refused(list));
        CHECK_FALSE(has(list, "bracket.cancel_all", Issue::Notice));
        return text_of(list, "bracket.exit_alone");
    };
    SECTION("a broker that ends only the one") {
        ExitsRig x;
        x.hold(100);
        const auto r = x.placed(x.draft());
        CHECK(ask(x, r, kSl).contains("have no stop"));
        CHECK(ask(x, r, kTp).contains("have no target"));
        REQUIRE(x.rig.svc->cancel(r.order_refs[kSl]).sent);
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kSl) == OrderState::Cancelled; }));
        CHECK(x.state(r, kTp) == OrderState::Working);
        // The app asked first, so its flag doesn't repeat it, after a restart neither.
        CHECK(x.rig.svc->bracket_flag(r.bracket_id).isEmpty());
        x.restart();
        CHECK(x.rig.svc->bracket_flag(r.bracket_id).isEmpty());
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kTp) == OrderState::Working; }));
        CHECK(ask(x, r, kTp).contains("no exit"));
    }
    SECTION("a broker that ends both, by its OCA group or its order class: the same question, and never the entry's") {
        demo::DemoBroker::Options replacing;
        replacing.replace_mode = true;  // reports cancel_cancels_bracket
        const bool ib = GENERATE(true, false);
        ExitsRig x(ib ? linked_cancel() : replacing);
        x.hold(100);
        const auto r = x.placed(x.draft());
        for (int k : {kTp, kSl}) {
            const auto text = ask(x, r, k);
            CHECK(text.contains("no exit"));
            CHECK(text.contains("Cancel both exits?"));
            CHECK(text.contains("100 shares"));
            CHECK_FALSE(text.contains("entry"));
        }
        // Part of a position: what is covered, out of what is held.
        x.hold(250);
        CHECK(ask(x, r, kSl).contains("100 shares of the 250 held"));
        if (!ib) return;
        REQUIRE(x.rig.svc->cancel(r.order_refs[kTp]).sent);
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kTp) == OrderState::Cancelled && x.state(r, kSl) == OrderState::Cancelled; }));
        CHECK(x.rig.svc->bracket_flag(r.bracket_id).isEmpty());
        CHECK(x.rig.svc->available_to_close("demo", "DEMO001", "DEMO1") == Approx(250));
    }
}

// ================================================================ only one of the two
TEST_CASE("a broker that takes only one of the two: the stop is the one that stays", "[trading][exits]") {
    ExitsRig x;
    x.hold(100);
    demo::DemoBroker::Faults f;
    SECTION("the target refused: the stop works alone, and that is said") {
        f.bracket_refuse_leg = 1;
        x.rig.broker->set_faults(f);
        const auto r = x.send(x.draft());
        CHECK_FALSE(r.sent);
        CHECK(r.stop_alone);
        CHECK(r.message.contains("Only the stop loss was sent"));
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kSl) == OrderState::Working; }));
        CHECK(x.state(r, kTp) == OrderState::Rejected);
        CHECK(x.rig.svc->bracket_flag(r.bracket_id) == "Take profit refused: 100 have no target");
        spin(100);
        CHECK(x.state(r, kSl) == OrderState::Working);  // the app cancels nothing
        x.restart();
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kSl) == OrderState::Working; }));
        CHECK(x.rig.svc->bracket_flag(r.bracket_id) == "Take profit refused: 100 have no target");
    }
    SECTION("the stop refused at the write: the target isn't sent either") {
        f.bracket_refuse_leg = 2;
        x.rig.broker->set_faults(f);
        const int before = x.rig.broker->dispatched();
        const auto r = x.send(x.draft());
        CHECK_FALSE(r.sent);
        CHECK_FALSE(r.stop_alone);
        CHECK(x.rig.broker->dispatched() == before);
        CHECK(x.state(r, kTp) == OrderState::Rejected);
        CHECK(x.state(r, kSl) == OrderState::Rejected);
        CHECK(x.rig.svc->bracket_flag(r.bracket_id).isEmpty());  // both ended: nothing to flag
        CHECK(x.rig.svc->available_to_close("demo", "DEMO001", "DEMO1") == Approx(100));
    }
    SECTION("the broker rejects the stop after taking both: flagged, and nothing cancelled") {
        f.reject_exit = 2;
        x.rig.broker->set_faults(f);
        const auto r = x.send(x.draft());
        CHECK(r.sent);
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kSl) == OrderState::Rejected && x.state(r, kTp) == OrderState::Working; }));
        CHECK(x.rig.svc->bracket_flag(r.bracket_id) == "Stop loss refused: 100 have no stop");
        spin(100);
        CHECK(x.state(r, kTp) == OrderState::Working);
    }
    SECTION("no answer for one: Unknown, never taken for not sent") {
        f.bracket_short_results = true;
        f.drop_acks = true;
        x.rig.broker->set_faults(f);
        const auto r = x.send(x.draft());
        CHECK_FALSE(r.sent);
        CHECK_FALSE(r.stop_alone);
        CHECK(x.state(r, kSl) == OrderState::Unknown);
        CHECK(r.message.contains("didn't answer for both"));
        CHECK(x.rig.svc->available_to_close("demo", "DEMO001", "DEMO1") == Approx(0));
        // The owner says the stop isn't there: the target then works with no stop, and that is flagged.
        x.rig.svc->mark_resolved(r.order_refs[kSl]);
        CHECK(x.rig.svc->bracket_flag(r.bracket_id) == "Stop loss marked resolved: 100 have no stop");
    }
    SECTION("the target refused and no answer for the stop: never told that nothing was sent") {
        f.bracket_short_results = true;
        f.bracket_refuse_leg = 1;
        f.drop_acks = true;
        x.rig.broker->set_faults(f);
        const auto r = x.send(x.draft());
        CHECK_FALSE(r.sent);
        CHECK_FALSE(r.stop_alone);
        CHECK(r.message.contains("didn't answer for both"));
        CHECK(x.state(r, kSl) == OrderState::Unknown);
    }
}

TEST_CASE("the app stopping after the pair was written: a restart finds both, and a fill it missed", "[trading][exits][crash]") {
    ExitsRig x;
    x.hold(100);
    demo::DemoBroker::Faults f;
    f.drop_acks = true;
    x.rig.broker->set_faults(f);
    x.rig.svc->set_crash_hook([](auto p) { return p == swa::orders::OrderService::CrashPoint::AfterTransmit; });
    const auto r = x.send(x.draft());
    const bool filled = GENERATE(false, true);
    CAPTURE(filled);
    if (filled) {
        x.rig.svc.reset();  // stopped: what the broker does next isn't heard
        x.rig.bid = 9.55;
        x.rig.ask = 9.60;
        x.rig.broker->tick();
        spin(50);
    }
    x.rig.broker->set_faults({});
    x.restart();
    CHECK(x.rig.svc->is_exit_pair(r.bracket_id));
    if (filled) {
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kSl) == OrderState::Filled && x.state(r, kTp) == OrderState::Cancelled; }));
        CHECK(x.leg(r, kSl).filled() == Approx(100));
        x.rig.wait_position("DEMO1", 0);
    } else {
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kTp) == OrderState::Working && x.state(r, kSl) == OrderState::Working; }));
        CHECK(x.rig.svc->available_to_close("demo", "DEMO001", "DEMO1") == Approx(0));
    }
    CHECK(x.rig.svc->bracket_flag(r.bracket_id).isEmpty());
}

TEST_CASE("a cancel that came to nothing doesn't keep the flag quiet later", "[trading][exits][restart]") {
    const bool again = GENERATE(false, true);  // the app restarted between the cancel and what ends the order
    CAPTURE(again);
    ExitsRig x;
    x.hold(100);
    const auto r = x.placed(x.draft());
    demo::DemoBroker::Faults f;
    SECTION("refused before it was sent") {
        f.refuse_dispatch = true;
        x.rig.broker->set_faults(f);
        CHECK_FALSE(x.rig.svc->cancel(r.order_refs[kSl]).sent);
    }
    SECTION("refused by the broker") {
        f.hold_dispatch = true;
        x.rig.broker->set_faults(f);
        x.rig.svc->cancel(r.order_refs[kSl]);
        auto u = update_for(x.rig, r.order_refs[kSl], OrderState::Unknown, "error");
        u.warning_only = true;
        u.change_refused = true;
        u.refused = market::OrderUpdate::Refused::Cancel;
        u.message = "can't be cancelled now";
        publish(x.rig, u);
    }
    SECTION("the app stopped before it was sent") {
        x.rig.svc->set_crash_hook([](auto p) { return p == swa::orders::OrderService::CrashPoint::AfterIntent; });
        x.rig.svc->cancel(r.order_refs[kSl]);
        x.restart();
    }
    x.rig.broker->set_faults({});
    REQUIRE(x.rig.spin_until([&] { return x.state(r, kSl) == OrderState::Working; }));
    if (again) {
        x.restart();
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kSl) == OrderState::Working; }));
    }
    x.rig.broker->cancel_outside(x.leg(r, kSl).broker_order_id);
    REQUIRE(x.rig.spin_until([&] { return x.state(r, kSl) == OrderState::Cancelled; }));
    CHECK(x.rig.svc->bracket_flag(r.bracket_id) == "Stop loss cancelled: 100 have no stop");
    x.restart();
    REQUIRE(x.rig.spin_until([&] { return x.state(r, kTp) == OrderState::Working; }));
    CHECK(x.rig.svc->bracket_flag(r.bracket_id) == "Stop loss cancelled: 100 have no stop");
}

TEST_CASE("a pair's flags: an exit cancelled elsewhere, and a position smaller than its exits", "[trading][exits]") {
    ExitsRig x;
    x.hold(100);
    const auto r = x.placed(x.draft());
    SECTION("cancelled outside the app") {
        x.rig.broker->cancel_outside(x.leg(r, kSl).broker_order_id);
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kSl) == OrderState::Cancelled; }));
        CHECK(x.rig.svc->bracket_flag(r.bracket_id) == "Stop loss cancelled: 100 have no stop");
        CHECK(x.state(r, kTp) == OrderState::Working);
    }
    SECTION("the position shrank, or went, elsewhere") {
        x.hold(40);
        CHECK(x.rig.svc->bracket_flag(r.bracket_id) == "Position 40, exits for 100");
        x.hold(0);
        CHECK(x.rig.svc->bracket_flag(r.bracket_id) == "Position 0, exits for 100");
        spin(100);
        CHECK(x.state(r, kTp) == OrderState::Working);  // the app cancels nothing
        // The demo's exits never open the other side.
        x.rig.bid = 9.00;
        x.rig.broker->tick();
        spin(50);
        CHECK(x.leg(r, kSl).filled() == 0);
    }
}

// ================================================================ options
TEST_CASE("a held option's exits on its own price", "[trading][exits][option]") {
    ExitsRig x;
    const auto call = ExitsRig::call();
    x.hold(3, 9.00, call);
    const auto d = x.draft(2, 12.00, 8.00, call);
    CHECK(has(x.issues(d), "bracket.option.stop_quote", Issue::Warning));
    const auto r = x.placed(d);
    CHECK(x.leg(r, kSl).request.exit_basis == ExitBasis::Premium);
    CHECK(x.rig.svc->available_to_close("demo", "DEMO001", call.code) == Approx(1));
    SECTION("one's fill ends the other") {
        x.rig.bid = 7.95;
        x.rig.broker->tick();
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kSl) == OrderState::Filled && x.state(r, kTp) == OrderState::Cancelled; }));
        x.rig.wait_position(call.code, 1);
    }
    SECTION("live: the option's quote must be this broker's own, for a new pair and a changed stop") {
        x.rig.go_live();
        const auto one = x.draft(1, 12.00, 8.00, call);
        const auto move = x.rig.svc->amend_draft(r.order_refs[kSl], 2, kNaN, 8.50);
        REQUIRE(move);
        CHECK_FALSE(refused(x.issues(one)));
        CHECK_FALSE(refused(x.rig.issues(*move)));
        x.option_source = "elsewhere";
        CHECK(has(x.issues(one), "exits.option.quote", Issue::Refusal));
        CHECK(has(x.rig.issues(*move), "exits.option.quote", Issue::Refusal));
    }
}

TEST_CASE("an open buy of the same option asks, where the broker refuses both sides", "[trading][exits][option]") {
    demo::DemoBroker::Options o;
    o.option_one_side = true;
    ExitsRig x(o);
    const auto call = ExitsRig::call();
    x.hold(2, 9.00, call);
    const auto d = x.draft(2, 12.00, 8.00, call);
    CHECK_FALSE(has(x.issues(d), "option.one_side", Issue::Warning));
    REQUIRE(x.rig.send(x.rig.place(call, Side::Buy, 1, 9.00)).sent);
    CHECK(has(x.issues(d), "option.one_side", Issue::Warning));
    CHECK_FALSE(refused(x.issues(d)));
}

TEST_CASE("a held option's exits on the underlying's price", "[trading][exits][option]") {
    demo::DemoBroker::Options o;
    o.conditional_exits = true;
    ExitsRig x(o);
    const QChar right = GENERATE(QChar('C'), QChar('P'));
    const bool up = right == 'C';
    const auto option = ExitsRig::call(right);
    x.hold(2, 9.00, option);
    const auto d = x.watching(2, right);
    {
        const auto list = x.issues(d);
        INFO(codes(list).toStdString());
        CHECK_FALSE(refused(list));
        CHECK(has(list, "exits.side", Issue::Pass));
    }
    SECTION("each level is on its side of the underlying, live from this broker, in order and on its grid") {
        auto bad = d;
        bad.option->target_level = up ? 579 : 581;
        CHECK(has(x.issues(bad), "take_profit.trigger.side", Issue::Refusal));
        bad = d;
        bad.option->stop_level = up ? 581 : 579;
        CHECK(has(x.issues(bad), "stop_loss.trigger.side", Issue::Refusal));
        bad = d;
        std::swap(bad.option->target_level, bad.option->stop_level);
        CHECK(has(x.issues(bad), "bracket.exits.order", Issue::Refusal));
        bad = d;
        bad.option->target_level = 590.123;
        CHECK(has(x.issues(bad), "take_profit.trigger.tick", Issue::Refusal));
        bad = d;
        bad.option->underlying.id = 99;
        CHECK(has(x.issues(bad), "bracket.option.underlying", Issue::Refusal));
        x.und_live = false;
        CHECK(has(x.issues(d), "exits.data", Issue::Refusal));
    }
    SECTION("the basis and the exits given must agree") {
        auto bad = d;
        bad.exit_basis = ExitBasis::Premium;
        CHECK(has(x.issues(bad), "exits.basis", Issue::Refusal));
        bad = d;
        bad.option.reset();
        CHECK(has(x.issues(bad), "exits.basis", Issue::Refusal));
    }
    SECTION("the underlying at a level sells the option, and ends the other") {
        const auto r = x.placed(d);
        const auto t = x.rig.svc->amend_draft(r.order_refs[kSl], 2, kNaN, kNaN, up ? 575 : 585);
        REQUIRE(t);
        INFO(codes(x.rig.issues(*t)).toStdString());
        REQUIRE(x.rig.send(*t).sent);
        REQUIRE(x.rig.spin_until([&] { return x.leg(r, kSl).request.trigger->price == Approx(up ? 575 : 585); }));
        x.und = up ? 574.90 : 585.10;
        x.rig.broker->tick();
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kSl) == OrderState::Filled && x.state(r, kTp) == OrderState::Cancelled; }));
        x.rig.wait_position(option.code, 0);
    }
    SECTION("live: the underlying's quote goes stale before the write, and nothing is written") {
        x.rig.go_live();
        demo::DemoBroker::Faults slow;
        slow.delay_dispatch_ms = 150;
        x.rig.broker->set_faults(slow);
        const int before = x.rig.broker->dispatched();
        const auto r = x.send(d);
        x.rig.clock += 60000;
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kTp) == OrderState::Rejected && x.state(r, kSl) == OrderState::Rejected; }));
        CHECK(x.rig.broker->dispatched() == before);
    }
}

// ================================================================ one exit alone
TEST_CASE("one exit alone may only close: a stock's isn't sent once its position is gone", "[trading][exits]") {
    ExitsRig x;
    x.hold(100);
    const auto role = GENERATE(BracketRole::TakeProfit, BracketRole::StopLoss);
    const auto d = x.draft().single(role);
    CHECK(d.request.closes_only);
    CHECK(d.request.bracket_role == BracketRole::None);
    CHECK_FALSE(d.request.exits_only);
    const auto c = x.rig.svc->confirm(d, {});
    REQUIRE(c);
    CHECK(c->draft.request.effect == PositionEffect::Close);
    const int before = x.rig.broker->dispatched();
    SECTION("sent while the position is there") {
        const auto r = x.rig.svc->submit(*c);
        REQUIRE(r.sent);
        REQUIRE(x.rig.spin_until([&] { return x.rig.order(r.order_ref).state == OrderState::Working; }));
        CHECK(x.rig.order(r.order_ref).request.bracket_id.isEmpty());
    }
    SECTION("at work, after a restart too: never changed into an order that opens") {
        const auto r = x.rig.svc->submit(*c);
        REQUIRE(r.sent);
        REQUIRE(x.rig.spin_until([&] { return x.rig.order(r.order_ref).state == OrderState::Working; }));
        if (GENERATE(false, true)) {
            x.restart();
            REQUIRE(x.rig.spin_until([&] { return x.rig.order(r.order_ref).state == OrderState::Working; }));
        }
        const bool stop = role == BracketRole::StopLoss;
        const auto move = [&](double qty) { return *x.rig.svc->amend_draft(r.order_ref, qty, stop ? kNaN : 10.70, stop ? 9.70 : kNaN); };
        CHECK_FALSE(refused(x.rig.issues(move(100))));
        CHECK(has(x.rig.issues(move(200)), "close.over", Issue::Refusal));
        auto unmarked = move(100);
        unmarked.request.closes_only = false;
        CHECK(has(x.rig.issues(unmarked), "amend.closes_only", Issue::Refusal));
        x.hold(0);
        CHECK(has(x.rig.issues(move(100)), "close.only", Issue::Refusal));
        CHECK_FALSE(x.rig.send(move(100)).sent);
    }
    SECTION("closed, turned round, smaller, or not loaded: nothing is sent") {
        const auto how = GENERATE(0, 1, 2, 3);
        if (how == 0) x.hold(0);
        if (how == 1) x.hold(-100);
        if (how == 2) x.hold(60);
        if (how == 3) {
            x.rig.broker->publish_positions_incomplete();
            x.rig.wait_positions_incomplete();
        }
        const auto r = x.rig.svc->submit(*c);
        CHECK_FALSE(r.sent);
        CHECK(has(r.issues, how == 2 ? "close.over" : "close.only", Issue::Refusal));
        CHECK(x.rig.broker->dispatched() == before);
    }
}

TEST_CASE("one exit alone: a target already reached is refused, a stop as any stop is", "[trading][exits][validate]") {
    ExitsRig x;
    x.hold(100);
    CHECK(has(x.rig.issues(x.draft(100, 9.90, 9.60).single(BracketRole::TakeProfit)), "exits.target.side", Issue::Refusal));
    CHECK(has(x.rig.issues(x.draft(100, 10.60, 10.10).single(BracketRole::StopLoss)), "stop.side", Issue::Refusal));
    // An ordinary limit through the market stays the ticket's own business.
    CHECK_FALSE(has(x.rig.issues(x.rig.place(TradeRig::stock(), Side::Sell, 100, 9.90)), "exits.target.side", Issue::Refusal));
}

TEST_CASE("one option exit may wait for the underlying, but only as a close", "[trading][exits][option]") {
    demo::DemoBroker::Options o;
    o.conditional_exits = true;
    ExitsRig x(o);
    const auto call = ExitsRig::call();
    x.hold(2, 9.00, call);
    const auto d = x.watching().single(BracketRole::StopLoss);
    REQUIRE(d.request.trigger);
    CHECK_FALSE(refused(x.rig.issues(d)));
    SECTION("not without saying it only closes, not to buy, not on a stock") {
        auto plain = d;
        plain.request.closes_only = false;
        CHECK(has(x.rig.issues(plain), "trigger.where", Issue::Refusal));
        auto buy = d;
        buy.request.side = Side::Buy;
        CHECK(has(x.rig.issues(buy), "trigger.where", Issue::Refusal));
        auto stock = d;
        stock.request.instrument = TradeRig::stock();
        CHECK(has(x.rig.issues(stock), "trigger.where", Issue::Refusal));
    }
    SECTION("its level gets the pair's checks") {
        auto bad = d;
        bad.request.trigger->price = 581;
        CHECK(has(x.rig.issues(bad), "trigger.side", Issue::Refusal));
        bad.request.trigger->price = 570.123;
        CHECK(has(x.rig.issues(bad), "trigger.tick", Issue::Refusal));
        bad = d;
        bad.request.trigger->instrument = 99;
        CHECK(has(x.rig.issues(bad), "bracket.option.underlying", Issue::Refusal));
        x.und_live = false;
        CHECK(has(x.rig.issues(d), "trigger.data", Issue::Refusal));
    }
    SECTION("its level can be moved while the position is there, after a restart too; never its condition dropped") {
        const auto r = x.rig.send(d);
        INFO(r.message.toStdString());
        REQUIRE(r.sent);
        REQUIRE(x.rig.spin_until([&] { return x.rig.order(r.order_ref).state == OrderState::Working; }));
        x.restart();
        REQUIRE(x.rig.spin_until([&] { return x.rig.order(r.order_ref).state == OrderState::Working; }));
        const auto a = x.rig.svc->amend_draft(r.order_ref, 2, kNaN, kNaN, 575);
        REQUIRE(a);
        CHECK_FALSE(refused(x.rig.issues(*a)));
        auto dropped = *a;
        dropped.request.trigger.reset();
        CHECK(has(x.rig.issues(dropped), "amend.trigger", Issue::Refusal));
        REQUIRE(x.rig.send(*a).sent);
        REQUIRE(x.rig.spin_until([&] { return x.rig.order(r.order_ref).request.trigger->price == Approx(575); }));
        x.hold(0, 0, call);
        CHECK(has(x.rig.issues(*x.rig.svc->amend_draft(r.order_ref, 2, kNaN, kNaN, 574)), "close.only", Issue::Refusal));
    }
    SECTION("live: the underlying's quote must still be fresh at the write, for a new one and a moved level") {
        const auto placed = x.rig.send(d);
        REQUIRE(placed.sent);
        REQUIRE(x.rig.spin_until([&] { return x.rig.order(placed.order_ref).state == OrderState::Working; }));
        x.hold(4, 9.00, call);
        x.rig.go_live();
        demo::DemoBroker::Faults slow;
        slow.delay_dispatch_ms = 150;
        x.rig.broker->set_faults(slow);
        const int before = x.rig.broker->dispatched();
        const bool amend = GENERATE(false, true);
        CAPTURE(amend);
        const auto next = amend ? *x.rig.svc->amend_draft(placed.order_ref, 2, kNaN, kNaN, 575) : x.watching().single(BracketRole::TakeProfit);
        INFO(codes(x.rig.issues(next)).toStdString());
        const auto r = x.rig.submit(next, warnings(x.rig.issues(next)));
        REQUIRE(r.sent);
        x.rig.clock += 60000;  // before the event loop runs, so before the router writes
        spin(300);
        CHECK(x.rig.broker->dispatched() == before);
        CHECK(x.rig.order(placed.order_ref).request.trigger->price == Approx(570));
        if (!amend) CHECK(x.rig.order(r.order_ref).state == OrderState::Rejected);
    }
    SECTION("two levels sent within 5 s are two orders, not one twice") {
        const auto half = x.watching(1);
        REQUIRE(x.rig.send(half.single(BracketRole::StopLoss)).sent);
        CHECK(has(x.rig.issues(half.single(BracketRole::StopLoss)), "duplicate", Issue::Warning));
        CHECK_FALSE(has(x.rig.issues(half.single(BracketRole::TakeProfit)), "duplicate", Issue::Warning));
    }
}

// ================================================================ what isn't a pair, and what a restart reads
TEST_CASE("a pair's orders are placed only as a pair", "[trading][exits]") {
    ExitsRig x;
    x.hold(100);
    Draft d;
    d.request = x.draft().legs()[kSl];
    CHECK(has(x.rig.issues(d), "bracket.single", Issue::Refusal));
    d.request.bracket_role = BracketRole::None;  // the mark alone
    CHECK(has(x.rig.issues(d), "bracket.single", Issue::Refusal));
}

TEST_CASE("a bracket whose entry was lost is never taken for a pair, nor half a pair for a whole one", "[trading][exits][bracket]") {
    ExitsRig x;
    auto drop = [&](const QString& sql) {
        x.rig.svc.reset();
        x.rig.journal->flush();
        x.rig.journal.reset();
        {
            std::lock_guard l(x.rig.user->mutex());
            REQUIRE(x.rig.user->db().exec(sql));
        }
        x.rig.hub.clear_last(market::OrdersTopic{"demo"});
        x.rig.hub.clear_last(market::ExecutionsTopic{"demo"});
        x.rig.make_service();
        x.quotes();
        REQUIRE(x.rig.spin_until([&] { return x.rig.svc->positions_complete("demo"); }));
    };
    SECTION("the entry's rows are gone") {
        swa::orders::BracketDraft b;
        b.entry = x.rig.request(TradeRig::stock(), Side::Buy, 10, 9.90);
        b.target_price = 10.60;
        b.stop_price = 9.60;
        const auto c = x.rig.svc->confirm_bracket(b, {});
        REQUIRE(c);
        const auto r = x.rig.svc->submit_bracket(*c);
        REQUIRE(r.sent);
        spin(50);
        drop(QString("DELETE FROM order_op WHERE order_ref = '%1'").arg(r.order_refs[0]));
        REQUIRE(x.rig.svc->order(r.order_refs[1]));
        CHECK_FALSE(x.rig.svc->is_exit_pair(r.bracket_id));
        CHECK(x.rig.svc->bracket_problem(r.bracket_id).contains("missing"));
    }
    SECTION("one of a pair's marks, or orders, is gone") {
        x.hold(100);
        const auto r = x.placed(x.draft());
        const bool whole = GENERATE(true, false);
        drop(whole ? QString("DELETE FROM order_op WHERE order_ref = '%1'").arg(r.order_refs[kTp])
                   : QString("UPDATE order_op SET payload_json = json_remove(payload_json, '$.request.exits_only') WHERE order_ref = '%1'")
                         .arg(r.order_refs[kTp]));
        CHECK_FALSE(x.rig.svc->is_exit_pair(r.bracket_id));
        CHECK(x.rig.svc->bracket_problem(r.bracket_id).contains("missing"));
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kSl) == OrderState::Working; }));
        CHECK(refused(x.rig.issues(*x.rig.svc->amend_draft(r.order_refs[kSl], 100, kNaN, 9.70))));
        CHECK(x.rig.svc->cancel(r.order_refs[kSl]).sent);  // it can always be cancelled
    }
}

TEST_CASE("a restart gives a pair back as it was, in every state", "[trading][exits][restart]") {
    ExitsRig x;
    x.hold(100);
    const auto r = x.placed(x.draft());
    const auto check = [&] {
        check_loaded(*x.rig.svc, *x.rig.journal, true);
        std::map<int, OrderState> was{{kTp, x.state(r, kTp)}, {kSl, x.state(r, kSl)}};
        const QString flag = x.rig.svc->bracket_flag(r.bracket_id);
        x.restart();
        CHECK(x.rig.svc->is_exit_pair(r.bracket_id));
        CHECK(x.rig.svc->bracket_problem(r.bracket_id).isEmpty());
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kTp) == was[kTp] && x.state(r, kSl) == was[kSl]; }));
        CHECK(x.rig.svc->bracket_flag(r.bracket_id) == flag);
    };
    SECTION("working") {
        check();
        CHECK(x.rig.svc->available_to_close("demo", "DEMO001", "DEMO1") == Approx(0));
        const auto a = x.rig.svc->amend_draft(r.order_refs[kSl], 100, kNaN, 9.70);
        INFO(codes(x.rig.issues(*a)).toStdString());
        CHECK_FALSE(refused(x.rig.issues(*a)));
    }
    SECTION("one changed") {
        REQUIRE(x.rig.send(*x.rig.svc->amend_draft(r.order_refs[kSl], 100, kNaN, 9.70)).sent);
        REQUIRE(x.rig.spin_until([&] { return !x.leg(r, kSl).pending_amend; }));
        check();
        CHECK(x.leg(r, kSl).request.stop_price == Approx(9.70));
    }
    SECTION("one partly filled") {
        x.fill(r, kTp, 40, 10.60);
        x.rig.wait_position("DEMO1", 60);
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kTp) == OrderState::PartiallyFilled && x.leg(r, kSl).request.quantity == Approx(60); }));
        check();
        CHECK(x.rig.svc->bracket_exits_holding("demo", "DEMO001", "DEMO1") == Approx(60));
    }
    SECTION("one filled") {
        x.fill(r, kSl, 100, 9.60);
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kSl) == OrderState::Filled && x.state(r, kTp) == OrderState::Cancelled; }));
        check();
    }
    SECTION("one cancelled outside the app") {
        x.rig.broker->cancel_outside(x.leg(r, kTp).broker_order_id);
        REQUIRE(x.rig.spin_until([&] { return x.state(r, kTp) == OrderState::Cancelled; }));
        CHECK(x.rig.svc->bracket_flag(r.bracket_id) == "Take profit cancelled: 100 have no target");
        check();
    }
}

TEST_CASE("the router is told which orders are a pair, and which take profit a stop loss belongs to", "[trading][exits]") {
    ExitsRig x;
    x.hold(100);
    const auto r = x.placed(x.draft());
    x.rig.svc->reconcile("demo");
    const auto& w = x.rig.broker->watched();
    REQUIRE(w.size() == 2);
    for (const auto& o : w) {
        CHECK(o.exits_only);
        CHECK(o.parent_ref.isEmpty());
        CHECK_FALSE(o.broker_order_id.isEmpty());
        CHECK(o.take_profit_ref == (o.order_ref == r.order_refs[kSl] ? r.order_refs[kTp] : QString()));
    }
}

TEST_CASE("a stop loss the broker names only by its take profit is the app's own", "[trading][exits]") {
    // As on Alpaca: the stop has no id of the app's, and the app may have stopped before the reply named it.
    ExitsRig x;
    x.hold(100);
    demo::DemoBroker::Faults f;
    f.hold_dispatch = true;
    x.rig.broker->set_faults(f);
    const auto r = x.send(x.draft());
    auto u = update_for(x.rig, r.order_refs[kTp], OrderState::Working);
    u.handle.broker_order_id = "A1";
    publish(x.rig, u);
    REQUIRE(x.state(r, kTp) == OrderState::Working);
    const size_t orders = x.rig.svc->orders().size();
    market::OrderUpdate s;
    s.handle = {"demo", {}, "A2"};
    s.state = OrderState::Working;
    s.account = "DEMO001";
    s.app_owned = true;
    s.source = "order_status";
    s.time = u.time;
    market::OrderDetails d{"DEMO1", Side::Sell, 100, OrderType::Stop, kNaN, market::Tif::Day};
    d.stop_price = 9.60;
    d.bracket_role = BracketRole::StopLoss;
    d.parent_broker_id = "A1";
    s.details = d;
    publish(x.rig, s);
    CHECK(x.rig.svc->orders().size() == orders);
    CHECK(x.state(r, kSl) == OrderState::Working);
    CHECK(x.leg(r, kSl).broker_order_id == "A2");
}

// ================================================================ the store's version
TEST_CASE("X2 moves the user store to version 7, so a build from before won't trade on its folder", "[trading][exits][store]") {
    ExitsRig x;
    CHECK(store::UserStore::known_version() == 7);
    // A folder v6 left, with a bracket in it, moves on with a copy of the version before; the bracket reads as it did.
    swa::orders::BracketDraft b;
    b.entry = x.rig.request(TradeRig::stock(), Side::Buy, 10, 9.90);
    b.target_price = 10.60;
    b.stop_price = 9.60;
    const auto c = x.rig.svc->confirm_bracket(b, {});
    REQUIRE(c);
    const auto r = x.rig.svc->submit_bracket(*c);
    REQUIRE(r.sent);
    spin(50);
    const QString path = x.rig.dir.path() + "/user2.db";
    x.rig.svc.reset();
    x.rig.journal->flush();
    x.rig.journal.reset();
    x.rig.user.reset();
    {
        auto db = store::Db::open(path);
        REQUIRE(db);
        db->set_user_version(6);  // v7 changed no table
    }
    x.rig.user = store::UserStore::open(path);
    REQUIRE(x.rig.user);
    CHECK_FALSE(x.rig.user->newer_than_build());
    CHECK(x.rig.user->opened_version() == 6);
    CHECK(x.rig.user->db().user_version() == 7);
    CHECK(QFileInfo::exists(path + ".bak-v6"));
    x.rig.make_service();
    CHECK(x.rig.svc->bracket_problem(r.bracket_id).isEmpty());
    CHECK_FALSE(x.rig.svc->is_exit_pair(r.bracket_id));
    for (const auto& ref : r.order_refs) CHECK_FALSE(x.rig.order(ref).request.exits_only);
}
