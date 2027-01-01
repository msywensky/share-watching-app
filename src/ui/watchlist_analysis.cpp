// SPDX-License-Identifier: Apache-2.0
#include "ui/watchlist_analysis.hpp"

#include <QDateTime>
#include <QHBoxLayout>
#include <QLabel>
#include <QScrollArea>
#include <QScrollBar>
#include <QVBoxLayout>

#include <cmath>

#include "base/format.hpp"
#include "market/market.hpp"
#include "ui/analysis_feed.hpp"
#include "ui/analysis_widgets.hpp"
#include "ui/app_context.hpp"
#include "ui/elided_label.hpp"
#include "ui/pnl_style.hpp"
#include "ui/symbol_feed.hpp"
#include "ui/symbol_header.hpp"

namespace swa::ui {

namespace {
void set_text(QLabel* l, const QString& text) {
    if (l->text() != text) l->setText(text);
}
}  // namespace

WatchlistAnalysis::WatchlistAnalysis(AppContext& ctx, QWidget* parent) : QWidget(parent), ctx_(ctx) {
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    head_ = new SymbolHeader(this);
    price_ = new QLabel(head_);
    state_ = new ElidedLabel(head_);  // shortened once the name has gone: the page never makes the watchlist wider
    state_->setForegroundRole(QPalette::PlaceholderText);
    head_->add(price_);
    head_->add(state_);
    v->addWidget(head_);
    message_ = new QLabel(this);
    message_->setAlignment(Qt::AlignCenter);
    message_->setWordWrap(true);
    message_->setForegroundRole(QPalette::PlaceholderText);
    message_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    v->addWidget(message_, 1);

    scroll_ = new QScrollArea(this);
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll_->setWidgetResizable(true);
    auto* page = new QWidget(scroll_);
    auto* b = new QVBoxLayout(page);
    b->setContentsMargins(8, 2, 8, 8);
    b->setSpacing(0);
    problem_ = new QLabel(page);
    problem_->setWordWrap(true);
    problem_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
    problem_->hide();
    b->addWidget(problem_);
    // A section's heading: its name, and at the right a dimmed text of its own.
    auto section = [&](const QString& name) {
        auto* row = new QHBoxLayout;
        row->setContentsMargins(0, 8, 0, 3);
        auto* title = new ElidedLabel(name, page);
        QFont bold = title->font();
        bold.setBold(true);
        title->setFont(bold);
        auto* right = new QLabel(page);
        right->setForegroundRole(QPalette::PlaceholderText);
        row->addWidget(title, 1);
        row->addWidget(right);
        b->addLayout(row);
        return std::pair<QLabel*, QLabel*>{title, right};
    };
    auto add = [&](ReadingRow*& r, bool with_bar = false) { b->addWidget(r = new ReadingRow(with_bar, page)); };
    trend_head_ = section("Trend").second;
    b->addWidget(trend_ = new TrendStrip(page));
    b->addSpacing(3);
    add(hourly_);
    add(daily_);
    std::tie(today_head_, today_time_) = section("Today");
    add(vwap_);
    add(move_);
    add(pace_);
    add(range_, true);
    add(volume_);
    levels_link_ = section("Key levels").second;
    levels_link_->setTextInteractionFlags(Qt::LinksAccessibleByMouse | Qt::LinksAccessibleByKeyboard);
    levels_link_->setFocusPolicy(Qt::TabFocus);
    connect(levels_link_, &QLabel::linkActivated, this, [this] {
        set_levels_all(!levels_all_);
        Q_EMIT state_changed();
    });
    b->addWidget(levels_ = new LevelsTable(page));
    levels_notes_ = new QLabel(page);
    levels_notes_->setWordWrap(true);
    levels_notes_->setForegroundRole(QPalette::PlaceholderText);
    levels_notes_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
    b->addWidget(levels_notes_);
    b->addStretch(1);
    scroll_->setWidget(page);
    v->addWidget(scroll_, 1);

    feed_ = new SymbolFeed(ctx, this);
    feed_->set_live_user("Watchlist analysis");  // named in the Live symbols panel
    connect(feed_, &SymbolFeed::quote_changed, this, &WatchlistAnalysis::show_quote);
    connect(feed_, &SymbolFeed::feed_state_changed, this, [this] {
        data_->set_streaming(feed_->streaming());
        update_state();
    });
    connect(feed_, &SymbolFeed::muted_changed, this, [this] {
        const bool m = feed_->muted(in_);
        if (m == muted_) return;
        muted_ = m;
        update_demand();
        update_state();
    });
    data_ = new AnalysisFeed(ctx, this);
    connect(data_, &AnalysisFeed::changed, this, [this] {
        update_problem();
        show_readings();
    });
    minutes_wait_.setSingleShot(true);
    minutes_wait_.setInterval(kMinuteBarsDelayMs);
    connect(&minutes_wait_, &QTimer::timeout, this, [this] {
        finished_minutes_ = true;
        update_demand();
    });
    market_clock_.setInterval(30000);
    connect(&market_clock_, &QTimer::timeout, this, [this] {
        update_state();
        show_heading();  // midnight
    });
    show_row({}, {});
}

bool WatchlistAnalysis::holds_demand() const { return feed_->holds_demand(); }

QString WatchlistAnalysis::price_text() const { return price_->text(); }
QString WatchlistAnalysis::state_text() const { return state_->text(); }
QString WatchlistAnalysis::message() const { return message_->text(); }
QString WatchlistAnalysis::problem() const { return problem_->text(); }
QString WatchlistAnalysis::trend_text() const { return trend_head_->text(); }
QString WatchlistAnalysis::today_text() const { return (today_head_->text() + " " + today_time_->text()).trimmed(); }
QVector<ReadingText> WatchlistAnalysis::rows() const {
    QVector<ReadingText> out;
    for (const auto* r : {hourly_, daily_, vwap_, move_, pace_, range_, volume_}) out << r->text();
    return out;
}
QString WatchlistAnalysis::levels_link() const { return levels_link_->text(); }
QString WatchlistAnalysis::levels_notes() const { return levels_notes_->text(); }

void WatchlistAnalysis::show_row(const Instrument& row, const Instrument& target, bool finished_minutes) {
    const bool same = target.valid() && in_.valid() && target.id == in_.id;
    in_ = target;
    head_->show_row(row, target);
    if (same) {  // e.g. an option row of the same underlying
        finished_minutes_ = finished_minutes_ || finished_minutes;
        return update_demand();  // kept while the channels are the same
    }
    finished_minutes_ = finished_minutes;
    zone_ = ctx_.calendar && in_.valid() ? ctx_.calendar->zone(ctx_.calendar->sessions(in_.exchange).timezone) : nullptr;
    minutes_wait_.stop();
    data_->clear();
    clear_price();
    if (in_.valid()) {
        feed_->open(in_);  // a price already held shows at once
        message_->clear();
    } else {
        feed_->close();
        message_->setText(SymbolHeader::empty_reason(row, "analysis"));
    }
    message_->setVisible(!in_.valid());
    scroll_->setVisible(in_.valid());
    scroll_->verticalScrollBar()->setValue(0);
    muted_ = feed_->muted(in_);
    if (isVisible()) start_data();
    update_demand();
    update_state();
    update_problem();
    show_readings();
}

void WatchlistAnalysis::set_live(bool on) {
    if (on == live_) return;
    live_ = on;
    update_demand();
    update_state();
}

void WatchlistAnalysis::set_levels_all(bool on) {
    if (on == levels_all_) return;
    levels_all_ = on;
    show_priced();
}

void WatchlistAnalysis::update_demand() {
    // The Chart tab's demand (0025 E9), its finished minute bars after the wait.
    const int channels = hub::TradesChannel | hub::SessionBarChannel | (finished_minutes_ ? hub::FinalBarsChannel : 0);
    feed_->update_demand(in_, live_ && !muted_ && isVisible(), channels);
    data_->set_streaming(feed_->streaming());
}

void WatchlistAnalysis::start_data() {
    data_->start(in_);
    data_->set_price(last_);  // start() forgets another symbol's, and with it one already told for this
    if (in_.valid() && !finished_minutes_) minutes_wait_.start();
}

void WatchlistAnalysis::clear_price() {
    last_ = kNaN;
    last_time_ = 0;
    price_->clear();
}

void WatchlistAnalysis::show_quote(const hub::QuoteSnapshot& q) {
    if (!std::isfinite(q.last)) return;
    const bool moved = q.last != last_;
    last_ = q.last;
    last_time_ = q.time;
    data_->set_price(last_);
    if (!live_ || muted_) update_state();  // it names the price's time
    if (!moved) return;
    set_text(price_, fmt::price(last_, auto_decimals(last_)));
    show_priced();
}

void WatchlistAnalysis::update_state() {
    QString text;
    if (in_.valid()) {
        QStringList parts = feed_->badges(in_, SessionMode::Regular, live_, muted_);
        // Not followed: when the price is from.
        if ((!live_ || muted_) && last_time_ > 0) parts << time_text(last_time_, data_->clock(), zone_.get());
        text = parts.join(" · ");
    }
    if (text == state_->text()) return;
    state_->setText(text);
    state_->setToolTip(text);
}

void WatchlistAnalysis::update_problem() {
    const QString text = in_.valid() ? feed_->problem(in_, data_->failed() ? data_->error() : QString()) : QString();
    set_text(problem_, text);
    problem_->setVisible(!text.isEmpty());
}

AnalysisView WatchlistAnalysis::view() const {
    AnalysisView v;
    v.readings = data_->readings();
    v.price = std::isfinite(last_) ? last_ : v.readings ? v.readings->price : kNaN;
    v.failed = data_->failed() && !data_->waiting();
    v.narrow = narrow_;
    v.now = data_->clock();
    v.zone = zone_;
    return v;
}

void WatchlistAnalysis::show_heading() {
    const auto v = view();
    set_text(today_head_, today_heading(v));
    set_text(today_time_, as_of_text(v));
}

void WatchlistAnalysis::show_readings() {
    const auto v = view();
    set_text(trend_head_, trend_summary(v));
    trend_->set_cells(trend_cells(v));
    hourly_->set(hourly_text(v));
    daily_->set(daily_text(v));
    show_heading();
    move_->set(move_text(v));
    pace_->set(pace_text(v));
    range_->set(range_text(v));
    volume_->set(volume_text(v));
    show_priced();
}

void WatchlistAnalysis::show_priced() {
    const auto v = view();
    vwap_->set(vwap_text(v));
    const auto l = levels_text(v, levels_all_);
    levels_->set(l.rows, narrow_);
    const QString link = l.hidden == 0 ? QString() : levels_all_ ? QString("Show nearest") : QString("Show all %1").arg(l.total);
    set_text(levels_link_, !link.isEmpty() ? "<a href=\"levels\">" + link + "</a>" : v.readings || v.failed ? QString() : "Loading…");
    set_text(levels_notes_, l.notes.join('\n'));
    levels_notes_->setVisible(!l.notes.isEmpty());
}

void WatchlistAnalysis::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    market_clock_.start();
    start_data();
    update_demand();
    update_state();
    update_problem();
    show_readings();  // kept from before, perhaps another day's
}

void WatchlistAnalysis::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    market_clock_.stop();
    minutes_wait_.stop();
    data_->stop();
    update_demand();  // hidden: no demand at once
}

void WatchlistAnalysis::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    const bool narrow = width() < 48 * fontMetrics().averageCharWidth();
    if (narrow == narrow_) return;
    narrow_ = narrow;
    show_readings();
}

}  // namespace swa::ui
