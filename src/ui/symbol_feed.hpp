// SPDX-License-Identifier: Apache-2.0
// swa_ui: what a widget showing one symbol needs from the live side (watchlist analysis plan WA2, decision 0025): the
// quote's hold and snapshots, the feed status, whether Live symbols has switched the symbol off, the market-state badges
// and the live demand. ChartFeed is built on it, and the watchlist's Analysis page uses it without a chart.
#pragma once

#include <QObject>
#include <QPair>
#include <QStringList>

#include "base/types.hpp"
#include "history/history.hpp"
#include "hub/hub.hpp"

namespace swa::ui {

struct AppContext;

class SymbolFeed : public QObject {
    Q_OBJECT
public:
    explicit SymbolFeed(AppContext& ctx, QObject* parent = nullptr);

    // Holds the quote of `in` and follows its feed status (another instrument starts with none, until its own arrives). A
    // quote already held arrives at once, inside the call. It asks for no live data: the owner calls update_demand.
    void open(const Instrument& in);
    // keep_quote: the same instrument opens again at once, so the quote hold stays and its snapshot isn't lost. The feed
    // status and the live demand are kept until the next open() or update_demand().
    void close(bool keep_quote = false);
    const Instrument& instrument() const { return in_; }  // of the last open()

    // Live demand (design §5.3): Chart priority for `in` with `channels`. None unless `wanted` (the owner's Live on, the
    // symbol not switched off in Live symbols, and the owner on screen) and `in` is valid. An unchanged demand keeps its
    // subscription, so showing and hiding a view doesn't drop and re-add it.
    void update_demand(const Instrument& in, bool wanted, int channels);
    bool holds_demand() const { return demand_.active(); }
    // Live minutes of the open symbol are arriving for this owner: a demand, and a feed that streams (not one that only
    // takes snapshots, is delayed or has lost its connection).
    bool streaming() const { return holds_demand() && streaming_; }
    // How the Live symbols panel names this demand.
    void set_live_user(const QString& name);

    // Switched off in the Live symbols panel (the latest LiveMutedTopic list). The owner keeps the answer for its own
    // symbol and acts when muted_changed() changes it.
    bool muted(const Instrument& in) const { return in.valid() && muted_names_.contains(in.symbol()); }
    // The badges for `in` and `session`: "DEMO DATA (synthetic)", then the market state first ("Market closed"), else
    // "Live off" when not `live`, else "Live off (Live symbols)" when `muted`, else the feed state ("Live", "Snapshots",
    // "Demo feed", ...).
    QStringList badges(const Instrument& in, SessionMode session, bool live, bool muted) const;
    // Why prices of `in` are missing, in the order the causes are checked: demo mode, no provider, or `error`, what the last
    // failed request said. Empty: no reason.
    QString problem(const Instrument& in, const QString& error) const;

Q_SIGNALS:
    void quote_changed(const swa::hub::QuoteSnapshot& q);  // the open symbol's, at most every 250 ms
    void feed_state_changed();                             // the open symbol's feed status
    void muted_changed();                                  // the Live symbols panel's list changed (muted() may answer otherwise)

private:
    AppContext& ctx_;
    Instrument in_;
    history::QuoteWatch quote_hold_;
    hub::Subscription quote_sub_;
    hub::Subscription feed_sub_;
    QString feed_state_;
    bool streaming_{false};  // the feed's side of streaming()
    hub::Subscription muted_sub_;
    QStringList muted_names_;
    hub::Subscription demand_;
    QPair<InstrumentId, int> demand_key_{0, 0};  // what demand_ asks for: kept while unchanged
};

}  // namespace swa::ui
