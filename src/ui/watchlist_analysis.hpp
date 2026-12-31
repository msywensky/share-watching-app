// SPDX-License-Identifier: Apache-2.0
// swa_ui: the watchlist's Analysis tab (watchlist analysis plan WA2, decision 0025): readings of the selected row's symbol
// (an option row: its underlying). So far its heading: the symbol, the latest price and the feed's state. The readings come
// with WA3 and WA4. It is made empty when its tab is left (WatchlistDetails): a hidden page has no quote hold, timer or
// live demand.
#pragma once

#include <QTimer>
#include <QWidget>

#include "base/types.hpp"
#include "hub/hub.hpp"

class QLabel;

namespace swa::ui {

struct AppContext;
class SymbolFeed;
class SymbolHeader;

class WatchlistAnalysis : public QWidget {
    Q_OBJECT
public:
    explicit WatchlistAnalysis(AppContext& ctx, QWidget* parent = nullptr);

    // The row shown, as WatchlistChart::show_row takes it. Both invalid: nothing is shown and nothing is held.
    // finished_minutes: the chart behind the tab keeps an intraday series of this symbol. The demand then asks for the
    // finished minute bars too, as the chart's did: dropped and asked for again they'd leave a gap nothing fills, and on IB
    // cost a paced history request each time.
    void show_row(const Instrument& row, const Instrument& target, bool finished_minutes = false);
    const Instrument& instrument() const { return in_; }
    // The watchlist's Live: off asks for no live data.
    void set_live(bool on);
    bool holds_demand() const;
    const SymbolHeader& header() const { return *head_; }
    QString price_text() const;
    QString state_text() const;
    QString message() const;     // why the page is empty; empty when it isn't

protected:
    void showEvent(QShowEvent* e) override;
    void hideEvent(QHideEvent* e) override;

private:
    void update_demand();
    void update_state();
    void show_price(double last);

    SymbolHeader* head_;
    QLabel* price_;
    QLabel* state_;
    QLabel* message_;
    SymbolFeed* feed_;
    Instrument in_;
    bool finished_minutes_{false};
    bool live_{true};
    bool muted_{false};  // the symbol shown is switched off in the Live symbols panel
    QTimer market_clock_;  // the market opening and closing; runs only on screen
};

}  // namespace swa::ui
