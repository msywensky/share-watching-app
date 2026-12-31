// SPDX-License-Identifier: Apache-2.0
// swa_ui: the area below the watchlist's table (watchlist analysis plan WA2, decision 0025): a tab bar over the Chart tab
// (WatchlistChart, decision 0022) and the Analysis tab. Both show the watchlist's current row, and only the tab on screen
// loads it or asks for live data (E9): the chart keeps its series behind the other tab until the row changes, and the
// Analysis page holds nothing when hidden.
#pragma once

#include <QWidget>

#include "base/types.hpp"

class QStackedWidget;
class QTabBar;

namespace swa::ui {

struct AppContext;
class WatchlistAnalysis;
class WatchlistChart;

class WatchlistDetails : public QWidget {
    Q_OBJECT
public:
    enum class Tab { Chart, Analysis };  // the tab bar's order

    explicit WatchlistDetails(AppContext& ctx, QWidget* parent = nullptr);

    WatchlistChart* chart() const { return chart_; }
    WatchlistAnalysis* analysis() const { return analysis_; }
    QTabBar* tab_bar() const { return tabs_; }

    // Until WA3 the app shows neither the Analysis tab nor the tab bar: tests and --watchlist-analysis switch them on.
    void set_analysis_available(bool on);
    // The tab bar's height, which is added to the height kept for the page (E15); 0 while it isn't shown.
    int bar_height() const;

    Tab tab() const { return tab_; }
    void set_tab(Tab t);  // shows the current row in it; Chart while the Analysis tab isn't available
    // A workspace's tab: shown without loading anything. The row the panel shows next is loaded, once.
    void restore_tab(Tab t);

    // On: the tab on screen shows the row. Off: neither holds anything.
    void set_on(bool on);
    // The row, as WatchlistChart::show_row takes it.
    void show_row(const Instrument& row, const Instrument& target);
    void set_live(bool on);  // the watchlist's Live

Q_SIGNALS:
    // The tab is about to load the row it has: a newer row still waiting for its delay is given now, so only that one loads.
    void row_needed();
    void tab_changed();  // chosen by the user or set_tab (saved with the workspace)

private:
    bool switch_page(Tab t);  // false: already there
    void load();              // the row into the tab on screen

    QTabBar* tabs_;
    QStackedWidget* pages_;
    WatchlistChart* chart_;
    WatchlistAnalysis* analysis_;
    Tab tab_{Tab::Chart};
    bool available_{false};
    bool on_{false};
    Instrument row_;
    Instrument target_;
};

}  // namespace swa::ui
