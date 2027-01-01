// SPDX-License-Identifier: Apache-2.0
// swa_ui: the watchlist's Analysis tab (watchlist analysis plan WA2 and WA3, decision 0025): readings of the selected row's
// symbol (an option row: its underlying). A heading that stays, over Trend, Today and Key levels, which scroll. The bars and
// the calculations are AnalysisFeed's, the words analysis_text.hpp's. Only the price and what is measured from it follow the
// live price. Hidden, the page holds no series, timer or live demand; it is made empty when its tab is left (WatchlistDetails).
#pragma once

#include <QTimer>
#include <QWidget>

#include "base/types.hpp"
#include "hub/hub.hpp"
#include "ui/analysis_text.hpp"

class QLabel;
class QScrollArea;

namespace swa::ui {

struct AppContext;
class AnalysisFeed;
class LevelsTable;
class ReadingRow;
class SymbolFeed;
class SymbolHeader;
class TrendStrip;

class WatchlistAnalysis : public QWidget {
    Q_OBJECT
public:
    // A row shown this long also asks for the finished minute bars: on IB each start of that stream is one of the 60 history
    // requests in 10 minutes, so arrowing past costs none. Until then the minutes are built from trades.
    static constexpr int kMinuteBarsDelayMs = 5000;

    explicit WatchlistAnalysis(AppContext& ctx, QWidget* parent = nullptr);

    // The row shown, as WatchlistChart::show_row takes it. Both invalid: nothing is shown and nothing is held.
    // finished_minutes: the chart behind the tab keeps an intraday series of this symbol. The demand then asks for the
    // finished minute bars at once, as the chart's did: dropped and asked for again they'd leave a gap nothing fills, and on
    // IB cost a paced history request each time.
    void show_row(const Instrument& row, const Instrument& target, bool finished_minutes = false);
    const Instrument& instrument() const { return in_; }
    // The watchlist's Live: off asks for no live data.
    void set_live(bool on);
    bool holds_demand() const;
    // Every key level, or the three nearest each side of the price (E4). Saved with the workspace.
    bool levels_all() const { return levels_all_; }
    void set_levels_all(bool on);

    const SymbolHeader& header() const { return *head_; }
    AnalysisFeed& feed() const { return *data_; }
    QString price_text() const;
    QString state_text() const;
    QString message() const;     // why the page is empty; empty when it isn't
    QString problem() const;     // why prices are missing (the chart's words); empty when none are
    // What is on show, for tests.
    QString trend_text() const;
    QString today_text() const;  // "Today 13:42"
    const TrendStrip& trend() const { return *trend_; }
    const LevelsTable& levels() const { return *levels_; }
    QVector<ReadingText> rows() const;  // Hourly, Daily, VWAP, Last 70 min, Pace, Day's range, Volume
    QString levels_link() const;
    QString levels_notes() const;
    void show_quote(const hub::QuoteSnapshot& q);  // the page's only work on a new price

Q_SIGNALS:
    void state_changed();  // Show all or Show nearest, chosen by the user

protected:
    void showEvent(QShowEvent* e) override;
    void hideEvent(QHideEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;

private:
    void update_demand();
    void start_data();
    void update_state();
    void update_problem();
    void clear_price();
    AnalysisView view() const;
    void show_heading();   // the day and time of the readings
    void show_readings();  // all of it
    void show_priced();    // what follows the price: VWAP's distances and the levels

    AppContext& ctx_;
    SymbolHeader* head_;
    QLabel* price_;
    QLabel* state_;
    QLabel* message_;
    QScrollArea* scroll_;
    QLabel* problem_;
    QLabel* trend_head_;
    TrendStrip* trend_;
    ReadingRow *hourly_, *daily_;
    QLabel *today_head_, *today_time_;
    ReadingRow *vwap_, *move_, *pace_, *range_, *volume_;
    QLabel* levels_link_;
    LevelsTable* levels_;
    QLabel* levels_notes_;
    SymbolFeed* feed_;    // the quote and the live demand
    AnalysisFeed* data_;  // the bars and the readings
    Instrument in_;
    std::shared_ptr<const trading::time::TimeZone> zone_;  // of its exchange
    double last_{kNaN};
    Millis last_time_{0};  // of that price
    bool finished_minutes_{false};
    bool live_{true};
    bool muted_{false};  // the symbol shown is switched off in the Live symbols panel
    bool levels_all_{false};
    bool narrow_{false};
    QTimer minutes_wait_{this};  // kMinuteBarsDelayMs, only on screen
    QTimer market_clock_{this};  // the market opening and closing; runs only on screen
};

}  // namespace swa::ui
