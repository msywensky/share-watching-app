// SPDX-License-Identifier: Apache-2.0
// SWA tests: the broker portfolio (docs/ib-alpaca-trading-plan.md, Phase 7): BrokerPortfolioService over the neutral
// broker topics (accounts, positions, summaries, executions), live marks from the quote stream between the broker's
// updates (mid or last, fresh, never delayed, signed), the All view's totals and currencies, and the Portfolio panel.
// Synthetic only: a scripted account source ("tb"), made-up accounts, symbols and prices.
#include "test_support.hpp"

#include <QAction>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QStandardItemModel>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QTimer>
#include <QToolButton>

#include <functional>
#include <tuple>

#include "ui/column_chooser.hpp"
#include "ui/orders_panel.hpp"
#include "ui/portfolio_panel.hpp"

namespace {

// An account source the test drives through the hub, like a broker module would.
struct FakeAccount : market::IBrokerAccount {
    QString id{"tb"};
    int starts{0}, stops{0};
    QStringList details;
    QString broker_id() const override { return id; }
    void start() override { ++starts; }
    void stop() override { ++stops; }
    void set_detail_account(const QString& a) override { details << a; }
};

market::Position stock(const QString& account, const QString& symbol, double qty, double avg) {
    market::Position p;
    p.account = account;
    p.symbol = symbol;
    p.kind = InstrumentKind::Stock;
    p.qty = qty;
    p.avg_cost = avg;
    p.currency = "USD";
    return p;
}

market::Position option(const QString& account, const QString& occ, double qty, double avg) {
    market::Position p = stock(account, occ, qty, avg);
    p.kind = InstrumentKind::Option;
    p.multiplier = 100;
    return p;
}

market::AccountSummary summary(const QString& account, double net_liq, const QString& currency = "USD") {
    market::AccountSummary s;
    s.broker = "tb";
    s.account = account;
    s.currency = currency;
    s.net_liquidation = net_liq;
    s.cash = net_liq / 4;
    s.day_pnl = 10;
    s.unrealised = 20;
    s.realised = 5;
    return s;
}

struct PortfolioRig {
    TempStores stores;
    hub::DataHub hub;
    market::InstrumentMaster master{*stores.market};
    FakeAccount account;
    portfolio::BrokerPortfolioService svc{hub, master};
    Millis now{1'800'000'000'000};
    // The fills the order service holds for broker "tb" (the portfolio reads them from there, not from the hub).
    QVector<market::Execution> fills;

    explicit PortfolioRig(const QStringList& accounts = {"DU0000001", "DU0000002"}) {
        svc.set_clock([this] { return now; });
        svc.set_executions_source([this](const QString& broker) { return broker == "tb" ? fills : QVector<market::Execution>{}; });
        svc.add_account(&account);
        connect_accounts(accounts);
    }
    void connect_accounts(const QStringList& accounts, const QString& state = "connected") {
        hub::BrokerStatus st;
        st.broker = "tb";
        st.state = state;
        for (const auto& a : accounts) st.accounts.push_back({a, a.startsWith("DU") ? hub::BrokerPaper::Paper : hub::BrokerPaper::Live});
        hub.publish(hub::BrokerStatusTopic{"tb"}, st);
        spin(20);
    }
    void positions(const QVector<market::Position>& p) {
        hub.publish(market::PositionsTopic{"tb"}, market::PositionList{p, true, 1, 1});
        spin(20);
    }
    void summaries(const QVector<market::AccountSummary>& list) {
        for (const auto& s : list) hub.publish(market::AccountSummaryTopic{"tb", s.account}, s);
        spin(20);
    }
    const portfolio::PositionRow* row(const QString& symbol) const {
        for (const auto& r : svc.rows())
            if (r.pos.symbol == symbol) return &r;
        return nullptr;
    }
    InstrumentId id(const QString& symbol) const {
        const auto* r = row(symbol);
        return r && r->instrument ? r->instrument->id : 0;
    }
    void quote(InstrumentId id, double bid, double ask, double last, Millis at, hub::FieldOrigin origin = hub::FieldOrigin::Stream) {
        hub::QuoteSnapshot q;
        q.instrument = id;
        q.bid = bid;
        q.ask = ask;
        q.quote_time = at;
        q.quote_origin = origin;
        q.last = last;
        q.time = at;
        q.last_origin = origin;
        hub.publish(hub::SnapshotTopic{id}, q);
        spin(300);  // the 250 ms display throttle
    }
};

}  // namespace

// ================================================================ marks
TEST_CASE("a live mark is the fresh mid, else the fresh last, never a delayed or snapshot value", "[portfolio]") {
    const Millis now = 1'000'000;
    portfolio::MarkInputs in;
    in.bid = 9.9;
    in.ask = 10.1;
    in.last = 10.05;
    in.quote_time = in.last_time = now - 1000;
    in.quote_stream = in.last_stream = true;
    auto m = portfolio::mark_from(in, now, 15000);
    REQUIRE(m);
    CHECK(m->price == Approx(10.0));
    CHECK(m->basis == "mid");
    SECTION("a stale quote falls back to a fresh last") {
        in.quote_time = now - 20000;
        m = portfolio::mark_from(in, now, 15000);
        REQUIRE(m);
        CHECK(m->basis == "last");
        CHECK(m->price == Approx(10.05));
    }
    SECTION("both stale: no mark") {
        in.quote_time = in.last_time = now - 20000;
        CHECK_FALSE(portfolio::mark_from(in, now, 15000));
    }
    SECTION("a delayed feed never marks, however recent") {
        in.delayed = true;
        CHECK_FALSE(portfolio::mark_from(in, now, 15000));
    }
    SECTION("snapshot values are not a live mark") {
        in.quote_stream = in.last_stream = false;
        CHECK_FALSE(portfolio::mark_from(in, now, 15000));
    }
    SECTION("a crossed or one-sided quote uses the last") {
        in.ask = 9.0;
        CHECK(portfolio::mark_from(in, now, 15000)->basis == "last");
        in.ask = kNaN;
        CHECK(portfolio::mark_from(in, now, 15000)->basis == "last");
    }
}

