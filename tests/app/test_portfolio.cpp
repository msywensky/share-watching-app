// SPDX-License-Identifier: Apache-2.0
// SWA tests: portfolio. Synthetic fixtures only (P21).
#include "test_support.hpp"


TEST_CASE("portfolio FIFO and average cost", "[portfolio]") {
    auto txn = [](QString type, double units, double price, double fee, int day) {
        store::TxnRow t;
        t.type = type;
        t.symbol = "DEMO1.US";
        t.currency = "USD";
        t.units = units;
        t.price = price;
        t.fee = fee;
        t.fx_rate = 1.0;
        t.date = utc(2026, 1, day);
        return t;
    };
    QVector<store::TxnRow> tx = {txn("buy", 10, 100, 0, 2), txn("buy", 10, 200, 0, 3), txn("sell", 10, 300, 0, 4)};
    auto price = [](const portfolio::Position&, QString*) { return std::pair<double, double>{250.0, 240.0}; };
    auto fx_now = [](const QString&, const QString&) { return 1.0; };
    auto fx_at = [](const QString&, const QString&, Millis) { return 1.0; };
    portfolio::EngineOptions fifo{"USD", true, true, false};
    auto v = portfolio::compute(tx, fifo, price, fx_now, fx_at);
    REQUIRE(v.positions.size() == 1);
    CHECK(v.summary.realised == Approx(2000));  // sold the 100-cost lot at 300
    CHECK(v.positions[0].units == 10);
    CHECK(v.positions[0].cost_base == Approx(2000));
    CHECK(v.summary.unrealised == Approx(500));
    CHECK(v.summary.day_change == Approx(100));
    portfolio::EngineOptions avg{"USD", false, true, false};
    auto a = portfolio::compute(tx, avg, price, fx_now, fx_at);
    CHECK(a.summary.realised == Approx(1500));  // average cost 150
    CHECK(a.positions[0].cost_base == Approx(1500));
    // Cash ledger: -1000 -2000 +3000.
    CHECK(v.summary.cash_by_currency["USD"] == Approx(0));
    // Validation rejects selling more than held.
    CHECK_FALSE(portfolio::validate(tx, txn("sell", 50, 1, 0, 5), fifo).isEmpty());
    CHECK(portfolio::validate(tx, txn("sell", 5, 1, 0, 5), fifo).isEmpty());
}


TEST_CASE("portfolio converts GBX prices and splits lots", "[portfolio]") {
    store::TxnRow b;
    b.type = "buy";
    b.symbol = "DEMOUK.LSE";
    b.currency = "GBX";
    b.units = 100;
    b.price = 2000;  // pence
    b.fx_rate = 1.0;  // GBP -> GBP
    b.date = utc(2026, 1, 2);
    store::TxnRow sp = b;
    sp.type = "split";
    sp.split_ratio = 2;
    sp.date = utc(2026, 2, 1);
    auto price = [](const portfolio::Position&, QString*) { return std::pair<double, double>{1100.0, kNaN}; };
    auto fx_now = [](const QString& from, const QString&) { return fx::major_factor(from); };
    auto fx_at = [](const QString& from, const QString&, Millis) { return fx::major_factor(from); };
    auto v = portfolio::compute({b, sp}, portfolio::EngineOptions{"GBP", true, true, false}, price, fx_now, fx_at);
    REQUIRE(v.positions.size() == 1);
    CHECK(v.positions[0].units == 200);
    CHECK(v.positions[0].cost_base == Approx(2000));             // GBP
    CHECK(v.positions[0].market_value_base == Approx(2200));     // 200 x 11.00 GBP
    CHECK(v.summary.cash_by_currency["GBP"] == Approx(-2000));
}


