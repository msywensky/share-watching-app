// SPDX-License-Identifier: Apache-2.0
// swa_ui: references to the services built at the composition root (no singletons, P11).
#pragma once

#include <QString>

#include <functional>

#include "base/types.hpp"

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
namespace orders {
class OrderService;
}
namespace trades {
class TradeHistoryService;
}
namespace scripting {
class ScriptRegistry;
class BuildService;
class PluginManager;
}  // namespace scripting

namespace ui {

// What an entry point asks the order ticket for (docs/ib-alpaca-trading-plan.md, Phase 8 item 5).
struct TicketRequest {
    enum class Side { Default, Buy, Sell };
    Instrument instrument;
    Side side{Side::Default};
    double price{kNaN};    // a limit price to start from (the bid or ask clicked); NaN: the ticket picks one
    double quantity{0};    // 0: the ticket's default (1)
    QString broker, account;  // an account to start in (a position's); empty: the first enabled one
    QString amend_ref;        // set: amend this working order instead (quantity and its type's prices only)
    // Buy a call or a put on `instrument` (a stock): the ticket picks the contract, the first expiry after today and the
    // nearest strike out of the money, and `price` is the stock's, for a stock with no quote yet.
    enum class Pick { None, Call, Put };
    Pick pick{Pick::None};
};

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
    // Trading (Phase 8): the order service, and the main window's ticket (one at a time). Trading entry points
    // show only when the service has a router (trading_available() in ui/order_ticket.hpp).
    orders::OrderService* orders{nullptr};
    // The trade history (docs/trade-history-plan.md): fills from the journal paired into trades, read-only. The page holds
    // one of its leases while shown (0016: chart windows hold their own); null where it isn't built.
    trades::TradeHistoryService* trade_history{nullptr};
    std::function<void(const TicketRequest&)> open_ticket;
    std::function<void(const QString& page)> open_settings;  // "trading": Settings → Trading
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
