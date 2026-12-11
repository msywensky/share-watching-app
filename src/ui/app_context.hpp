// SPDX-License-Identifier: Apache-2.0
// swa_ui: references to the services built at the composition root (no singletons, P11).
#pragma once

#include <QString>

#include <functional>

namespace swa {
namespace hub {
class DataHub;
}
namespace store {
class MarketStore;
class UserStore;
}  // namespace store
namespace market {
class MarketCalendar;
class InstrumentMaster;
class IBrokerAccount;
class IOrderRouter;
class BrokerRegistry;
}  // namespace market
namespace history {
class HistoryService;
class QuoteService;
class LocalApi;
}  // namespace history
namespace indicators {
class IndicatorHost;
}
namespace options {
class OptionChainService;
}
namespace portfolio {
class BrokerPortfolioService;
}
namespace scripting {
class ScriptRegistry;
class BuildService;
class PluginManager;
}  // namespace scripting

namespace ui {

struct AppContext {
    hub::DataHub* hub{nullptr};
    store::MarketStore* market{nullptr};
    store::UserStore* user{nullptr};
    market::MarketCalendar* calendar{nullptr};
    market::InstrumentMaster* master{nullptr};
    history::HistoryService* history{nullptr};
    history::QuoteService* quotes{nullptr};
    history::LocalApi* local_api{nullptr};
    indicators::IndicatorHost* indicators{nullptr};
    scripting::ScriptRegistry* scripts{nullptr};
    scripting::BuildService* builds{nullptr};
    scripting::PluginManager* plugins{nullptr};
    // Broker services (docs/ib-alpaca-trading-plan.md): the account from Phase 7, orders from Phase 8; null without them.
    market::IBrokerAccount* broker_account{nullptr};
    market::IOrderRouter* order_router{nullptr};
    // The broker portfolio (Phase 7): positions, balances, P&L and fills of every connected broker account.
    portfolio::BrokerPortfolioService* portfolio{nullptr};
    bool demo{false};
    QString data_source;  // e.g. "Demo (synthetic)", "Alpaca · sip"
    // The broker registry (Settings → Brokers is built from it) and the providers in use.
    market::BrokerRegistry* brokers{nullptr};
    QString history_provider, live_provider;  // registry ids
    // The option chain (Phase 3): the service behind the Option Chain window, the registry id of its
    // provider, and the stream capacity for option rows (pool units; < 0 unlimited) so the strikes
    // menu can mark counts that exceed it.
    options::OptionChainService* chain{nullptr};
    QString chain_provider;
    std::function<int()> option_capacity;
    // Applies changed broker settings that take effect at once (the live provider); returns a note
    // for the user, empty when nothing changed now. History provider changes need a restart.
    std::function<QString()> brokers_changed;
    std::function<void(const QString& script_id)> open_script;   // opens the script editor tab
    std::function<void(const QString& id)> rebuild_script;       // build + hot reload
};

}  // namespace ui
}  // namespace swa
