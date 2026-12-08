// SPDX-License-Identifier: Apache-2.0
// swa_market: which trades update bars and the last price, from their SIP sale conditions.
//
// The rules are Alpaca's published matrix ("How are bars aggregated?" in Alpaca's Market Data FAQ),
// which follows the SIP specifications: CTS for tapes A and B (NYSE-listed), UTP for tape C
// (Nasdaq-listed), TDDS for tape O (OTC). For each condition and tape a trade may update the
// open/close, the high/low and the volume, with separate rules for minute and daily bars. A trade
// with several conditions gets the strictest rule of each. Conditions the matrix doesn't list
// restrict nothing.
#pragma once

#include <QChar>
#include <QStringList>

#include <cstdint>

namespace swa::market {

// hub::TradeUpdate flags for a trade. `tape`: 'A', 'B', 'C' or 'O' (a null QChar: any tape).
// `conditions`: the condition codes, one character each (" " is a regular sale on tapes A/B).
std::uint8_t sip_trade_flags(QChar tape, const QStringList& conditions);

}  // namespace swa::market
