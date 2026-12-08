// SPDX-License-Identifier: Apache-2.0
// Holding file for Phase 2 (docs/ib-alpaca-trading-plan.md, Phase 1 item 1): Alpaca's stock-bars
// request builder and parser, kept from the removed swa_sources gap filler. NOT BUILT yet: Phase 2
// turns it into swa_alpaca's IHistoryProvider (mapping errors to market::FetchError).
#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QPair>
#include <QString>
#include <QUrl>
#include <QVector>

#include "base/types.hpp"

namespace swa::alpaca {

struct BarsRequest {
    QUrl url;
    QList<QPair<QByteArray, QByteArray>> headers;  // APCA-API-KEY-ID, APCA-API-SECRET-KEY
};

struct ParsedBars {
    QVector<BarRec> bars;  // ascending, complete 1-minute bars only (t, t_end, o, h, l, c, v)
    QString error;         // empty = fine
    QString next_page;     // more bars to fetch with the same range
    bool unknown_symbol{false};
    bool rejected_key{false};  // 401, or 403 that isn't a subscription limit
};

// GET /v2/stocks/bars for one symbol, 1-minute SIP bars, ascending, up to 10,000 a page.
BarsRequest bars_request(const QString& symbol, Millis from, Millis to, const QString& key_id, const QString& secret,
                         const QString& page_token = {});
ParsedBars parse_bars(const QByteArray& body, int status, Millis now, const QString& symbol);

}  // namespace swa::alpaca