TEST_CASE("live marks follow quotes between broker updates and give way to the broker's values", "[portfolio]") {
    PortfolioRig rig;
    auto p = stock("DU0000001", "TESTA", 10, 100);
    p.market_price = 101;
    p.market_value = 1010;
    p.unrealised = 10;
    p.time = rig.now - 60000;
    rig.positions({p});
    const InstrumentId id = rig.id("TESTA");
    REQUIRE(id);
    // Not shown: no demand, no mark.
    CHECK(rig.hub.demand_priority("snapshot", QString::number(id)) == hub::NoDemand);
    rig.svc.set_live(true);
    CHECK(rig.hub.demand_priority("snapshot", QString::number(id)) == hub::PortfolioDemand);
    CHECK((rig.hub.demand_channels("snapshot", QString::number(id)) & hub::QuotesChannel) != 0);  // marks start from the mid

    rig.quote(id, 109.9, 110.1, 110, rig.now - 1000);
    const auto* r = rig.row("TESTA");
    REQUIRE(r->live());
    CHECK(r->mark->basis == "mid");
    CHECK(*r->last() == Approx(110));
    CHECK(*r->market_value() == Approx(1100));
    CHECK(*r->unrealised() == Approx(100));
    CHECK(*r->unrealised_pct() == Approx(10));

    // The broker's newer values replace the mark.
    p.market_price = 111;
    p.market_value = 1110;
    p.unrealised = 110;
    p.time = rig.now;
    rig.positions({p});
    r = rig.row("TESTA");
    CHECK_FALSE(r->live());
    CHECK(*r->market_value() == Approx(1110));
    // A newer quote marks it again.
    rig.now += 2000;
    rig.quote(id, 111.9, 112.1, 112, rig.now - 500);
    CHECK(rig.row("TESTA")->live());
    CHECK(*rig.row("TESTA")->market_value() == Approx(1120));

    SECTION("a quote that grows stale stops marking") {
        rig.now += 20000;
        rig.svc.refresh_marks();
        CHECK_FALSE(rig.row("TESTA")->live());
        CHECK(*rig.row("TESTA")->market_value() == Approx(1110));
    }
    SECTION("a delayed feed gives no mark") {
        rig.hub.publish(hub::FeedStatusTopic{id}, hub::FeedStatus{id, "delayed", "delayed data"});
        spin(30);
        CHECK_FALSE(rig.row("TESTA")->live());
        CHECK(rig.row("TESTA")->delayed);
        rig.quote(id, 120, 120.2, 120.1, rig.now);
        CHECK_FALSE(rig.row("TESTA")->live());
    }
    SECTION("hidden means no demand and no marks") {
        rig.svc.set_live(false);
        CHECK(rig.hub.demand_priority("snapshot", QString::number(id)) == hub::NoDemand);
        CHECK_FALSE(rig.row("TESTA")->live());
    }
}

TEST_CASE("short stock and short option marks have the right sign", "[portfolio]") {
    PortfolioRig rig;
    const QString occ = "TESTA261218P00180000";
    rig.positions({stock("DU0000001", "TESTC", -20, 30), option("DU0000001", occ, -3, 2.5)});
    rig.svc.set_live(true);
    const InstrumentId s = rig.id("TESTC"), o = rig.id(occ);
    REQUIRE(s);
    REQUIRE(o);
    CHECK(rig.row(occ)->instrument->is_option());
    CHECK(rig.hub.demand_priority("snapshot", QString::number(o)) == hub::PortfolioDemand);
    rig.quote(s, 27.9, 28.1, 28, rig.now - 1000);
    const auto* r = rig.row("TESTC");
    REQUIRE(r->live());
    CHECK(*r->market_value() == Approx(-560));  // -20 x 28
    CHECK(*r->unrealised() == Approx(40));      // (28 - 30) x -20: the short gained

    // An option's price is QuoteService's snapshot (fed from its OptionTickTopic there, tested in test_history).
    rig.quote(o, 3.4, 3.6, 3.5, rig.now - 1000);
    r = rig.row(occ);
    REQUIRE(r->live());
    CHECK(*r->market_value() == Approx(-1050));  // -3 x 3.5 x 100
    CHECK(*r->unrealised() == Approx(-300));     // (3.5 - 2.5) x -3 x 100: the short lost
    CHECK(*r->unrealised_pct() == Approx(-40));  // of 750 cost
}

TEST_CASE("a position of another kind gets no instrument, no demand and no mark", "[portfolio]") {
    PortfolioRig rig;
    market::Position cash;
    cash.account = "DU0000001";
    cash.symbol = "EUR.USD";
    cash.description = "EUR.USD (CASH)";
    cash.qty = 1000;
    cash.currency = "USD";
    cash.market_value = 1100;
    rig.positions({cash});
    rig.svc.set_live(true);
    const auto* r = rig.row("EUR.USD");
    REQUIRE(r);
    CHECK_FALSE(r->instrument);
    CHECK(*r->market_value() == Approx(1100));
}

