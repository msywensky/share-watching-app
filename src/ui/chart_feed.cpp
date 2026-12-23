// SPDX-License-Identifier: Apache-2.0
#include "ui/chart_feed.hpp"

#include <QDateTime>

#include <cmath>

#include "chart/chart_view.hpp"
#include "market/market.hpp"
#include "ui/app_context.hpp"

namespace swa::ui {

ChartFeed::ChartFeed(AppContext& ctx, chart::ChartView* view, QObject* parent) : QObject(parent), ctx_(ctx), view_(view) {
    if (ctx_.hub)
        muted_sub_ = ctx_.hub->subscribe(hub::LiveMutedTopic{}, this, [this](const QStringList& names) {
            muted_names_ = names;
            Q_EMIT muted_changed();
        });
    repaint_.setSingleShot(true);
    repaint_.setInterval(33);  // charts repaint at most ~30 Hz (design §4.4)
    connect(&repaint_, &QTimer::timeout, this, [this] {
        if (open_) view_->set_series(ctx_.history->snapshot(key_), true);
        view_->invalidate();
        Q_EMIT repainted();
    });
    if (ctx_.history) {
        connect(ctx_.history, &history::HistoryService::series_updated, this, &ChartFeed::on_series);
        connect(ctx_.history, &history::HistoryService::series_live, this, [this](const SeriesKey& k) {
            if (open_ && k == key_ && !repaint_.isActive()) repaint_.start();
        });
        connect(ctx_.history, &history::HistoryService::fetch_failed, this, [this](const SeriesKey& k, const QString& msg) {
            if (!open_ || !(k == key_)) return;
            error_ = msg;
            update_empty_hint();
            Q_EMIT fetch_failed(msg);
        });
    }
}

QString ChartFeed::title() const { return header_title ? header_title() : in_.display_name(); }

BarSeriesPtr ChartFeed::snapshot() const { return open_ ? ctx_.history->snapshot(key_) : BarSeriesPtr{}; }

void ChartFeed::open(const Instrument& in, Interval iv, SessionMode session) {
    if (open_) close(in.id == in_.id);  // one series at a time: the history's reference to the last one is released
    // Another symbol starts without the last one's feed state ("Live", "Snapshots"), until its own status arrives.
    if (in.id != in_.id) feed_state_.clear();
    in_ = in;
    iv_ = iv;
    session_ = session;
    error_.clear();
    update_empty_hint();
    key_ = SeriesKey{in_.id, iv_, interval_intraday(iv_) ? session_ : SessionMode::Regular};
    open_ = true;
    auto snap = ctx_.history->open(key_);
    view_->set_series(snap, false);
    view_->set_header(title(), in_.currency, iv_, snap && last_real(snap->bars) ? auto_decimals(last_real(snap->bars)->c) : 2);
    view_->set_price_converter(nullptr);
    // The legend's day's change: trading dates from the market calendar, and the quote's previous close (what the
    // watchlist's Chg % uses) for the session of its latest price.
    if (ctx_.calendar)
        view_->set_trading_date([cal = ctx_.calendar, ex = in_.exchange](Millis t) { return cal->trading_date(ex, t); });
    else
        view_->set_trading_date(nullptr);
    view_->set_previous_close({}, kNaN);
    view_->set_extended_price({});
    if (ctx_.hub && ctx_.quotes) {
        quote_hold_ = ctx_.quotes->hold(in_);
        quote_sub_ = ctx_.hub->subscribe(hub::SnapshotTopic{in_.id}, this, [this](const hub::QuoteSnapshot& q) { apply_quote(q); },
                                         hub::Throttle::latest(250));
        // A quote already held (another window's, or this one's before RTH/ETH or the interval changed) shows at once.
        if (const auto q = ctx_.quotes->snapshot(in_.id)) apply_quote(*q);
    }
    if (ctx_.hub)
        feed_sub_ = ctx_.hub->subscribe(hub::FeedStatusTopic{in_.id}, this, [this](const hub::FeedStatus& f) {
            feed_state_ = f.state == "live" ? QString("Live") : f.state == "snapshot" ? QString("Snapshots")
                          : f.state == "demo" ? QString("Demo feed") : f.state == "off" ? QString() : f.state;
            Q_EMIT feed_state_changed();
        });
}

void ChartFeed::close(bool keep_quote) {
    if (open_) ctx_.history->close(key_);
    open_ = false;
    quote_sub_.reset();
    if (!keep_quote) quote_hold_.release();  // else open() takes a new hold before this one goes
    view_->set_previous_close({}, kNaN);
    view_->set_extended_price({});
}

void ChartFeed::refresh() {
    if (open_) view_->set_series(ctx_.history->snapshot(key_), true);
}

void ChartFeed::refresh_header() {
    if (!in_.valid() || !open_) return;
    auto snap = ctx_.history->snapshot(key_);
    view_->set_header(title(), in_.currency, iv_, snap && last_real(snap->bars) ? auto_decimals(last_real(snap->bars)->c) : 2);
}

void ChartFeed::reload() {
    if (open_) ctx_.history->reload(key_);
}

void ChartFeed::extend_back() {
    if (open_) ctx_.history->extend_back(key_);
}

void ChartFeed::request_repaint() {
    if (!repaint_.isActive()) repaint_.start();
}

void ChartFeed::apply_quote(const hub::QuoteSnapshot& q) {
    const QDate session = q.time > 0 && ctx_.calendar ? ctx_.calendar->trading_date(in_.exchange, q.time) : QDate();
    view_->set_previous_close(session, q.previous_close);
    chart::ExtendedPrice e;
    if (ctx_.calendar && std::isfinite(q.last) && q.time > 0) {
        // By the time of the last trade, not the clock: Friday's after-hours price stays until Monday's first trade.
        const auto phase = ctx_.calendar->session_phase(in_.exchange, q.time);
        if (phase == market::SessionPhase::PreMarket || phase == market::SessionPhase::AfterHours) {
            e.phase = phase == market::SessionPhase::PreMarket ? chart::ExtendedPhase::Pre : chart::ExtendedPhase::Post;
            e.price = q.last;
            e.time = q.time;
            e.on_chart = interval_intraday(iv_) && session_ == SessionMode::Extended;
        }
    }
    view_->set_extended_price(e);
}

void ChartFeed::update_empty_hint() {
    // Why an empty chart is empty, in the order the causes are checked.
    QString hint;
    if (in_.valid() && ctx_.demo && !in_.synthetic)
        hint = "Demo mode has data for the demo symbols only (DEMO1, DEMO2, DEMOETF). Real prices come from "
               "Interactive Brokers or Alpaca, which later versions connect.";
    else if (in_.valid() && !ctx_.demo && !(ctx_.history && ctx_.history->provider()))
        hint = "No data provider is connected, so only prices already in the cache are shown.";
    else if (!error_.isEmpty())
        hint = "Prices could not be loaded: " + error_;
    view_->set_empty_hint(hint);
}

void ChartFeed::on_series(const SeriesKey& k, bool revised) {
    if (!open_ || !(k == key_)) return;
    auto snap = ctx_.history->snapshot(k);
    view_->set_series(snap, true);
    bool recovered = false;
    if (!error_.isEmpty() && snap && last_real(snap->bars)) {  // loaded after all (e.g. the provider connected)
        error_.clear();
        update_empty_hint();
        recovered = true;
    }
    if (snap && !snap->bars.isEmpty())
        view_->set_header(title(), in_.currency, iv_, auto_decimals(last_real(snap->bars) ? last_real(snap->bars)->c : 1.0));
    Q_EMIT series_changed(revised, recovered);
}

void ChartFeed::update_demand(const Instrument& in, Interval iv, bool wanted, int extra_channels) {
    if (!ctx_.hub || !in.valid() || !wanted) {
        demand_.reset();  // off, switched off in Live symbols, or hidden: no demand
        demand_key_ = {0, 0};
        return;
    }
    // Chart windows have priority Chart (design §5.3); intraday charts also want finished minute bars.
    const int channels = hub::TradesChannel | hub::SessionBarChannel | (interval_intraday(iv) ? hub::FinalBarsChannel : 0) | extra_channels;
    // An unchanged demand keeps its subscription, so showing and hiding the Trade history view doesn't drop and re-add it.
    if (demand_.active() && demand_key_ == qMakePair(in.id, channels)) return;
    demand_ = ctx_.hub->subscribe(hub::TradeTopic{in.id}, this, [](const hub::TradeEvent&) {}, hub::Throttle::latest(1000),
                                  hub::ChartDemand, channels);
    demand_key_ = qMakePair(in.id, channels);
}

void ChartFeed::set_live_user(const QString& name) { setProperty("swaLiveUser", name); }

QStringList ChartFeed::badges(const Instrument& in, SessionMode session, bool live, bool muted) const {
    QStringList b;
    if (in.synthetic) b << "DEMO DATA (synthetic)";
    // The market state comes first: a live stream slot says nothing about whether anything trades.
    const bool closed = in.valid() && !in.synthetic && ctx_.calendar &&
                        !ctx_.calendar->is_open(in.exchange, QDateTime::currentMSecsSinceEpoch(), session).value_or(true);
    if (closed) b << "Market closed";
    else if (!live) b << "Live off";
    else if (muted) b << "Live off (Live symbols)";
    else if (!feed_state_.isEmpty()) b << feed_state_;
    return b;
}

}  // namespace swa::ui
