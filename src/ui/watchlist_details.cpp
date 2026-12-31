// SPDX-License-Identifier: Apache-2.0
#include "ui/watchlist_details.hpp"

#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTabBar>
#include <QVBoxLayout>

#include "ui/watchlist_analysis.hpp"
#include "ui/watchlist_chart.hpp"

namespace swa::ui {

WatchlistDetails::WatchlistDetails(AppContext& ctx, QWidget* parent) : QWidget(parent) {
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    tabs_ = new QTabBar(this);
    tabs_->setDrawBase(false);
    tabs_->setExpanding(false);
    tabs_->addTab("Chart");
    tabs_->addTab("Analysis");
    tabs_->hide();
    v->addWidget(tabs_);
    pages_ = new QStackedWidget(this);
    chart_ = new WatchlistChart(ctx, pages_);
    analysis_ = new WatchlistAnalysis(ctx, pages_);
    pages_->addWidget(chart_);
    pages_->addWidget(analysis_);
    v->addWidget(pages_, 1);
    connect(tabs_, &QTabBar::currentChanged, this, [this](int i) { set_tab(Tab(i)); });
}

void WatchlistDetails::set_analysis_available(bool on) {
    if (on == available_) return;
    available_ = on;
    tabs_->setVisible(on);
    if (!on) set_tab(Tab::Chart);
}

int WatchlistDetails::bar_height() const { return available_ ? tabs_->sizeHint().height() : 0; }

bool WatchlistDetails::switch_page(Tab t) {
    if (!available_) t = Tab::Chart;
    if (t == tab_) return false;
    tab_ = t;
    const QSignalBlocker block(tabs_);
    tabs_->setCurrentIndex(int(t));
    return true;
}

void WatchlistDetails::set_tab(Tab t) {
    if (!switch_page(t)) return;
    Q_EMIT row_needed();
    load();  // before it is shown: the demand comes with the show, for this row
    pages_->setCurrentIndex(int(tab_));
    if (tab_ != Tab::Analysis) analysis_->show_row({}, {});
    Q_EMIT tab_changed();
}

void WatchlistDetails::restore_tab(Tab t) {
    if (!switch_page(t)) return;
    pages_->setCurrentIndex(int(tab_));
    if (tab_ != Tab::Analysis) analysis_->show_row({}, {});
}

void WatchlistDetails::set_on(bool on) {
    on_ = on;
    if (on) return load();
    chart_->set_on(false);
    analysis_->show_row({}, {});
}

void WatchlistDetails::show_row(const Instrument& row, const Instrument& target) {
    row_ = row;
    target_ = target;
    load();
}

void WatchlistDetails::load() {
    if (tab_ == Tab::Chart) {
        chart_->show_row(row_, target_);  // the row first: switching on then opens one series, for it
        if (on_) chart_->set_on(true);    // reads the default setup the first time only (0022 D5)
        return;
    }
    if (!on_) return;
    const bool charted = chart_->instrument().id == target_.id;
    // The same symbol: the live channels stay as the chart had them, so the switch restarts no stream.
    analysis_->show_row(row_, target_, charted && chart_->wants_finished_minutes());
    // Another symbol: the chart lets go of the old one's series and studies, and keeps its setup.
    if (!charted) chart_->show_row({}, {});
}

void WatchlistDetails::set_live(bool on) {
    chart_->set_live(on);
    analysis_->set_live(on);
}

}  // namespace swa::ui