// ================================================================ views and totals
TEST_CASE("the portfolio filters by account and tells the broker which account to detail", "[portfolio]") {
    PortfolioRig rig;
    CHECK(rig.account.starts == 1);
    rig.positions({stock("DU0000001", "TESTA", 10, 100), stock("DU0000002", "TESTB", 5, 50)});
    REQUIRE(rig.svc.accounts().size() == 2);
    CHECK(rig.svc.all_view());
    int in_view = 0;
    for (const auto& r : rig.svc.rows()) in_view += rig.svc.in_view(r);
    CHECK(in_view == 2);
    rig.svc.set_selected("tb/DU0000002");
    CHECK(rig.account.details == QStringList{"DU0000002"});
    in_view = 0;
    for (const auto& r : rig.svc.rows()) in_view += rig.svc.in_view(r);
    CHECK(in_view == 1);
    CHECK(rig.svc.in_view(*rig.row("TESTB")));
    // The account leaves the login: back to All.
    rig.connect_accounts({"DU0000001"});
    CHECK(rig.svc.all_view());
}

TEST_CASE("the summary's unrealised total follows the live marks between the broker's updates", "[portfolio]") {
    PortfolioRig rig;
    rig.summaries({summary("DU0000001", 100000)});  // the broker's unrealised total: 20
    auto p = stock("DU0000001", "TESTA", 10, 100);
    p.market_price = 101;
    p.unrealised = 10;
    p.time = rig.now - 60000;
    auto q = stock("DU0000001", "TESTB", 5, 50);  // no unrealised from the broker: left as reported
    q.time = rig.now - 60000;
    rig.positions({p, q});
    rig.svc.set_selected("tb/DU0000001");
    CHECK(*rig.svc.summary().unrealised == Approx(20));
    int signals = 0;
    QObject::connect(&rig.svc, &portfolio::BrokerPortfolioService::summary_changed, [&] { ++signals; });
    rig.svc.set_live(true);
    rig.quote(rig.id("TESTA"), 109.9, 110.1, 110, rig.now - 1000);  // TESTA's unrealised: 10 -> 100
    rig.quote(rig.id("TESTB"), 59.9, 60.1, 60, rig.now - 1000);
    CHECK(signals >= 1);  // the panel refreshes the summary
    CHECK(*rig.svc.summary().unrealised == Approx(110));
    // The broker's newer values replace the marks: its own total again.
    p.time = q.time = rig.now;
    p.unrealised = 95;
    rig.positions({p, q});
    rig.summaries({summary("DU0000001", 100000)});
    CHECK(*rig.svc.summary().unrealised == Approx(20));
    rig.now += 2000;
    rig.svc.set_live(false);
    CHECK(*rig.svc.summary().unrealised == Approx(20));
}

TEST_CASE("an account total newer than the positions' values (IB's live P&L) isn't moved by the marks again", "[portfolio]") {
    PortfolioRig rig;
    auto p = stock("DU0000001", "TESTA", 10, 100);
    p.unrealised = 10;
    p.time = rig.now - 180000;  // IB values positions about every 3 minutes
    rig.positions({p});
    auto s = summary("DU0000001", 100000);
    s.unrealised = 95;  // IB's account P&L, pushed about every second: the move is in it already
    s.time = rig.now - 500;
    rig.summaries({s});
    rig.svc.set_selected("tb/DU0000001");
    rig.svc.set_live(true);
    rig.quote(rig.id("TESTA"), 109.9, 110.1, 110, rig.now - 100);
    REQUIRE(rig.row("TESTA")->live());
    CHECK(*rig.row("TESTA")->unrealised() == Approx(100));  // the row is marked
    CHECK(*rig.svc.summary().unrealised == Approx(95));     // the total is IB's own, not 95 + 90
}

TEST_CASE("the All view sums the accounts' summaries, including every account's day P&L", "[portfolio]") {
    PortfolioRig rig;
    rig.summaries({summary("DU0000001", 100000), summary("DU0000002", 50000)});
    auto v = rig.svc.summary();
    CHECK_FALSE(v.mixed_currencies);
    CHECK(v.currency == "USD");
    CHECK(*v.net_liquidation == Approx(150000));
    CHECK(*v.day_pnl == Approx(20));
    CHECK(*v.realised == Approx(10));
    CHECK_FALSE(v.buying_power);  // not reported: "—", never a partial sum
    rig.svc.set_selected("tb/DU0000002");
    v = rig.svc.summary();
    CHECK(*v.net_liquidation == Approx(50000));
}

TEST_CASE("accounts in different currencies show mixed currencies instead of a total", "[portfolio]") {
    PortfolioRig rig;
    rig.summaries({summary("DU0000001", 100000, "USD"), summary("DU0000002", 50000, "EUR")});
    const auto v = rig.svc.summary();
    CHECK(v.mixed_currencies);
    CHECK_FALSE(v.net_liquidation);
    rig.svc.set_selected("tb/DU0000001");
    CHECK(*rig.svc.summary().net_liquidation == Approx(100000));  // one account: its own currency, no mix
}

// Merging by exec id, corrections and commissions are the order service's (test_trading); the portfolio shows what it holds.
TEST_CASE("the portfolio lists its broker's fills newest first and follows the account filter", "[portfolio]") {
    PortfolioRig rig;
    market::Execution e;
    e.account = "DU0000001";
    e.exec_id = "0001";
    e.symbol = "TESTA";
    e.qty = 10;
    e.price = 100;
    e.time = rig.now - 1000;
    e.commission = 1.05;  // the fill as the order service merged it, with its commission
    rig.fills.push_back(e);
    market::Execution f = e;
    f.exec_id = "0002";
    f.account = "DU0000002";
    f.commission.reset();
    f.time = rig.now;
    rig.fills.push_back(f);
    Q_EMIT rig.svc.executions_changed();
    spin(30);
    auto list = rig.svc.executions();
    REQUIRE(list.size() == 2);
    CHECK(list[0].exec_id == "0002");  // newest first
    CHECK(*list[1].commission == Approx(1.05));
    rig.svc.set_selected("tb/DU0000001");
    CHECK(rig.svc.executions().size() == 1);
}

