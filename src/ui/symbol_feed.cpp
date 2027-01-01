// SPDX-License-Identifier: Apache-2.0
#include "ui/symbol_feed.hpp"

#include <QDateTime>

#include "market/market.hpp"
#include "ui/app_context.hpp"

namespace swa::ui {

SymbolFeed::SymbolFeed(AppContext& ctx, QObject* parent) : QObject(parent), ctx_(ctx) {
    if (ctx_.hub)
        muted_sub_ = ctx_.hub->subscribe(hub::LiveMutedTopic{}, this, [this](const QStringList& names) {
            muted_names_ = names;
            Q_EMIT muted_changed();
        });
}

void SymbolFeed::open(const Instrument& in) {
    // Another symbol starts without the last one's feed state ("Live", "Snapshots"), until its own status arrives.
    if (in.id != in_.id) {
        feed_state_.clear();
        streaming_ = false;
    }
    in_ = in;
    if (ctx_.hub && ctx_.quotes) {
        quote_hold_ = ctx_.quotes->hold(in_);
        quote_sub_ = ctx_.hub->subscribe(hub::SnapshotTopic{in_.id}, this, [this](const hub::QuoteSnapshot& q) { Q_EMIT quote_changed(q); },
                                         hub::Throttle::latest(250));
        // A quote already held (another window's, or this one's before RTH/ETH or the interval changed) shows at once.
        if (const auto q = ctx_.quotes->snapshot(in_.id)) Q_EMIT quote_changed(*q);
    }
    if (ctx_.hub)
        feed_sub_ = ctx_.hub->subscribe(hub::FeedStatusTopic{in_.id}, this, [this](const hub::FeedStatus& f) {
            streaming_ = f.state == "live" || f.state == "demo";  // as HistoryService takes it
            feed_state_ = f.state == "live" ? QString("Live") : f.state == "snapshot" ? QString("Snapshots")
                          : f.state == "demo" ? QString("Demo feed") : f.state == "off" ? QString() : f.state;
            Q_EMIT feed_state_changed();
        });
}

void SymbolFeed::close(bool keep_quote) {
    quote_sub_.reset();
    if (!keep_quote) quote_hold_.release();  // else open() takes a new hold before this one goes
}

void SymbolFeed::update_demand(const Instrument& in, bool wanted, int channels) {
    if (!ctx_.hub || !in.valid() || !wanted) {
        demand_.reset();  // off, switched off in Live symbols, or hidden: no demand
        demand_key_ = {0, 0};
        return;
    }
    // An unchanged demand keeps its subscription, so showing and hiding the Trade history view doesn't drop and re-add it.
    if (demand_.active() && demand_key_ == qMakePair(in.id, channels)) return;
    demand_ = ctx_.hub->subscribe(hub::TradeTopic{in.id}, this, [](const hub::TradeEvent&) {}, hub::Throttle::latest(1000),
                                  hub::ChartDemand, channels);
    demand_key_ = qMakePair(in.id, channels);
}

void SymbolFeed::set_live_user(const QString& name) { setProperty("swaLiveUser", name); }

QStringList SymbolFeed::badges(const Instrument& in, SessionMode session, bool live, bool muted) const {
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

QString SymbolFeed::problem(const Instrument& in, const QString& error) const {
    if (in.valid() && ctx_.demo && !in.synthetic)
        return "Demo mode has data for the demo symbols only (DEMO1, DEMO2, DEMOETF). Real prices come from "
               "Interactive Brokers or Alpaca, which later versions connect.";
    if (in.valid() && !ctx_.demo && !(ctx_.history && ctx_.history->provider()))
        return "No data provider is connected, so only prices already in the cache are shown.";
    return error.isEmpty() ? QString() : "Prices could not be loaded: " + error;
}

}  // namespace swa::ui
