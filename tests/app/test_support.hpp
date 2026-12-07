// SPDX-License-Identifier: Apache-2.0
// Shared fixtures for the SWA app tests (synthetic fixtures only, P21).
// Helpers live in swa_test (inline) so every test file can use them.
#pragma once

#include <atomic>
#include <catch_amalgamated.hpp>
#include <QApplication>
#include <QDir>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QHostAddress>
#include <QStandardItemModel>
#include <QWebSocket>
#include <QWebSocketServer>
#include <QEventLoop>
#include <QFileInfo>
#include <QPushButton>
#include <QLineEdit>
#include <QTimeZone>
#include <QSpinBox>
#include <QCheckBox>
#include <QColorDialog>
#include <QDateTimeEdit>
#include <QDoubleSpinBox>
#include <QTabWidget>
#include <QToolButton>
#include <QTemporaryDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMouseEvent>
#include <QTimer>
#include <QHeaderView>
#include <QTableWidget>
#include <QTreeWidget>
#include <QUrlQuery>
#include "app/live.hpp"
#include "base/base.hpp"
#include "chart/chart_types.hpp"
#include "chart/chart_view.hpp"
#include "demo/demo.hpp"
#include "eodhd/eodhd.hpp"
#include "fx/fx.hpp"
#include "history/history.hpp"
#include "history/transforms.hpp"
#include "hub/hub.hpp"
#include "market/market.hpp"
#include "market/black_scholes.hpp"
#include "market/broker.hpp"
#include "market/net.hpp"
#include "market/reconnect.hpp"
#include "market/providers.hpp"
#include "market/symbology.hpp"
#include "portfolio/portfolio.hpp"
#include "scripting/scripting.hpp"
#include "sources/sources.hpp"
#include "store/stores.hpp"
#include "indicators/indicators.hpp"
#include "ui/chart_window.hpp"
#include "ui/dialogs.hpp"

