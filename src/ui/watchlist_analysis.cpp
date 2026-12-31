// SPDX-License-Identifier: Apache-2.0
#include "ui/watchlist_analysis.hpp"

#include <QLabel>
#include <QVBoxLayout>

#include <cmath>

#include "base/format.hpp"
#include "ui/app_context.hpp"
#include "ui/elided_label.hpp"
#include "ui/symbol_feed.hpp"
#include "ui/symbol_header.hpp"

namespace swa::ui {

WatchlistAnalysis::WatchlistAnalysis(AppContext& ctx, QWidget* parent) : QWidget(parent) {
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

    feed_ = new SymbolFeed(ctx, this);
    feed_->set_live_user("Watchlist analysis");  // named in the Live symbols panel
    connect(feed_, &SymbolFeed::quote_changed, this, [this](const hub::QuoteSnapshot& q) { show_price(q.last); });
    connect(feed_, &SymbolFeed::feed_state_changed, this, &WatchlistAnalysis::update_state);
    connect(feed_, &SymbolFeed::muted_changed, this, [this] {
        const bool m = feed_->muted(in_);
        if (m == muted_) return;
        muted_ = m;
        update_demand();
        update_state();
    });
    market_clock_.setInterval(30000);
    connect(&market_clock_, &QTimer::timeout, this, &WatchlistAnalysis::update_state);
    show_row({}, {});
}

bool WatchlistAnalysis::holds_demand() const { return feed_->holds_demand(); }

QString WatchlistAnalysis::price_text() const { return price_->text(); }

QString WatchlistAnalysis::state_text() const { return state_->text(); }

QString WatchlistAnalysis::message() const { return message_->text(); }

void WatchlistAnalysis::show_row(const Instrument& row, const Instrument& target, bool finished_minutes) {
    const bool same = target.valid() && in_.valid() && target.id == in_.id;
    in_ = target;
    finished_minutes_ = finished_minutes;
    head_->show_row(row, target);
    if (same) return update_demand();  // e.g. an option row of the same underlying: kept while the channels are the same
    show_price(kNaN);
    if (in_.valid()) {
        feed_->open(in_);  // a price already held shows at once
        message_->clear();
    } else {
        feed_->close();
        message_->setText(SymbolHeader::empty_reason(row, "analysis"));
    }
    muted_ = feed_->muted(in_);
    update_demand();
    update_state();
}

void WatchlistAnalysis::set_live(bool on) {
    if (on == live_) return;
    live_ = on;
    update_demand();
    update_state();
}

void WatchlistAnalysis::update_demand() {
    // The Chart tab's demand (0025 E9). For a symbol the chart doesn't hold, the finished minute bars come with the readings
    // (WA3).
    const int channels = hub::TradesChannel | hub::SessionBarChannel | (finished_minutes_ ? hub::FinalBarsChannel : 0);
    feed_->update_demand(in_, live_ && !muted_ && isVisible(), channels);
}

void WatchlistAnalysis::show_price(double last) {
    const QString text = std::isfinite(last) ? fmt::price(last, auto_decimals(last)) : QString();
    if (text != price_->text()) price_->setText(text);
}

void WatchlistAnalysis::update_state() {
    const QString text = in_.valid() ? feed_->badges(in_, SessionMode::Regular, live_, muted_).join(" · ") : QString();
    if (text == state_->text()) return;
    state_->setText(text);
    state_->setToolTip(text);
}

void WatchlistAnalysis::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    market_clock_.start();
    update_demand();
    update_state();
}

void WatchlistAnalysis::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    market_clock_.stop();
    update_demand();  // hidden: no demand at once
}

}  // namespace swa::ui
