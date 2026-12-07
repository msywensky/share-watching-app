// SPDX-License-Identifier: Apache-2.0
// Holding file, not built (see alpaca_bars.hpp). From swa_sources' Alpaca source; its test was:
//   {"bars":{"AAPL":[{"t":"<iso>","o":200,"h":201,"l":199,"c":200.5,"v":1200,"n":40,"vw":200.2}]},"next_page_token":"abc"}
//   -> one bar at t0, close 200.5, next_page "abc"; 401 -> rejected_key; 403 "subscription does not
//   permit querying recent SIP data" -> error, not rejected_key.
#include "alpaca/alpaca_bars.hpp"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimeZone>
#include <QUrlQuery>

#include <algorithm>
#include <cmath>

namespace swa::alpaca {
namespace {

constexpr qint64 kMinute = 60000;

QString rfc3339(Millis t) { return QDateTime::fromMSecsSinceEpoch(t, QTimeZone::UTC).toString(Qt::ISODate); }

Millis parse_time(const QString& s) {
    // "2026-11-27T10:00:00Z" or with fractional seconds ("...:00.000000000Z").
    QString x = s.left(19);
    if (x.size() < 19) return 0;
    const QDateTime d = QDateTime::fromString(x, "yyyy-MM-ddTHH:mm:ss");
    if (!d.isValid()) return 0;
    return QDateTime(d.date(), d.time(), QTimeZone::UTC).toMSecsSinceEpoch();
}

double num(const QJsonValue& v) {
    if (v.isString()) {
        bool ok = false;
        const double d = v.toString().toDouble(&ok);
        return ok ? d : kNaN;
    }
    return v.isDouble() ? v.toDouble() : kNaN;
}

bool sane(const BarRec& b) {
    return std::isfinite(b.o) && std::isfinite(b.h) && std::isfinite(b.l) && std::isfinite(b.c) && b.h >= b.l && b.o > 0 && b.c > 0;
}

QString http_error(int status, const QByteArray& body) {
    if (status == 0) return "no connection";
    QString msg = QString::fromUtf8(body.left(200)).simplified();
    const auto doc = QJsonDocument::fromJson(body);
    if (doc.isObject())
        for (const char* k : {"message", "msg", "error"})
            if (doc.object().value(k).isString()) {
                msg = doc.object().value(k).toString();
                break;
            }
    return QString("HTTP %1%2").arg(status).arg(msg.isEmpty() ? QString() : ": " + msg.left(160));
}

}  // namespace

BarsRequest bars_request(const QString& symbol, Millis from, Millis to, const QString& key_id, const QString& secret,
                         const QString& page_token) {
    QUrl u("https://data.alpaca.markets/v2/stocks/bars");
    QUrlQuery q;
    q.addQueryItem("symbols", symbol);
    q.addQueryItem("timeframe", "1Min");
    q.addQueryItem("start", rfc3339(from));
    q.addQueryItem("end", rfc3339(to));
    q.addQueryItem("limit", "10000");
    q.addQueryItem("adjustment", "split");  // the plan stores split-adjusted bars
    q.addQueryItem("feed", "sip");
    q.addQueryItem("sort", "asc");
    if (!page_token.isEmpty()) q.addQueryItem("page_token", page_token);
    u.setQuery(q);
    return {u, {{"APCA-API-KEY-ID", key_id.toUtf8()}, {"APCA-API-SECRET-KEY", secret.toUtf8()}}};
}

ParsedBars parse_bars(const QByteArray& body, int status, Millis now, const QString& symbol) {
    ParsedBars p;
    if (status != 200) {
        p.error = http_error(status, body);
        p.rejected_key = status == 401 || (status == 403 && !body.contains("subscription"));
        p.unknown_symbol = (status == 400 || status == 422) && body.contains("symbol");
        return p;
    }
    const auto o = QJsonDocument::fromJson(body).object();
    for (const auto& bv : o.value("bars").toObject().value(symbol).toArray()) {
        const auto b = bv.toObject();
        BarRec r;
        r.t = parse_time(b.value("t").toString());
        r.t_end = r.t + kMinute;
        r.o = num(b.value("o"));
        r.h = num(b.value("h"));
        r.l = num(b.value("l"));
        r.c = num(b.value("c"));
        r.v = num(b.value("v"));
        p.bars.push_back(r);
    }
    p.next_page = o.value("next_page_token").toString();
    std::sort(p.bars.begin(), p.bars.end(), [](const BarRec& a, const BarRec& b) { return a.t < b.t; });
    p.bars.erase(std::remove_if(p.bars.begin(), p.bars.end(), [&](const BarRec& b) { return b.t_end > now || !sane(b); }),
                 p.bars.end());
    p.bars.erase(std::unique(p.bars.begin(), p.bars.end(), [](const BarRec& a, const BarRec& b) { return a.t == b.t; }),
                 p.bars.end());
    return p;
}

}  // namespace swa::alpaca