namespace swa_test {
using namespace swa;


inline Millis utc(int y, int m, int d, int h = 0, int mi = 0) {
    return QDateTime(QDate(y, m, d), QTime(h, mi), QTimeZone::UTC).toMSecsSinceEpoch();
}
inline BarRec bar(Millis t, double o, double h, double l, double c, double v = 100, qint64 len = 60000) {
    BarRec b;
    b.t = t;
    b.t_end = t + len;
    b.o = o;
    b.h = h;
    b.l = l;
    b.c = c;
    b.v = v;
    return b;
}
struct TempStores {
    QTemporaryDir dir;
    std::unique_ptr<store::MarketStore> market = store::MarketStore::open(dir.path() + "/market.db");
    std::unique_ptr<store::UserStore> user = store::UserStore::open(dir.path() + "/user.db");
};
inline void spin(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}


// A history source whose answers the test chooses: status 0 is "no connection".
struct ScriptedHistory final : market::IHistoryProvider {
    int status = 0;
    int calls = 0;
    QString id() const override { return "eodhd"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    void fetch(const Instrument&, SourceInterval, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        ++calls;
        market::FetchResult r;
        r.status = status;
        if (status == 0) r.error = "Host eodhd.com not found";
        if (status == 200)
            for (Millis t = std::max(from, to - 10 * 86400000LL); t < to; t += 86400000LL) r.bars.push_back(bar(t, 1, 2, 0.5, 1.5));
        done(std::move(r));
    }
    void fetch_splits(const Instrument&, std::function<void(QVector<QPair<QString, double>>)> done) override { done({}); }
};


// Like EODHD for a Euronext Brussels share: 5-minute and hourly bars, but no 1-minute bars at all.
// `none` lists further resolutions it has nothing for.
struct NoMinuteHistory final : market::IHistoryProvider {
    QStringList asked;  // source interval of each request
    QStringList none{"1m"};
    QString id() const override { return "eodhd"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    void fetch(const Instrument&, SourceInterval iv, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        asked << source_name(iv);
        market::FetchResult r;  // 200, and an empty list for the resolutions in `none`
        if (!none.contains(source_name(iv))) {
            const Millis step = Millis(source_minutes(iv)) * 60000;
            for (Millis t = std::max(from, to - 20 * 86400000LL) / step * step; t + step <= to; t += step)
                r.bars.push_back(bar(t, 10, 11, 9, 10.5, 100, step));
        }
        done(std::move(r));
    }
    void fetch_splits(const Instrument&, std::function<void(QVector<QPair<QString, double>>)> done) override { done({}); }
};


// A local stand-in for EODHD's WebSocket endpoint: answers each connection with `answer`
// (or closes it when empty) and counts connections.
struct FakeWsServer {
    QWebSocketServer server{"fake", QWebSocketServer::NonSecureMode};
    QString answer;
    int connections{0};
    QList<QWebSocket*> clients;
    explicit FakeWsServer(QString a) : answer(std::move(a)) {
        REQUIRE(server.listen(QHostAddress::LocalHost, 0));
        QObject::connect(&server, &QWebSocketServer::newConnection, [this] {
            auto* c = server.nextPendingConnection();
            ++connections;
            clients << c;
            if (answer.isEmpty()) c->close();
            else c->sendTextMessage(answer);
        });
    }
    QString base() const { return QString("ws://127.0.0.1:%1/").arg(server.serverPort()); }
};
inline std::pair<eodhd::WsProbeResult, QString> probe(const QString& base) {
    std::optional<std::pair<eodhd::WsProbeResult, QString>> out;
    QObject ctx;
    eodhd::probe_websocket(base, "TESTKEY", &ctx, 3000, [&](eodhd::WsProbeResult r, QString why) { out = std::pair{r, why}; });
    for (int i = 0; i < 200 && !out; ++i) spin(20);
    REQUIRE(out);
    return *out;
}


inline Millis utc_ms(int y, int mo, int d, int h, int mi = 0) {
    return QDateTime(QDate(y, mo, d), QTime(h, mi), QTimeZone::UTC).toMSecsSinceEpoch();
}
inline const BarRec* bar_at(const BarSeriesPtr& s, Millis t) {
    for (const auto& b : s->bars)
        if (b.t == t) return &b;
    return nullptr;
}


// ================================================================ other free sources (design 5.8)
inline Instrument crypto_instrument(InstrumentId id, const QString& code) {
    Instrument in;
    in.id = id;
    in.code = code;
    in.exchange = "CC";
    in.currency = "USD";
    return in;
}


struct RecordingHistory final : market::IHistoryProvider {
    std::mutex mu;
    QVector<QPair<Millis, Millis>> asked;
    QString id() const override { return "eodhd"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    void fetch(const Instrument&, SourceInterval, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        {
            std::lock_guard l(mu);
            asked << qMakePair(from, to);
        }
        market::FetchResult r;
        r.status = 200;
        r.bars.push_back(bar(from / 60000 * 60000 + 60000, 1, 2, 0.5, 1.5));  // EODHD has 1-minute data for it
        done(std::move(r));
    }
    void fetch_splits(const Instrument&, std::function<void(QVector<QPair<QString, double>>)> done) override { done({}); }
};


// EODHD: 1-minute bars (close 20) for every minute asked, except a quiet 10-minute stretch.
struct PublishedHistory final : market::IHistoryProvider {
    std::mutex mu;
    QVector<QPair<Millis, Millis>> asked;
    Millis quiet_from{0};
    Millis only_from{0}, only_to{0};  // EODHD has data only here (0 = everywhere)
    QString id() const override { return "eodhd"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    void fetch(const Instrument&, SourceInterval iv, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        {
            std::lock_guard l(mu);
            asked << qMakePair(from, to);
        }
        market::FetchResult r;
        r.status = 200;
        if (iv == SourceInterval::M1)
            for (Millis t = std::max(from, only_from); t < (only_to ? std::min(to, only_to) : to); t += 60000) {
                if (t >= quiet_from && t < quiet_from + 10 * 60000) continue;
                r.bars.push_back(bar(t, 20, 21, 19, 20));
            }
        done(std::move(r));
    }
    void fetch_splits(const Instrument&, std::function<void(QVector<QPair<QString, double>>)> done) override { done({}); }
};

}  // namespace swa_test

using namespace swa;
using namespace swa_test;
using Catch::Approx;
