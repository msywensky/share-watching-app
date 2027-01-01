// SPDX-License-Identifier: Apache-2.0
// SWA tests: a watchlist panel on its own, for the tests of the tabs below its table (test_watchlist_chart, test_watchlist_analysis).
#pragma once

#include <QTableView>
#include <QToolButton>

#include <mutex>

#include "test_support.hpp"

#include "history/history.hpp"
#include "indicators/indicators.hpp"
#include "ui/app_context.hpp"
#include "ui/panels.hpp"
#include "ui/watchlist_analysis.hpp"
#include "ui/watchlist_chart.hpp"
#include "ui/watchlist_details.hpp"

namespace swa_test {

// 5-minute (or the asked resolution's) bars for every fetch, and a record of what was asked.
struct CountingHistory final : market::IHistoryProvider {
    std::mutex mu;
    QStringList codes;
    QVector<QPair<Millis, Millis>> ranges;
    QString id() const override { return "test"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    QString feed(const Instrument&) const override { return "test"; }
    void fetch(const Instrument& in, SourceInterval iv, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        {
            std::lock_guard l(mu);
            codes << in.code;
            ranges << qMakePair(from, to);
        }
        market::FetchResult r;
        const Millis step = Millis(source_minutes(iv)) * 60000;
        for (Millis t = std::max(from, to - 2 * 86400000LL) / step * step; t + step <= to; t += step) r.bars.push_back(bar(t, 10, 11, 9, 10.5, 100, step));
        done(std::move(r));
    }
    QStringList asked() {
        std::lock_guard l(mu);
        return codes;
    }
    QVector<QPair<Millis, Millis>> asked_ranges() {
        std::lock_guard l(mu);
        return ranges;
    }
    void clear() {
        std::lock_guard l(mu);
        codes.clear();
        ranges.clear();
    }
};

inline Instrument make_stock(market::InstrumentMaster& m, const QString& code, bool synthetic = false) {
    Instrument in;
    in.code = code;
    in.name = code + " Synthetic Inc";
    in.exchange = "US";
    in.currency = "USD";
    in.synthetic = synthetic;
    in.id = m.ensure(in);
    return in;
}

inline QToolButton* button(QWidget& w, const QString& text) {
    for (auto* b : w.findChildren<QToolButton*>())
        if (b->text() == text) return b;
    return nullptr;
}

// A watchlist panel on its own: AAPL, MSFT, SPY and QQQ (its first-run rows), real (not synthetic) stocks.
struct WlRig {
    TempStores s;
    CountingHistory provider;  // before the history service: it may still be asked while that is torn down
    hub::DataHub hub;
    market::MarketCalendar cal{*s.market, SWA_TEST_TZDATA};
    market::InstrumentMaster master{*s.market};
    history::HistoryService hist{*s.market, cal, master, hub};
    history::QuoteService quotes{hub, cal};
    indicators::IndicatorHost host{hist, master, cal, SWA_TEST_TZDATA};
    ui::AppContext ctx;
    Instrument aapl, msft, spy, qqq;
    std::unique_ptr<ui::WatchlistPanel> panel;

    WlRig() {
        ctx.hub = &hub;
        ctx.market = s.market.get();
        ctx.user = s.user.get();
        ctx.calendar = &cal;
        ctx.master = &master;
        ctx.history = &hist;
        ctx.quotes = &quotes;
        ctx.indicators = &host;
        ctx.demo = false;
        aapl = make_stock(master, "AAPL");
        msft = make_stock(master, "MSFT");
        spy = make_stock(master, "SPY");
        qqq = make_stock(master, "QQQ");
    }
    ~WlRig() {
        panel.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    ui::WatchlistPanel& make(bool chart_on = false, QSize size = {360, 640}) {
        panel = std::make_unique<ui::WatchlistPanel>(ctx);
        panel->resize(size);
        panel->show();
        spin(30);
        REQUIRE(panel->model()->rows().size() == 4);
        if (chart_on) panel->set_chart_on(true);
        spin(30);
        return *panel;
    }
    ui::WatchlistChart& chart() { return *panel->chart(); }
    void select(int row) { panel->view()->setCurrentIndex(panel->model()->index(row, 0)); }
    // The row delay, then until the chart has the current row (or none): a fixed wait alone can be short under load.
    void settle() {
        spin(ui::WatchlistPanel::kChartRowDelayMs + 20);
        (void)wait_until([&] {
            const auto cur = panel->view()->currentIndex();
            const auto& rows = panel->model()->rows();
            if (!cur.isValid() || cur.row() >= int(rows.size())) return !chart().row_instrument().valid();
            return chart().row_instrument().id == rows[cur.row()]->in.id;
        }, 2000);
        spin(20);
    }
    int row_of(const QString& symbol) const {
        const auto& rows = panel->model()->rows();
        for (int r = 0; r < int(rows.size()); ++r)
            if (rows[r]->item.symbol == symbol) return r;
        return -1;
    }
    QString key(const Instrument& in) const { return QString::number(in.id); }
    // `n` daily bars in the cache for `in`, ending on 2026-03-27.
    void daily_bars(const Instrument& in, int n) {
        QVector<BarRec> bars;
        QDate d(2026, 3, 27);
        while (bars.size() < n) {
            if (d.dayOfWeek() <= 5) {
                const double c = 100 + (n - bars.size()) * 0.3 + (bars.size() % 4);
                bars.prepend(bar(utc(d.year(), d.month(), d.day()), c, c + 1, c - 1, c + 0.5, 1000, 86400000LL));
            }
            d = d.addDays(-1);
        }
        s.market->write_bars(hist.series_id(in, SourceInterval::D1), bars);
    }
};

}  // namespace swa_test