// ================================================================ the panel
TEST_CASE("without a broker the Portfolio panel asks the user to connect one", "[portfolio][ui]") {
    TempStores s;
    ui::AppContext ctx;
    ctx.user = s.user.get();
    ctx.market = s.market.get();
    ui::PortfolioPanel panel(ctx);
    auto* label = panel.findChild<QLabel*>("portfolioPlaceholder");
    REQUIRE(label);
    CHECK(label->text() == portfolio::no_broker_text());
    CHECK(label->text().contains("broker", Qt::CaseInsensitive));
}

TEST_CASE("the Portfolio panel shows the broker's positions and summary, the Orders window its fills, with dashes for missing values", "[portfolio][ui]") {
    PortfolioRig rig;
    ui::AppContext ctx;
    ctx.user = rig.stores.user.get();
    ctx.market = rig.stores.market.get();
    ctx.master = &rig.master;
    ctx.hub = &rig.hub;
    ctx.portfolio = &rig.svc;
    ui::PortfolioPanel panel(ctx);
    panel.resize(1000, 400);
    panel.show();
    CHECK(rig.svc.live());

    auto a = stock("DU0000001", "TESTA", 10, 100.5);
    a.market_price = 110;
    a.market_value = 1100;
    a.unrealised = 95;
    a.day_pnl = 12;
    a.time = rig.now;
    const QString occ = "TESTA261218C00200000";
    auto c = option("DU0000001", occ, 2, 1.2345);
    auto b = stock("DU0000002", "TESTB", -5, 50);
    rig.positions({a, c, b});
    rig.summaries({summary("DU0000001", 100000), summary("DU0000002", 50000)});
    auto* m = panel.positions_model();
    REQUIRE(m->rowCount() == 3);
    const int ra = 0;  // rows in account, then symbol order
    CHECK(m->cell_text(ra, "Symbol") == "TESTA");
    CHECK(m->cell_text(ra, "Type") == "Stock");
    CHECK(m->cell_text(ra, "Qty") == "10");
    CHECK(m->cell_text(ra, "Avg cost") == "100.50");
    CHECK(m->cell_text(ra, "Last") == "110.00");
    CHECK(m->cell_text(ra, "Mkt value") == "1,100.00");
    CHECK(m->cell_text(ra, "Unrealised") == "95.00");
    CHECK(m->cell_text(ra, "Day P&L") == "12.00");
    CHECK(m->cell_text(ra, "Realised") == QString::fromUtf8("\xE2\x80\x94"));  // not reported
    CHECK(m->cell_text(ra, "Account") == base::mask_account("DU0000001"));
    const int rc = 1;
    CHECK(m->cell_text(rc, "Type") == "Call");
    CHECK(m->cell_text(rc, "Expiry") == "2026-12-18");
    CHECK(m->cell_text(rc, "Strike") == "200.00");
    CHECK(m->cell_text(rc, "Avg cost") == "1.2345");
    CHECK(m->cell_text(rc, "Mkt value") == QString::fromUtf8("\xE2\x80\x94"));
    CHECK(m->cell_text(2, "Qty") == "-5");

    CHECK(panel.summary_text("Net liq") == "150,000.00 USD");
    CHECK(panel.summary_text("Buying power") == QString::fromUtf8("\xE2\x80\x94"));

    // The account filter: one account, no Account column.
    auto* combo = panel.account_combo();
    REQUIRE(combo->count() == 3);
    CHECK(combo->itemText(1).contains("PAPER"));
    auto* table = panel.findChild<QTableView*>("portfolioPositions");
    REQUIRE(table);
    CHECK_FALSE(table->isColumnHidden(0));
    combo->setCurrentIndex(2);
    Q_EMIT combo->activated(2);
    spin(20);
    CHECK(m->rowCount() == 1);
    CHECK(m->cell_text(0, "Symbol") == "TESTB");
    CHECK(table->isColumnHidden(0));
    CHECK(panel.summary_text("Net liq") == "50,000.00 USD");
    CHECK(panel.state()["account"].toString() == "tb/DU0000002");

    // A live mark: the value is marked with the blue dot.
    combo->setCurrentIndex(0);
    Q_EMIT combo->activated(0);
    spin(20);
    rig.quote(rig.id("TESTA"), 119.9, 120.1, 120, rig.now + 1000);
    m->flush();
    CHECK(m->cell_text(0, "Mkt value") == "1,200.00");
    CHECK(m->data(m->index(0, int(ui::PositionsModel::all_columns().indexOf("Mkt value"))), ui::PositionsModel::kLiveRole).toBool());
    CHECK(m->tool_tip(0, "Mkt value").startsWith("Live mark: the mid"));

    // Fills: in the Orders window's Transactions tab, no longer in the Portfolio panel.
    auto* tabs = panel.findChild<QTabWidget*>();
    REQUIRE(tabs);
    CHECK(tabs->count() == 1);
    CHECK(tabs->tabText(0) == "Positions");
    ui::OrdersPanel orders(ctx);
    market::Execution e;
    e.account = "DU0000001";
    e.exec_id = "0001";
    e.symbol = occ;
    e.qty = 2;
    e.price = 1.2345;
    e.time = rig.now;
    rig.fills.push_back(e);
    Q_EMIT rig.svc.executions_changed();
    spin(30);
    auto* tm = orders.transactions()->transactions_model();
    REQUIRE(tm->rowCount() == 1);
    CHECK(tm->cell_text(0, "Symbol") == "TESTA 18 Dec 26 200 C");
    CHECK(tm->cell_text(0, "Side") == "Buy");
    CHECK(tm->cell_text(0, "Commission") == QString::fromUtf8("\xE2\x80\x94"));
    CHECK(tm->data(tm->index(0, 6), Qt::ToolTipRole).toString() == "Not reported by the broker");

    // Hidden: no live demand.
    panel.hide();
    CHECK_FALSE(rig.svc.live());
}

