// SPDX-License-Identifier: Apache-2.0
// swa_ib: the Interactive Brokers adapters (docs/ib-alpaca-trading-plan.md, Phase 4; decision 0010). They sit
// on swa_ibproto (the wire protocol) and swa_market (the shared components), and convert between the two.
#pragma once

#include <QHash>
#include <QString>
#include <QVariant>

#include "hub/hub.hpp"
#include "market/live_alloc.hpp"
#include "market/reconnect.hpp"
#include "market/registry.hpp"

namespace swa::ib {

inline constexpr const char* kId = "ib";

struct Config {
    QString host{"127.0.0.1"};
    quint16 port{7497};  // TWS paper; 7496 TWS live; 4002 Gateway paper; 4001 Gateway live
    int client_id{17};   // each app instance needs its own
    bool allow_remote{false};
    int market_data_lines{100};  // Settings → Brokers; more with Quote Booster packs
    bool delayed_data{true};     // reqMarketDataType(3): delayed data where there is no real-time subscription
    int heartbeat_ms{30000};          // reqCurrentTime every 30 s
    int heartbeat_timeout_ms{10000};  // no answer for 10 s: reconnect
    int messages_per_second{45};      // every outgoing message (IB's limit is 50 a second); orders go first
    market::ReconnectPolicy::Rules reconnect{1000, 30000, 2.0, 250, 60000};  // 1, 2, 4, 8, 16, 30 s; a refusal retries every 60 s

    bool is_remote() const;
    // Trading needs a loopback connection: the IB API is unencrypted, so an order must never cross a network
    // unless the owner has approved a protected transport for trading (not offered yet).
    bool trading_allowed() const { return !is_remote(); }
};

// Test connection uses its own client id: IB allows one connection per client id, so testing with the configured
// id would make TWS or the Gateway drop the app's running session.
inline constexpr int kTestClientId = 9999;
inline int test_client_id(int configured) { return configured == kTestClientId ? kTestClientId - 1 : kTestClientId; }

// Settings fields of the registry entry (names are the BrokerField keys).
Config config_from(const QHash<QString, QVariant>& values);

bool is_loopback(const QString& host);

// "DU…" is a paper account, "U" and digits a live one; anything else is Unknown and never trades.
hub::BrokerPaper classify_account(const QString& account);
// The flag published for an account: its classification, except that a live account on a default paper port
// (7497, 4002) or a paper account on a default live port (7496, 4001) is Unknown, which refuses trading. Other
// ports can't be told apart, so only the account id counts there.
hub::BrokerPaper paper_flag(const QString& account, quint16 port);

// An IB order id in the app's text form. Order ids are per client id: another client's id 12 is not ours, so only our
// own client's ids are bare numbers and the others carry their client ("c5:12"). The order router and the executions
// the account publishes use this one rule, so an execution is matched to an order by the same id.
inline QString order_id_text(int order_id, int client_id, int own_client_id) {
    return client_id == own_client_id ? QString::number(order_id) : QString("c%1:%2").arg(client_id).arg(order_id);
}

market::BrokerEntry registry_entry();

}  // namespace swa::ib
