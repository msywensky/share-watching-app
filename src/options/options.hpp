// SPDX-License-Identifier: Apache-2.0
// swa_options: the option chain service (docs/ib-alpaca-trading-plan.md, Phase 3 item 3). Provider
// neutral: it asks an IOptionChainProvider for expiries and contracts, stores them through
// InstrumentMaster::upsert_chain, caches contract lists per trading day by (provider, feed,
// underlying, expiry, root), and registers live demand for the visible rows (Chain, pinned) and the
// underlying (ChainUnderlying). Quotes reach the rows through OptionTickTopic only; whether a row
// streams is decided by ResourceAllocator, never here.
#pragma once

#include <QDate>
#include <QHash>
#include <QObject>
#include <QPair>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVector>

#include <functional>
#include <memory>

#include "base/inflight.hpp"
#include "hub/hub.hpp"
#include "market/market.hpp"
#include "market/providers.hpp"
#include "store/setting_keys.hpp"
#include "store/stores.hpp"

namespace swa::options {

// ---------------------------------------------------------------- expiries
// A standard monthly expiry: the third Friday of its month, or the trading day before it when that
// Friday is an exchange holiday (e.g. Good Friday). Everything else is a weekly (or other) expiry.
bool is_monthly(const QDate& expiry);
// Calendar days from `today` (the New York trading date) to the expiry date; 0 on the expiry day.
// Counting dates, not hours, keeps the count right across daylight-saving changes.
int days_to_expiry(const QDate& expiry, const QDate& today);
// "Fri 18 Dec 2026 · 14d · M" (M = monthly, W = weekly).
QString expiry_label(const QDate& expiry, const QDate& today);

// ---------------------------------------------------------------- classes and strikes
// The default option class, the one rule for every provider: the root equal to the underlying
// ticker with multiplier 100; otherwise the first standard root with multiplier 100 in the
// provider's order; never simply the alphabetically first (that would pick adjusted roots such as
// AAPL1). Empty when the spec lists no roots.
QString default_root(const market::ChainSpec& spec, const QString& underlying);
// Index of the strike closest to `price` (the lower one on a tie); -1 for an empty list or a price
// that isn't finite.
int nearest_strike(const QVector<double>& strikes, double price);
// The visible window [first, last) of `count` strikes centred on index `centre` in a list of `n`,
// shifted to stay inside the list at both ends. count <= 0 shows every strike.
QPair<int, int> strike_window(int n, int centre, int count);
// The window [first, last) of sorted `strikes` holding the `each_side` strikes below `price` and the `each_side` at or
// above it (fewer where the list ends). Every strike without a price.
QPair<int, int> strikes_around(const QVector<double>& strikes, double price, int each_side);
// Index of the first of sorted `strikes` past `price`, never at it: the lowest above it, or the highest below it. -1 when
// there is none, or without a price.
int strike_beyond(const QVector<double>& strikes, double price, bool above);

// One strike's row: the call and put (either may be missing) and their latest values.
struct ChainRow {
    double strike{kNaN};
    Instrument call, put;
    hub::OptionTick call_tick, put_tick;
    bool call_streaming{false}, put_streaming{false};
};

// Merges a tick into a row's values field by field. A field is replaced only by a valid value, and
// a snapshot value older than a streamed one never overwrites it. Returns true when anything changed.
bool merge_tick(hub::OptionTick& into, const hub::OptionTick& tick);

// ---------------------------------------------------------------- OptionChainService
// Owner: GUI thread.
class OptionChainService : public QObject {
    Q_OBJECT
public:
    using Clock = std::function<Millis()>;
    static constexpr int kExpiryDebounceMs = 250;
    static constexpr int kRecentreHoldMs = 10000;  // the price must stay more than one strike away this long
    static constexpr int kDefaultStrikes = store::keys::kDefaultChainStrikes;

    OptionChainService(hub::DataHub& hub, market::InstrumentMaster& master, market::MarketCalendar& calendar,
                       QObject* parent = nullptr, Clock clock = nullptr);
    ~OptionChainService() override;