TEST_CASE("the Portfolio panel says when the broker is configured but not connected", "[portfolio][ui]") {
    PortfolioRig rig({});
    rig.connect_accounts({}, "connecting");
    ui::AppContext ctx;
    ctx.user = rig.stores.user.get();
    ctx.master = &rig.master;
    ctx.portfolio = &rig.svc;
    ui::PortfolioPanel panel(ctx);
    auto* label = panel.findChild<QLabel*>("portfolioPlaceholder");
    REQUIRE(label);
    CHECK(label->isVisibleTo(&panel));
    CHECK(label->text().startsWith("Not connected"));
    rig.connect_accounts({"DU0000001"});
    CHECK_FALSE(label->isVisibleTo(&panel));
}

namespace {

// A portfolio panel over two accounts, one position each.
struct ColumnsRig {
    PortfolioRig rig;
    ui::AppContext ctx;
    ColumnsRig() {
        ctx.user = rig.stores.user.get();
        ctx.market = rig.stores.market.get();
        ctx.master = &rig.master;
        ctx.hub = &rig.hub;
        ctx.portfolio = &rig.svc;
        rig.positions({stock("DU0000001", "TESTA", 10, 100.5), stock("DU0000002", "TESTB", -5, 50)});
        rig.summaries({summary("DU0000001", 100000), summary("DU0000002", 50000)});
    }
};

QAction* find_action(QMenu& m, const QString& text) {
    for (auto* a : m.actions())
        if (a->text().startsWith(text)) return a;
    return nullptr;
}

// Runs `act` once the modal "Columns" dialog is up, then closes it with `accept`.
void with_columns_dialog(bool accept, const std::function<void(QListWidget*)>& act) {
    QTimer::singleShot(0, [accept, act] {
        QDialog* d = nullptr;
        for (auto* w : QApplication::topLevelWidgets())
            if (w->objectName() == "columnsDialog") d = qobject_cast<QDialog*>(w);
        if (!d) {
            FAIL_CHECK("the Columns dialog is not open");
            return;
        }
        act(d->findChild<QListWidget*>("columnsList"));
        if (accept) d->accept();
        else d->reject();
    });
}

}  // namespace

TEST_CASE("the Positions columns can be hidden and moved from the header menu, and the choice is kept by name", "[portfolio][ui][columns]") {
    ColumnsRig f;
    QStringList kept_order;
    {
        ui::PortfolioPanel panel(f.ctx);
        panel.resize(1000, 400);
        panel.show();
        auto* cols = panel.positions_columns();
        auto* table = panel.findChild<QTableView*>("portfolioPositions");
        REQUIRE(table);
        CHECK_FALSE(ui::PositionsModel::all_columns().contains("% of net liq"));
        CHECK(cols->shown() == ui::PositionsModel::all_columns());  // every column to start with
        const int description = ui::PositionsModel::all_columns().indexOf("Description");

        // The right-click menu lists every column in order, ticked when shown; clicking one hides it.
        auto menu = cols->make_menu(&panel);
        auto* act = find_action(*menu, "Description");
        REQUIRE(act);
        CHECK(act->isCheckable());
        CHECK(act->isChecked());
        act->trigger();
        CHECK_FALSE(cols->is_shown("Description"));
        CHECK(table->isColumnHidden(description));
        CHECK(table->model()->columnCount() == ui::PositionsModel::all_columns().size());  // hidden in the header, not removed

        // A menu made now shows it unticked; ticking it brings it back in its place.
        menu = cols->make_menu(&panel);
        act = find_action(*menu, "Description");
        REQUIRE(act);
        CHECK_FALSE(act->isChecked());
        act->trigger();
        CHECK_FALSE(table->isColumnHidden(description));
        CHECK(cols->order() == ui::PositionsModel::all_columns());

        // Hidden and moved: kept for the next panel.
        cols->set_shown("Realised", false);
        cols->set_shown("Description", false);
        QStringList order = cols->order();
        order.move(order.indexOf("Qty"), 0);
        cols->set_layout(order, cols->shown());
        CHECK(table->horizontalHeader()->logicalIndex(0) == ui::PositionsModel::all_columns().indexOf("Qty"));
        CHECK(cols->order().first() == "Qty");
        kept_order = cols->order();
        // The service's list changing rebuilds the table's rows and leaves the layout alone.
        f.rig.positions({stock("DU0000001", "TESTC", 1, 10)});
        spin(30);
        CHECK(table->isColumnHidden(description));
        CHECK(cols->order() == kept_order);
    }
    {
        ui::PortfolioPanel panel(f.ctx);
        auto* cols = panel.positions_columns();
        CHECK(cols->order() == kept_order);
        CHECK_FALSE(cols->is_shown("Realised"));
        CHECK_FALSE(cols->is_shown("Description"));
        CHECK(cols->is_shown("Symbol"));
        // Reset columns: the default order, every column.
        auto menu = cols->make_menu(&panel);
        auto* reset = find_action(*menu, "Reset columns");
        REQUIRE(reset);
        reset->trigger();
        CHECK(cols->order() == ui::PositionsModel::all_columns());
        CHECK(cols->shown() == ui::PositionsModel::all_columns());
    }
    {
        ui::PortfolioPanel panel(f.ctx);  // and the reset is kept too
        CHECK(panel.positions_columns()->order() == ui::PositionsModel::all_columns());
    }
}

