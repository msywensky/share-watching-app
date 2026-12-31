// SPDX-License-Identifier: Apache-2.0
#include "ui/chart_feed.hpp"

#include <cmath>

#include "chart/chart_view.hpp"
#include "market/market.hpp"
#include "ui/app_context.hpp"

namespace swa::ui {

ChartFeed::ChartFeed(AppContext& ctx, chart::ChartView* view, QObject* parent) : QObject(parent), ctx_(ctx), view_(view), symbol_(new SymbolFeed(ctx, this)) {
    connect(symbol_, &SymbolFeed::quote_changed, this, &ChartFeed::apply_quote);
    connect(symbol_, &SymbolFeed::feed_state_changed, this, &ChartFeed::feed_state_changed);
    connect(symbol_, &SymbolFeed::muted_changed, this, &ChartFeed::muted_changed);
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
    symbol_->open(in_);  // a quote already held shows at once
}

void ChartFeed::close(bool keep_quote) {
    if (open_) ctx_.history->close(key_);
    open_ = false;
    symbol_->close(keep_quote);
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
    // Chart windows have priority Chart (design §5.3); intraday charts also want finished minute bars.
    const int channels = hub::TradesChannel | hub::SessionBarChannel | (interval_intraday(iv) ? hub::FinalBarsChannel : 0) | extra_channels;
    symbol_->update_demand(in, wanted, channels);
}

}  // namespace swa::ui