    // A different provider (or none): a new generation; the chain is loaded again from it.
    void set_provider(market::IOptionChainProvider* p);
    market::IOptionChainProvider* provider() const { return provider_; }
    // The underlying stock. An option is replaced by its underlying.
    void set_underlying(const Instrument& in);
    // Expiry changes are debounced (kExpiryDebounceMs); flush_expiry() applies a pending one now.
    void set_expiry(const QDate& expiry);
    void flush_expiry();
    void set_root(const QString& root);
    void set_strike_count(int count);  // <= 0: all strikes
    void centre_now();                 // the Centre button
    // Live demand only while the chain is visible: false releases every demand it holds.
    void set_active(bool on);
    // Channels the rows ask for: Quotes always, Trades when Last or Volume is shown.
    void set_row_channels(std::uint8_t channels);
    // Re-centres when the price has stayed more than one strike from the centre for kRecentreHoldMs.
    // Runs on a 1 s timer; public for tests.
    void check_recentre();
    // Holds the automatic re-centre while the pointer is over the chain (Quick Trade, Q1): rows don't move between aiming
    // and clicking. The drift keeps its start, so the re-centre happens soon after the hold ends if it is still due. The
    // Centre button, a new expiry or a new strike count still re-centre.
    void hold_recentre(bool on) { recentre_held_ = on; }
    bool recentre_held() const { return recentre_held_; }

    const Instrument& underlying() const { return underlying_; }
    const market::ChainSpec& spec() const { return spec_; }
    QVector<QDate> expiries() const;  // listed and not yet expired
    QDate expiry() const { return expiry_; }
    QString root() const { return root_; }
    int strike_count() const { return strike_count_; }
    quint64 generation() const { return generation_; }
    bool active() const { return active_; }
    QVector<double> strikes() const;  // of the loaded expiry and root
    const QVector<ChainRow>& rows() const { return rows_; }
    int centre_index() const { return centre_; }  // in strikes()
    double centre_strike() const;
    double underlying_last() const { return und_last_; }
    double underlying_previous_close() const { return und_prev_; }
    int streaming() const;
    int not_streaming() const;
    QString greeks_source() const;  // "local", "broker" or empty
    QString status() const { return status_; }
    bool loading() const { return loading_; }
    int requests() const { return requests_; }  // contract-list requests this service started
    // Concurrent requests for the same key, from any chain service, share one provider call.
    static int merged_requests();
    QDate today() const;

Q_SIGNALS:
    void spec_changed();      // expiries or roots changed
    void rows_changed();      // the visible rows changed (new chain, window or centre)
    void row_updated(int row);
    void underlying_changed();
    void status_changed();

private:
    struct Contracts {
        QVector<Instrument> list;
        QHash<InstrumentId, double> oi;
        QHash<InstrumentId, QDate> oi_date;
    };
    Millis now() const;
    void load_spec();
    void load_contracts();
    void on_spec(const market::ChainSpec& spec, quint64 gen);
    void on_contracts(const Contracts& c, quint64 gen);
    void rebuild_rows();
    void resubscribe();
    void subscribe_underlying();
    void on_tick(InstrumentId id, const hub::OptionTick& t);
    void on_live_symbols(const QVector<hub::LiveSymbol>& rows);
    void set_status(const QString& s, bool loading);
    void bump();
    void clear_values();

    hub::DataHub& hub_;
    market::InstrumentMaster& master_;
    market::MarketCalendar& cal_;
    Clock clock_;
    market::IOptionChainProvider* provider_{nullptr};
    Instrument underlying_;
    market::ChainSpec spec_;
    QDate expiry_, pending_expiry_;
    QString root_;
    int strike_count_{kDefaultStrikes};
    std::uint8_t row_channels_{hub::QuotesChannel};
    bool active_{false};
    quint64 generation_{1};
    quint64 live_generation_{0};
    Contracts contracts_;
    QVector<double> strikes_;
    int centre_{-1};
    bool centred_on_price_{false};
    bool recentre_held_{false};
    Millis drift_since_{0};
    QVector<ChainRow> rows_;
    QHash<InstrumentId, QPair<int, bool>> row_of_;  // contract -> (row, is call)
    std::vector<hub::Subscription> row_subs_;
    hub::Subscription und_sub_, live_symbols_sub_, live_gen_sub_;
    QHash<InstrumentId, QString> live_state_;  // from LiveSymbolsTopic
    double und_last_{kNaN}, und_prev_{kNaN};
    QString status_;
    bool loading_{false};
    int requests_{0};
    QTimer expiry_timer_, recentre_timer_;
    // Expiries per (provider, feed, underlying) for the trading day they were fetched on.
    QHash<QString, QPair<QDate, market::ChainSpec>> spec_cache_;
    std::shared_ptr<bool> alive_{std::make_shared<bool>(true)};
};

}  // namespace swa::options
