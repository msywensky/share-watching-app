// SPDX-License-Identifier: Apache-2.0
// swa_app: live-demand coordination (composition layer).
#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QTimer>

#include "history/history.hpp"
#include "hub/hub.hpp"
#include "market/live_alloc.hpp"
#include "market/market.hpp"
#include "store/stores.hpp"

namespace swa::app {

// Owner: GUI thread. Turns hub subscription demand into provider demand (design §4.4: subscriptions
// drive demand). Demand changes are batched over 150 ms; the ResourceAllocator grants them within
// the provider's pools, the provider gets only what changed (DemandDiff), and the SnapshotRotator
// primes new subscriptions and refreshes the overflow. Symbols switched off in the Live symbols panel
// (hub::LiveMutedTopic) get no live data. Publishes hub::LiveSymbolsTopic: every symbol wanted live,
// who wants it and whether it streams.
class LiveCoordinator : public QObject {
    Q_OBJECT
public:
    static constexpr int kBatchMs = 150;
    LiveCoordinator(hub::DataHub& hub, market::InstrumentMaster& master, history::LiveBarBuilder& builder,
                    market::ILiveProvider* provider, QObject* parent = nullptr);
    ~LiveCoordinator() override;  // stops listening: services destroyed later still drop demands
    // A different provider (or none): a new generation; the new provider gets the whole granted set.
    void set_provider(market::ILiveProvider* p);
    // The provider reconnected: it re-requests only the granted subscriptions, under a new generation.
    void on_reconnect();
    void set_quotes(history::QuoteService* q);  // for priming only the channels still missing
    void apply();                               // public for tests (normally after the 150 ms batch)
    quint64 generation() const { return generation_; }
    market::ResourceAllocator& allocator() { return allocator_; }
    market::SnapshotRotator& rotator() { return rotator_; }
    int diffs_sent() const { return diffs_sent_; }

private:
    struct Want {
        int priority{hub::NoDemand};
        std::uint8_t channels{0};
        bool pinned{false};
    };
    void send(const market::DemandDiff& diff);
    hub::DataHub& hub_;
    market::InstrumentMaster& master_;
    history::LiveBarBuilder& builder_;
    market::ILiveProvider* provider_;
    history::QuoteService* quotes_{nullptr};
    market::ResourceAllocator allocator_;
    market::SnapshotRotator rotator_;
    QHash<QString, Want> demand_;                       // kind|key -> best demand
    QHash<InstrumentId, market::LiveDemand> granted_;   // what the provider was last told
    QSet<InstrumentId> tracked_;
    QSet<InstrumentId> chain_primed_;  // not-streaming chain rows already primed once
    QStringList muted_;  // LiveSymbol names switched off
    hub::Subscription muted_sub_;
    QTimer batch_;
    quint64 generation_{1};
    int diffs_sent_{0};
};

}  // namespace swa::app