TEST_CASE("the transaction dialog shows only what applies, marks what is required and completes the price", "[ui][portfolio]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    fx::FxService fx(hub, hist, master, *s.market);
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.fx = &fx;
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.name = "Synthetic Corp";
    in.id = master.ensure(in);
    store::TxnRow initial;
    initial.symbol = "SYNTH.US";
    ui::TransactionDialog d(ctx, initial);
    auto field = [&](const char* n) { return d.findChild<QWidget*>(n); };
    auto* type = d.findChild<QComboBox*>("type");
    auto* units = d.findChild<QDoubleSpinBox*>("units");
    auto* price = d.findChild<QDoubleSpinBox*>("price");
    auto* total = d.findChild<QDoubleSpinBox*>("total");
    REQUIRE((type && units && price && total));
    // Buy: symbol, units, price and total required (red, " *"); the amount does not apply.
    CHECK(d.row_label(field("symbol")) == "Symbol *");
    CHECK(d.row_label(field("units")) == "Units *");
    CHECK(d.row_label(field("price")) == "Price per unit *");
    CHECK(d.row_label(field("transaction_currency")) == "Transaction currency *");
    CHECK(d.row_label(field("date")) == "Transaction date");  // optional
    CHECK(d.row_label(field("fee")) == "Trading fee");
    CHECK_FALSE(d.row_visible(field("amount")));
    // Name, ticker and instrument currency come from the symbol as text, not input boxes.
    CHECK(qobject_cast<QLabel*>(field("name")));
    CHECK(qobject_cast<QLabel*>(field("instrument_currency")));
    CHECK(qobject_cast<QLabel*>(field("name"))->text() == "Synthetic Corp");
    CHECK(qobject_cast<QLabel*>(field("instrument_currency"))->text() == "USD");
    // Units x price = total, whichever price was typed: price then units...
    price->setValue(10);
    units->setValue(5);
    CHECK(total->value() == Catch::Approx(50));
    // ...and total then units gives the price.
    total->setValue(300);
    units->setValue(6);
    CHECK(price->value() == Catch::Approx(50));
    CHECK(total->value() == Catch::Approx(300));
    const QString shots = qEnvironmentVariable("SWA_TEST_SHOTS");  // optional screenshots for review
    if (!shots.isEmpty()) {
        d.show();
        spin(50);
        d.grab().save(shots + "/txn_buy.png");
    }
    // Deposit: no symbol, units or price at all; the amount is required.
    type->setCurrentIndex(type->findData("deposit"));
    CHECK_FALSE(d.row_visible(field("symbol")));
    CHECK_FALSE(d.row_visible(field("units")));
    CHECK_FALSE(d.row_visible(field("price")));
    CHECK_FALSE(d.row_visible(field("name")));
    CHECK(d.row_label(field("amount")) == "Amount deposited *");
    if (!shots.isEmpty()) {
        d.adjustSize();
        spin(50);
        d.grab().save(shots + "/txn_deposit.png");
    }
    // Income: the symbol is optional.
    type->setCurrentIndex(type->findData("income"));
    CHECK(d.row_label(field("symbol")) == "Symbol (optional)");
    CHECK(d.row_label(field("amount")) == "Amount received *");
}


TEST_CASE("a trade's price and fee are in its transaction currency", "[portfolio]") {
    // 10 USD shares bought for 800 GBP plus a 5 GBP fee; on that day 1 GBP = 1.25 USD.
    store::TxnRow buy;
    buy.type = "buy";
    buy.symbol = "SYNTH.US";
    buy.currency = "USD";
    buy.txn_currency = "GBP";
    buy.units = 10;
    buy.price = 80;
    buy.total = 800;
    buy.fee = 5;
    buy.date = utc_ms(2026, 11, 16, 15);
    portfolio::EngineOptions opt;
    opt.base = "GBP";
    opt.include_fees = true;
    auto price = [](const portfolio::Position&, QString*) { return std::make_pair(100.0, 100.0); };  // USD
    auto fx_now = [](const QString& from, const QString& to) { return from == to ? 1.0 : from == "USD" && to == "GBP" ? 0.8 : kNaN; };
    auto fx_at = [](const QString& from, const QString& to, Millis) {
        if (from == to) return 1.0;
        if (from == "GBP" && to == "USD") return 1.25;
        if (from == "USD" && to == "GBP") return 0.8;
        return kNaN;
    };
    const auto v = portfolio::compute({buy}, opt, price, fx_now, fx_at);
    REQUIRE(v.positions.size() == 1);
    const auto& p = v.positions.front();
    CHECK(p.cost_base == Catch::Approx(805));        // paid 805 GBP
    CHECK(p.cost_major == Catch::Approx(1006.25));   // 805 GBP in USD at 1.25
    CHECK(p.avg_cost == Catch::Approx(100.625));     // USD per share
    CHECK(v.summary.cash_by_currency.value("GBP") == Catch::Approx(-805));  // the cash left in GBP
    CHECK(v.summary.fees == Catch::Approx(5));
    CHECK_FALSE(v.summary.fx_missing);
    // A row saved before transaction currencies existed keeps its meaning: price in the instrument currency.
    store::TxnRow old = buy;
    old.txn_currency.clear();
    old.price = 100;
    old.fee = 0;
    const auto v2 = portfolio::compute({old}, opt, price, fx_now, fx_at);
    CHECK(v2.positions.front().cost_major == Catch::Approx(1000));
    CHECK(v2.positions.front().cost_base == Catch::Approx(800));
}