TEST_CASE("the Account column follows the view and never overwrites the user's choice", "[portfolio][ui][columns]") {
    ColumnsRig f;
    {
        ui::PortfolioPanel panel(f.ctx);
        panel.resize(1000, 400);
        panel.show();
        auto* table = panel.findChild<QTableView*>("portfolioPositions");
        REQUIRE(table);
        auto* cols = panel.positions_columns();
        auto* combo = panel.account_combo();
        REQUIRE(combo->count() == 3);
        CHECK_FALSE(table->isColumnHidden(0));  // All view
        combo->setCurrentIndex(1);
        Q_EMIT combo->activated(1);
        spin(20);
        CHECK(table->isColumnHidden(0));
        CHECK(cols->is_shown("Account"));  // the view hid it, not the user
        // The menu says so.
        auto menu = cols->make_menu(&panel);
        CHECK(find_action(*menu, "Account (All view only)"));
        // Back to All: it is back, without the user having done anything.
        combo->setCurrentIndex(0);
        Q_EMIT combo->activated(0);
        spin(20);
        CHECK_FALSE(table->isColumnHidden(0));
        // The user can hide it in the All view too, and then the single view doesn't show it either way.
        cols->set_shown("Account", false);
        CHECK(table->isColumnHidden(0));
    }
    ui::PortfolioPanel next(f.ctx);
    CHECK_FALSE(next.positions_columns()->is_shown("Account"));
}

TEST_CASE("the last column can't be hidden, and a column that depends on the view doesn't count", "[portfolio][ui][columns]") {
    ColumnsRig f;
    ui::PortfolioPanel panel(f.ctx);
    auto* cols = panel.positions_columns();
    for (const auto& n : ui::PositionsModel::all_columns())
        if (n != "Symbol" && n != "Account") CHECK(cols->set_shown(n, false));
    CHECK(cols->shown() == QStringList({"Account", "Symbol"}));
    CHECK_FALSE(cols->can_hide("Symbol"));  // Account is only there in the All view
    CHECK_FALSE(cols->set_shown("Symbol", false));
    CHECK(cols->is_shown("Symbol"));
    auto menu = cols->make_menu(&panel);
    CHECK_FALSE(find_action(*menu, "Symbol")->isEnabled());
    CHECK(find_action(*menu, "Account")->isEnabled());
    // set_layout with nothing but the view's column is refused as well.
    cols->set_layout(cols->order(), {"Account"});
    CHECK(cols->is_shown("Symbol"));
}

TEST_CASE("the Transactions tab has its own columns, kept apart from the Positions tab", "[portfolio][ui][columns]") {
    ColumnsRig f;
    market::Execution e;
    e.account = "DU0000001";
    e.exec_id = "0001";
    e.symbol = "TESTA";
    e.qty = 3;
    e.price = 101.25;
    e.time = f.rig.now;
    f.rig.fills.push_back(e);
    {
        ui::PortfolioPanel panel(f.ctx);
        ui::OrdersPanel orders(f.ctx);
        orders.resize(1000, 400);
        orders.show();
        orders.tabs()->setCurrentIndex(ui::OrdersPanel::kTransactionsTab);
        Q_EMIT f.rig.svc.executions_changed();
        spin(30);
        auto* cols = orders.transactions()->columns();
        auto* table = orders.transactions();
        CHECK(cols->shown() == ui::TransactionsModel::all_columns());
        CHECK(table->transactions_model()->cell_text(0, "Price") == "101.25");
        cols->set_shown("Commission", false);
        CHECK(table->isColumnHidden(ui::TransactionsModel::all_columns().indexOf("Commission")));
        QStringList order = cols->order();
        order.move(order.indexOf("Side"), 0);
        cols->set_layout(order, cols->shown());
        CHECK(table->horizontalHeader()->logicalIndex(0) == ui::TransactionsModel::all_columns().indexOf("Side"));
        // Nothing changed on either Positions tab.
        CHECK(panel.positions_columns()->shown() == ui::PositionsModel::all_columns());
        CHECK(orders.positions()->columns()->shown() == ui::PositionsModel::all_columns());
        // New rows don't bring a hidden column back.
        Q_EMIT f.rig.svc.executions_changed();
        spin(30);
        CHECK_FALSE(cols->is_shown("Commission"));
        CHECK(table->isColumnHidden(ui::TransactionsModel::all_columns().indexOf("Commission")));
    }
    // Kept in the setting the Portfolio panel's Transactions tab used, so a layout chosen there carries over.
    CHECK_FALSE(f.ctx.user->setting("portfolio_transactions_layout").toString().isEmpty());
    ui::OrdersPanel next(f.ctx);
    CHECK(next.transactions()->columns()->order().first() == "Side");
    CHECK_FALSE(next.transactions()->columns()->is_shown("Commission"));
    CHECK(next.positions()->columns()->shown() == ui::PositionsModel::all_columns());
}

