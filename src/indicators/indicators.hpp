// SPDX-License-Identifier: Apache-2.0
// swa_indicators: hosts the NTF Engine; maps indicator layers to NTF studies (design §13.2–13.3).
// Every indicator, built-in or user-written, is a C-ABI plugin module (design decision 0001).
#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>

#include <functional>
#include <memory>
#include <optional>

#include <trading/plugin/host.hpp>
#include <trading/runtime/engine.hpp>

#include "base/types.hpp"
#include "history/history.hpp"
#include "market/market.hpp"

namespace swa::indicators {

// Chart transform applied to the data fed to a study (design §11.1).
enum class Transform { Standard, HeikinAshi, Renko, Kagi };

struct StudyContext {
    Instrument instrument;
    Interval interval{Interval::D1};
    SessionMode session{SessionMode::Regular};
    Transform transform{Transform::Standard};
    double transform_param{0};  // Renko box or Kagi reversal (0 = default rule)
    SeriesKey key() const { return SeriesKey{instrument.id, interval, session}; }
};

trading::data::DataContext to_ntf_context(const StudyContext& c);
std::optional<StudyContext> from_ntf_context(const trading::data::DataContext& c, market::InstrumentMaster& master);

// NTF market-data provider "swa.store" over the history service (never the network, design §13.2).
class StoreMarketDataProvider final : public trading::data::IMarketDataProvider {
public:
    StoreMarketDataProvider(history::HistoryService& history, market::InstrumentMaster& master, market::MarketCalendar& cal);
    std::string_view provider_id() const override { return "swa.store"; }
    trading::Result<trading::data::SymbolInfo> symbol_info(const trading::data::DataContext& c) override;
    trading::Result<std::vector<trading::data::Bar>> load_bars(const trading::data::DataContext& c,
                                                               const trading::data::DataRange& r) override;
    trading::Result<trading::SubscriptionId> subscribe(const trading::data::DataContext& c,
                                                       std::function<void(const trading::data::DataEvent&)> sink) override;
    void unsubscribe(trading::SubscriptionId id) override;
    // Bars as fed to studies (after the transform), for the chart when "use chart data" is on.
    // `forming_left_out` (optional) is set when the live bar still forming was left out.
    QVector<BarRec> series_for(const StudyContext& c, bool* forming_left_out = nullptr);

private:
    history::HistoryService& history_;
    market::InstrumentMaster& master_;
    market::MarketCalendar& cal_;
    std::mutex m_;
    QHash<quint64, int> subs_;  // subscription -> history live sink
    quint64 next_{1};
};

struct LayerStudy {
    QString layer;      // layer uid
    QString script_id;  // e.g. "swa.sma"
    StudyContext context;
    QString inputs_json{"{}"};
    trading::StudyHandle handle;
    trading::chart::OutputModel model;
    trading::chart::StudyDescriptor descriptor;
    bool has_descriptor{false};
    trading::RunState state{trading::RunState::Ready};
    QString error;
    QStringList notices;
    bool suspended{false};
    QString suspended_reason;
    quint64 revision{0};
};

using ModuleLookup = std::function<std::optional<trading::plugin::PluginModule>(const QString& script_id)>;

class IndicatorHost : public QObject {
    Q_OBJECT
public:
    IndicatorHost(history::HistoryService& history, market::InstrumentMaster& master, market::MarketCalendar& cal,
                  QString tzdata_dir, QObject* parent = nullptr);
    ~IndicatorHost() override;
    void set_module_lookup(ModuleLookup f) { lookup_ = std::move(f); }

    // Creates or recreates the layer's study. Outputs replace atomically when the replay completes.
    void attach(const QString& layer, const QString& script_id, const StudyContext& ctx, const QString& inputs_json);
    void detach(const QString& layer);
    void replay(const QString& layer);
    // Recreates every layer using `script_id` (after a successful rebuild/hot reload).
    void module_reloaded(const QString& script_id);
    const LayerStudy* study(const QString& layer) const;
    QStringList layers_for(InstrumentId id) const;
    StoreMarketDataProvider& provider() { return *provider_; }
    // Descriptor of a script (from the loaded module's probe), for the catalogue and inputs UI.
    std::optional<trading::chart::StudyDescriptor> script_descriptor(const QString& script_id) const;

Q_SIGNALS:
    void outputs_changed(QString layer);
    void status_changed(QString layer);
    // The script no longer declares some of the layer's saved input values (for example after
    // the script was rewritten); they were dropped and `kept` is what remains, for the owner to
    // store in place of the old values.
    void inputs_pruned(QString layer, QJsonObject kept);

private:
    class Observer;
    void on_output(trading::StudyHandle h, std::vector<trading::chart::OutputEvent> events, bool replace_all);
    void on_descriptor(trading::StudyHandle h, const std::string& json);
    void on_status(trading::StudyHandle h, trading::RunState st, const QString& err);
    void on_diag(trading::StudyHandle h, const trading::chart::DiagnosticEvent& d);
    void on_series(const SeriesKey& key, bool revised);
    void start(LayerStudy& s);
    QString layer_of(trading::StudyHandle h) const;

    history::HistoryService& history_;
    market::InstrumentMaster& master_;
    market::MarketCalendar& cal_;
    std::unique_ptr<trading::Engine> engine_;
    std::shared_ptr<StoreMarketDataProvider> provider_;
    std::shared_ptr<Observer> observer_;
    ModuleLookup lookup_;
    QHash<QString, LayerStudy> studies_;
    QHash<quint64, QString> by_handle_;
    QHash<QString, int> bar_counts_;  // layer -> bars at last replay (to replay when history grows)
};

}  // namespace swa::indicators