TEST_CASE("a first Buy creates the portfolio and shows as a position", "[portfolio]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    fx::FxService fx(hub, hist, master, *s.market);
    history::QuoteService quotes(hub, hist, cal);
    portfolio::PortfolioService pf(*s.user, *s.market, master, fx, quotes, hub);
    pf.load();
    REQUIRE(s.user->portfolios().size() == 1);  // the default portfolio exists from the start
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    store::TxnRow buy;
    buy.type = "buy";
    buy.symbol = "SYNTH.US";
    buy.instrument = in.id;
    buy.currency = "USD";
    buy.txn_currency = "USD";
    buy.units = 10;
    buy.price = 100;
    buy.total = 1000;
    buy.date = QDateTime::currentMSecsSinceEpoch() - 86400000LL;
    CHECK(pf.add(buy).isEmpty());
    CHECK(pf.transactions().size() == 1);
    REQUIRE(pf.valuation().positions.size() == 1);
    CHECK(pf.valuation().positions.front().units == 10);
    // Even without load(), a transaction has a portfolio to go to.
    TempStores s2;
    portfolio::PortfolioService fresh(*s2.user, *s2.market, master, fx, quotes, hub);
    CHECK(fresh.add(buy).isEmpty());
    CHECK(s2.user->portfolios().size() == 1);
    CHECK(fresh.transactions().size() == 1);
}


TEST_CASE("portfolio gains are green and losses red, in money and in percent", "[portfolio][ui]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    fx::FxService fx(hub, hist, master, *s.market);
    fx.set_base_currency("USD");
    history::QuoteService quotes(hub, hist, cal);
    portfolio::PortfolioService pf(*s.user, *s.market, master, fx, quotes, hub);
    pf.load();
    const Millis day = 86400000LL;
    const Millis bought = QDateTime::currentMSecsSinceEpoch() - 10 * day;
    auto position = [&](const QString& code, double close) {
        Instrument in;
        in.code = code;
        in.exchange = "US";
        in.currency = "USD";
        in.id = master.ensure(in);
        // Daily closes since the purchase: the last one prices the position.
        QVector<BarRec> bars;
        for (int i = 9; i >= 1; --i) bars << bar(cal.daily_bar_time("US", QDateTime::currentDateTimeUtc().date().addDays(-i)), close, close, close, close, 1000, day);
        s.market->write_bars(in.id, SourceInterval::D1, bars);
        store::TxnRow buy;
        buy.type = "buy";
        buy.symbol = in.symbol();
        buy.instrument = in.id;
        buy.currency = "USD";
        buy.txn_currency = "USD";
        buy.units = 10;
        buy.price = 100;
        buy.total = 1000;
        buy.date = bought;
        REQUIRE(pf.add(buy).isEmpty());
    };
    position("UPP", 110);
    position("DWN", 90);
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.quotes = &quotes;
    ctx.fx = &fx;
    ctx.portfolio = &pf;
    ui::PortfolioPanel panel(ctx);
    QTableWidget* positions = nullptr;
    for (auto* t : panel.findChildren<QTableWidget*>())
        if (t->columnCount() == 12) positions = t;
    REQUIRE(positions);
    for (int i = 0; i < 100 && positions->rowCount() < 2; ++i) spin(10);
    REQUIRE(positions->rowCount() == 2);
    int checked = 0;
    for (int r = 0; r < positions->rowCount(); ++r) {
        const bool up = positions->item(r, 0)->text().contains("UPP");
        const QColor want = up ? QColor("#26a69a") : QColor("#ef5350");
        for (int c : {7, 8}) {  // Unrealised and Unrealised %
            INFO(positions->horizontalHeaderItem(c)->text().toStdString() << " " << positions->item(r, c)->text().toStdString());
            CHECK(positions->item(r, c)->foreground().color() == want);
            ++checked;
        }
    }
    CHECK(checked == 4);
}
