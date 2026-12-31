// SPDX-License-Identifier: Apache-2.0
// swa_ui: what feeds a chart's view with its symbol's data (watchlist chart plan W1, decision 0022 D1). The series from
// HistoryService (opened, live bars, revised data, fetch errors), the quote's previous close and Pre/Post price tag, the
// feed status and the market-state badges, the empty chart's hint, and the live demand while the chart is on screen. What
// doesn't need a view is its SymbolFeed's (decision 0025, WA2). Each ChartWindow owns one, and so does the watchlist's chart (W2). The owner keeps what is its own: setups, layers, studies,
// trades, orders, its toolbar and the badges only it shows.
#pragma once

#include <QObject>
#include <QStringList>
#include <QTimer>

#include <functional>

#include "base/types.hpp"
#include "history/history.hpp"
#include "hub/hub.hpp"
#include "ui/symbol_feed.hpp"

namespace swa::chart {
class ChartView;
}

namespace swa::ui {

struct AppContext;

class ChartFeed : public QObject {
    Q_OBJECT
public:
    // The feed subscribes on the hub and HistoryService at once. `view` must outlive it: an owner whose view is destroyed
    // first (a child made before the feed) deletes the feed before that, as ChartWindow's destructor does.
    ChartFeed(AppContext& ctx, chart::ChartView* view, QObject* parent = nullptr);

    // The text the view's header shows for the open symbol (ChartWindow: the symbol, and the company name when
    // Settings -> Charts shows it). Without it, the symbol's display name.
    std::function<QString()> header_title;

    // Opens `in` at `iv` (`session` applies to intraday intervals; the key uses Regular hours otherwise) and shows it:
    // clears the last fetch error, sets the view's series, header, trading dates and the quote's previous close, holds the
    // quote and follows the feed status (another instrument starts with none, until its own arrives). It asks for no live
    // data: the owner calls update_demand. A series still open is closed first (keeping the quote hold when `in` is the
    // same instrument).
    void open(const Instrument& in, Interval iv, SessionMode session);
    // keep_quote: the same instrument opens again at once (RTH/ETH, interval, chart settings), so the quote hold stays and its
    // snapshot (previous close, latest price) isn't lost while the series reopens. The feed status and the live demand are
    // kept until the next open() or update_demand().
    void close(bool keep_quote = false);
    bool is_open() const { return open_; }
    const SeriesKey& key() const { return key_; }
    // The instrument, interval and session of the last open() (kept after close()).
    const Instrument& instrument() const { return in_; }
    Interval interval() const { return iv_; }
    SessionMode session() const { return session_; }
    BarSeriesPtr snapshot() const;  // the open series' bars; null when closed

    // The open series again in the view, keeping its scroll and zoom (Live switched, a repaint).
    void refresh();
    // The view's header from the open series' latest price (decimals) and header_title.
    void refresh_header();
    void reload();       // the open series fetched again (the chart's "Reload data")
    void extend_back();  // older bars for the open series (the view scrolled to its start)
    // A repaint at most every 33 ms (charts repaint at most ~30 Hz, design §4.4): the open series again, then repainted().
    void request_repaint();

    // Live demand (design §5.3): Chart priority for `in`, with the trades and the session bar, finished minute bars on an
    // intraday `iv`, and `extra_channels` (a chart drawing orders adds the Quotes channel). None unless `wanted` (the owner's
    // Live on, the symbol not switched off in Live symbols, and the chart on screen) and `in` is valid. An unchanged demand
    // keeps its subscription, so showing and hiding a view doesn't drop and re-add it.
    void update_demand(const Instrument& in, Interval iv, bool wanted, int extra_channels = 0);
    bool holds_demand() const { return symbol_->holds_demand(); }
    // How the Live symbols panel names this chart's demand.
    void set_live_user(const QString& name) { symbol_->set_live_user(name); }

    // Switched off in the Live symbols panel (the latest LiveMutedTopic list). The owner keeps the answer for its own
    // symbol and acts when muted_changed() changes it (ChartWindow: its demand and badges).
    bool muted(const Instrument& in) const { return symbol_->muted(in); }
    // The badges the feed knows about (SymbolFeed::badges), for `in` and `session` (the owner's; the open series' whenever
    // one is open).
    QStringList badges(const Instrument& in, SessionMode session, bool live, bool muted) const { return symbol_->badges(in, session, live, muted); }
    const QString& fetch_error() const { return error_; }

Q_SIGNALS:
    // The open series has new bars (revised: data that changed bars already shown). `recovered`: it loaded after a fetch
    // error, which is now cleared.
    void series_changed(bool revised, bool recovered);
    void repainted();                        // request_repaint's turn ran
    void fetch_failed(QString message);      // for the open series
    void feed_state_changed();               // the open symbol's feed status
    void muted_changed();                    // the Live symbols panel's list changed (muted() may answer otherwise)

private:
    void apply_quote(const hub::QuoteSnapshot& q);
    void update_empty_hint();
    void on_series(const SeriesKey& k, bool revised);
    QString title() const;

    AppContext& ctx_;
    chart::ChartView* view_;
    SymbolFeed* symbol_;  // the quote, the feed status, "muted", the badges and the demand
    Instrument in_;
    Interval iv_{Interval::D1};
    SessionMode session_{SessionMode::Regular};
    bool open_{false};
    SeriesKey key_;
    QString error_;  // the last fetch error of the open series
    QTimer repaint_;
};

}  // namespace swa::ui
