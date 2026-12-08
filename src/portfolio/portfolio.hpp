// SPDX-License-Identifier: Apache-2.0
// swa_portfolio: the broker portfolio (docs/ib-alpaca-trading-plan.md). The transaction-based
// portfolio, its FX valuation and CSV import were removed in Phase 1; Phase 7 adds
// BrokerPortfolioService (positions, account summary and P&L from the broker). Until then the
// Portfolio panel asks the user to connect a broker.
#pragma once

#include <QString>

namespace swa::portfolio {

// The Portfolio panel's text while no broker account is connected.
QString no_broker_text();

}  // namespace swa::portfolio