TEST_CASE("the Orders window's Positions and Transactions tabs show the account chosen there", "[portfolio][ui]") {
    ColumnsRig f;
    for (const auto& [account, symbol, id] : {std::tuple{"DU0000001", "TESTA", "0001"}, std::tuple{"DU0000002", "TESTB", "0002"}}) {
        market::Execution e;
        e.account = account;
        e.exec_id = id;
        e.symbol = symbol;
        e.qty = 1;
        e.price = 10;
        e.time = f.rig.now;
        f.rig.fills.push_back(e);
    }
    ui::PortfolioPanel panel(f.ctx);
    ui::OrdersPanel orders(f.ctx);
    orders.resize(1000, 400);
    orders.show();
    spin(20);
    auto* tabs = orders.tabs();
    REQUIRE(tabs->count() == 6);
    CHECK(tabs->tabText(ui::OrdersPanel::kPositionsTab) == "Positions");
    CHECK(tabs->tabText(ui::OrdersPanel::kTransactionsTab) == "Transactions");
    // An order tab: the order actions, no columns button, and no live marks.
    CHECK(orders.view()->isVisibleTo(&orders));
    CHECK(orders.cancel_button()->isVisibleTo(&orders));
    CHECK_FALSE(orders.columns_button()->isVisibleTo(&orders));
    CHECK_FALSE(f.rig.svc.live());

    tabs->setCurrentIndex(ui::OrdersPanel::kPositionsTab);
    auto* positions = orders.positions();
    CHECK(positions->isVisibleTo(&orders));
    CHECK_FALSE(orders.cancel_button()->isVisibleTo(&orders));
    CHECK(orders.columns_button()->isVisibleTo(&orders));
    CHECK(f.rig.svc.live());  // the Positions tab holds the marks while it shows
    auto* pm = positions->positions_model();
    CHECK(pm->rowCount() == 2);
    CHECK_FALSE(positions->isColumnHidden(0));  // Account, with every account

    // One account, chosen in the Orders window: the portfolio's own view is left as it is.
    orders.account_combo()->addItem("DU0000002", "tb/DU0000002");
    orders.account_combo()->setCurrentIndex(orders.account_combo()->count() - 1);
    spin(20);
    REQUIRE(pm->rowCount() == 1);
    CHECK(pm->cell_text(0, "Symbol") == "TESTB");
    CHECK(positions->isColumnHidden(0));
    CHECK(f.rig.svc.all_view());
    CHECK(panel.positions_model()->rowCount() == 2);
    // And the Portfolio panel's choice doesn't move the Orders window's.
    f.rig.svc.set_selected("tb/DU0000001");
    spin(20);
    REQUIRE(panel.positions_model()->rowCount() == 1);
    CHECK(panel.positions_model()->cell_text(0, "Symbol") == "TESTA");
    REQUIRE(pm->rowCount() == 1);
    CHECK(pm->cell_text(0, "Symbol") == "TESTB");

    tabs->setCurrentIndex(ui::OrdersPanel::kTransactionsTab);
    CHECK_FALSE(f.rig.svc.live());
    CHECK(orders.transactions()->isVisibleTo(&orders));
    auto* tm = orders.transactions()->transactions_model();
    REQUIRE(tm->rowCount() == 1);
    CHECK(tm->cell_text(0, "Symbol") == "TESTB");
    CHECK(orders.transactions()->isColumnHidden(1));  // Account
    orders.account_combo()->setCurrentIndex(0);  // All accounts
    spin(20);
    CHECK(tm->rowCount() == 2);
    CHECK_FALSE(orders.transactions()->isColumnHidden(1));

    // Either panel holds the marks; hidden, neither does.
    tabs->setCurrentIndex(ui::OrdersPanel::kPositionsTab);
    panel.show();
    CHECK(f.rig.svc.live());
    orders.hide();
    CHECK(f.rig.svc.live());
    panel.hide();
    CHECK_FALSE(f.rig.svc.live());

    // The tab is kept with the workspace.
    CHECK(orders.state()["tab"].toInt() == ui::OrdersPanel::kPositionsTab);
    ui::OrdersPanel next(f.ctx);
    next.restore(QJsonObject{{"tab", ui::OrdersPanel::kTransactionsTab}});
    CHECK(next.tabs()->currentIndex() == ui::OrdersPanel::kTransactionsTab);
}

TEST_CASE("the Portfolio panel has a button for the columns of the tab that is showing", "[portfolio][ui][columns]") {
    ColumnsRig f;
    ui::PortfolioPanel panel(f.ctx);
    panel.resize(1000, 400);
    panel.show();
    auto* btn = panel.findChild<QToolButton*>("portfolioColumns");
    REQUIRE(btn);
    CHECK(btn->toolTip().contains("columns"));
    auto* tabs = panel.findChild<QTabWidget*>();
    REQUIRE(tabs);
    CHECK(tabs->cornerWidget(Qt::TopRightCorner) == btn);
}

TEST_CASE("the Columns dialog changes the order and the columns together, and Cancel changes nothing", "[portfolio][ui][columns]") {
    ColumnsRig f;
    ui::PortfolioPanel panel(f.ctx);
    auto* cols = panel.positions_columns();
    const QStringList before = cols->order();

    with_columns_dialog(false, [&](QListWidget* list) {
        REQUIRE(list);
        CHECK(list->count() == before.size());
        CHECK(list->item(0)->text().startsWith("Account (All view only)"));
        list->item(1)->setCheckState(Qt::Unchecked);
    });
    cols->edit();
    CHECK(cols->order() == before);
    CHECK(cols->shown() == before);

    with_columns_dialog(true, [&](QListWidget* list) {
        // Symbol off, Last moved to the top.
        const int symbol = before.indexOf("Symbol"), last = before.indexOf("Last");
        list->item(symbol)->setCheckState(Qt::Unchecked);
        list->insertItem(0, list->takeItem(last));
    });
    cols->edit();
    CHECK(cols->order().first() == "Last");
    CHECK_FALSE(cols->is_shown("Symbol"));
    CHECK(cols->is_shown("Last"));

    // With nothing ticked but the view's own column, OK is disabled: the layout can't end up empty.
    with_columns_dialog(false, [&](QListWidget* list) {
        auto* d = list->window();
        auto* ok = d->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
        for (int i = 0; i < list->count(); ++i)
            if (!list->item(i)->text().startsWith("Account")) list->item(i)->setCheckState(Qt::Unchecked);
        CHECK_FALSE(ok->isEnabled());
        list->item(0)->setCheckState(Qt::Checked);
        for (int i = 0; i < list->count(); ++i)
            if (list->item(i)->text() == "Qty") list->item(i)->setCheckState(Qt::Checked);
        CHECK(ok->isEnabled());
        // Restore defaults: the default order, every column.
        d->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::RestoreDefaults)->click();
        CHECK(list->item(0)->text().startsWith("Account"));
        CHECK(list->item(1)->text() == "Symbol");
        CHECK(list->item(1)->checkState() == Qt::Checked);
    });
    cols->edit();
    CHECK(cols->is_shown("Qty"));
    CHECK_FALSE(cols->is_shown("Symbol"));  // it was cancelled: still the earlier layout
}

TEST_CASE("a saved column layout is read by name: new columns go after the one before them, removed ones go away", "[ui][columns]") {
    swa_test::TempStores stores;
    QStandardItemModel model(0, 4);
    model.setHorizontalHeaderLabels({"A", "B", "C", "D"});
    const QString key = "test_layout";

    // A layout from a version that had X (now gone) and no D (new), with a width and a hidden column.
    stores.user->set_setting(key, QString::fromUtf8(R"({"order":["C","A","X","B"],"hidden":["B","Y"],"widths":{"A":150,"Z":5}})"));
    {
        QTableView view;
        view.setModel(&model);
        ui::ColumnChooser cols(&view, stores.user.get(), key);
        CHECK(cols.order() == QStringList({"C", "D", "A", "B"}));  // D goes after C, the column before it in the default order
        CHECK(cols.shown() == QStringList({"C", "D", "A"}));
        CHECK(view.horizontalHeader()->sectionSize(0) == 150);
        CHECK(cols.has_width("A"));
        CHECK_FALSE(cols.has_width("C"));
    }
    // A column that starts hidden stays hidden until the user ticks it, and then stays shown.
    stores.user->set_setting(key, QString::fromUtf8(R"({"order":["A","B","C"],"hidden":[]})"));
    {
        QTableView view;
        view.setModel(&model);
        ui::ColumnChooser::Options o;
        o.default_hidden = {"D"};
        ui::ColumnChooser cols(&view, stores.user.get(), key, o);
        CHECK_FALSE(cols.is_shown("D"));  // new to this layout, and hidden by default
        CHECK(cols.set_shown("D", true));
    }
    {
        QTableView view;
        view.setModel(&model);
        ui::ColumnChooser::Options o;
        o.default_hidden = {"D"};
        ui::ColumnChooser cols(&view, stores.user.get(), key, o);
        CHECK(cols.is_shown("D"));  // the user's choice is kept
    }
    // Garbage, or a layout that shows nothing, is no layout.
    for (const char* bad : {"not json", R"({"order":["A","B","C","D"],"hidden":["A","B","C","D"]})", ""}) {
        stores.user->set_setting(key, QString::fromUtf8(bad));
        QTableView view;
        view.setModel(&model);
        ui::ColumnChooser cols(&view, stores.user.get(), key);
        CHECK(cols.order() == QStringList({"A", "B", "C", "D"}));
        CHECK(cols.shown() == QStringList({"A", "B", "C", "D"}));
    }
    // No store: it still works, and keeps nothing.
    {
        QTableView view;
        view.setModel(&model);
        ui::ColumnChooser cols(&view, nullptr, key);
        CHECK(cols.set_shown("B", false));
        CHECK(cols.shown() == QStringList({"A", "C", "D"}));
    }
}

TEST_CASE("a width the user sets is kept, and sizing to contents never counts as the user's", "[ui][columns]") {
    swa_test::TempStores stores;
    QStandardItemModel model(2, 3);
    model.setHorizontalHeaderLabels({"A", "B", "C"});
    model.setItem(0, 1, new QStandardItem("a long value that needs room in its column"));
    const QString key = "test_layout_widths";
    {
        QTableView view;
        view.setModel(&model);
        view.resize(600, 200);
        view.show();
        ui::ColumnChooser::Options o;
        o.fit_to_contents = true;
        ui::ColumnChooser cols(&view, stores.user.get(), key, o);
        cols.refit();
        CHECK(view.horizontalHeader()->sectionSize(1) > view.horizontalHeader()->sectionSize(0));  // fitted to its contents
        CHECK_FALSE(cols.has_width("B"));                                                          // and not the user's
        view.horizontalHeader()->resizeSection(0, 222);                                            // the user drags an edge
        CHECK(cols.has_width("A"));
        cols.refit();
        CHECK(view.horizontalHeader()->sectionSize(0) == 222);  // not fitted again
        for (int i = 0; i < 150 && !stores.user->setting(key).toString().contains("222"); ++i) spin(20);  // saved once it settles
        CHECK(stores.user->setting(key).toString().contains("222"));
        CHECK_FALSE(stores.user->setting(key).toString().contains("\"B\":"));  // only the user's widths
    }
    {
        QTableView view;
        view.setModel(&model);
        ui::ColumnChooser cols(&view, stores.user.get(), key);
        CHECK(view.horizontalHeader()->sectionSize(0) == 222);
        // A hidden column's width is kept and comes back with it.
        view.horizontalHeader()->resizeSection(2, 333);
        CHECK(cols.set_shown("C", false));
        CHECK(cols.set_shown("C", true));
        CHECK(view.horizontalHeader()->sectionSize(2) == 333);
        // Reset forgets widths.
        cols.reset();
        CHECK_FALSE(cols.has_width("A"));
        CHECK(view.horizontalHeader()->sectionSize(0) == view.horizontalHeader()->defaultSectionSize());
    }
}
