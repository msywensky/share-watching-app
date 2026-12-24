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
#include <QFontComboBox>
#include <QFontDatabase>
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
#include <QWebSocket>
#include <QWebSocketServer>
#include "alpaca/alpaca.hpp"
#include "alpaca/alpaca_providers.hpp"
#include "app/live.hpp"
#include "base/base.hpp"
#include "base/format.hpp"
#include "chart/chart_types.hpp"
#include "chart/chart_view.hpp"
#include "demo/demo.hpp"
#include "history/history.hpp"
#include "history/transforms.hpp"
#include "hub/hub.hpp"
#include "market/market.hpp"
#include "market/black_scholes.hpp"
#include "market/broker.hpp"
#include "market/net.hpp"
#include "market/reconnect.hpp"
#include "market/providers.hpp"
#include "market/live_alloc.hpp"
#include "market/msgpack.hpp"
#include "market/nasdaq.hpp"
#include "market/sip.hpp"
#include "market/registry.hpp"
#include "market/symbology.hpp"
#include "portfolio/portfolio.hpp"
#include "scripting/scripting.hpp"
#include "store/db.hpp"
#include "store/stores.hpp"
#include "indicators/indicators.hpp"
#include "ui/chart_window.hpp"
#include "ui/dialogs.hpp"
#include "ui/live_table_model.hpp"
#include "ui/panels.hpp"
#include "ui/main_window.hpp"
#include "ui/ui_font.hpp"
#include "ui/chart_prefs.hpp"

// Failed checks print a QString (and a QStringList's items) as text, not as "{?}".
template <>
struct Catch::StringMaker<QString> {
    static std::string convert(const QString& s) { return '"' + s.toStdString() + '"'; }
};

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
// Takes the user store's file back to version 5, as a build from before 0021's DE7 left it: the view, the preview table and the
// watchlist's id that v6 drops, and no order_event_state index.
inline bool make_user_store_v5(store::Db& db) {
    const bool ok = db.exec(R"SQL(
DROP INDEX order_event_state;
ALTER TABLE watch_item ADD COLUMN instrument_id INTEGER;
CREATE TABLE order_preview (id INTEGER PRIMARY KEY, payload_json TEXT, result_json TEXT, at INTEGER);
CREATE VIEW order_current AS
  SELECT o.order_ref,
         (SELECT e.state FROM order_event e WHERE e.order_ref = o.order_ref AND e.state IS NOT NULL ORDER BY e.id DESC LIMIT 1) AS state
  FROM order_op o GROUP BY o.order_ref;
)SQL");
    db.set_user_version(5);
    return ok;
}
inline void spin(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}


// A history source whose answers the test chooses: `error` None answers with ten daily bars.
struct ScriptedHistory final : market::IHistoryProvider {
    market::FetchError error = market::FetchError::Disconnected;
    int calls = 0;
    QString id() const override { return "test"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    QString feed(const Instrument&) const override { return "test"; }
    void fetch(const Instrument&, SourceInterval, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        ++calls;
        market::FetchResult r;
        r.error = error;
        if (error == market::FetchError::Disconnected) r.message = "Host test.invalid not found";
        if (r.ok())
            for (Millis t = std::max(from, to - 10 * 86400000LL); t < to; t += 86400000LL) r.bars.push_back(bar(t, 1, 2, 0.5, 1.5));
        done(std::move(r));
    }
};

// 5-minute and hourly bars, but the resolutions in `none` are Unavailable from this provider.
struct NoMinuteHistory final : market::IHistoryProvider {
    QStringList asked;  // source interval of each request
    QStringList none{"1m"};
    QString id() const override { return "test"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    QString feed(const Instrument&) const override { return "test"; }
    void fetch(const Instrument&, SourceInterval iv, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        asked << source_name(iv);
        market::FetchResult r;
        if (none.contains(source_name(iv))) {
            r.error = market::FetchError::Unavailable;
        } else {
            const Millis step = Millis(source_minutes(iv)) * 60000;
            for (Millis t = std::max(from, to - 20 * 86400000LL) / step * step; t + step <= to; t += step)
                r.bars.push_back(bar(t, 10, 11, 9, 10.5, 100, step));
        }
        done(std::move(r));
    }
};

inline Millis utc_ms(int y, int mo, int d, int h, int mi = 0) {
    return QDateTime(QDate(y, mo, d), QTime(h, mi), QTimeZone::UTC).toMSecsSinceEpoch();
}
inline const BarRec* bar_at(const BarSeriesPtr& s, Millis t) {
    for (const auto& b : s->bars)
        if (b.t == t) return &b;
    return nullptr;
}

struct RecordingHistory final : market::IHistoryProvider {
    std::mutex mu;
    QVector<QPair<Millis, Millis>> asked;
    QString id() const override { return "test"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    QString feed(const Instrument&) const override { return "test"; }
    void fetch(const Instrument&, SourceInterval, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        {
            std::lock_guard l(mu);
            asked << qMakePair(from, to);
        }
        market::FetchResult r;
        r.bars.push_back(bar(from / 60000 * 60000 + 60000, 1, 2, 0.5, 1.5));
        done(std::move(r));
    }
};

// 1-minute bars (close 20) for every minute asked, except a quiet 10-minute stretch.
struct PublishedHistory final : market::IHistoryProvider {
    std::mutex mu;
    QVector<QPair<Millis, Millis>> asked;
    Millis quiet_from{0};
    Millis only_from{0}, only_to{0};  // data only here (0 = everywhere)
    QString id() const override { return "test"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    QString feed(const Instrument&) const override { return "test"; }
    void fetch(const Instrument&, SourceInterval iv, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        {
            std::lock_guard l(mu);
            asked << qMakePair(from, to);
        }
        market::FetchResult r;
        if (iv == SourceInterval::M1)
            for (Millis t = std::max(from, only_from); t < (only_to ? std::min(to, only_to) : to); t += 60000) {
                if (t >= quiet_from && t < quiet_from + 10 * 60000) continue;
                r.bars.push_back(bar(t, 20, 21, 19, 20));
            }
        done(std::move(r));
    }
};

// A live provider that records what it is asked: one pool, a cost of one line per demand.
struct FakeLive final : market::ILiveProvider {
    QVector<market::ResourcePool> pool_list{{"lines", 2}};
    int batch_max = 3;
    QVector<market::DemandDiff> diffs;
    struct SnapCall {
        QVector<Instrument> batch;
        std::uint8_t channels;
        std::function<void(QVector<market::SnapshotResult>)> done;
    };
    QVector<SnapCall> snaps;
    bool answer_ok = true;   // answer snapshot calls at once
    bool answer_now = true;
    QString id() const override { return "fake"; }
    QVector<market::ResourcePool> pools() const override { return pool_list; }
    QVector<market::ResourceCost> stream_cost(const market::LiveDemand&) const override { return {{"lines", 1}}; }
    int snapshot_batch_max() const override { return batch_max; }
    void apply(const market::DemandDiff& d) override { diffs.push_back(d); }
    void snapshot(const QVector<Instrument>& batch, std::uint8_t ch, Millis, std::function<void(QVector<market::SnapshotResult>)> done) override {
        snaps.push_back({batch, ch, done});
        if (!answer_now) return;
        QVector<market::SnapshotResult> out;
        for (const auto& in : batch) out.push_back({in.id, answer_ok, answer_ok ? market::FetchError::None : market::FetchError::Other, 0});
        done(out);
    }
    QHash<InstrumentId, market::SubState> states() const override { return {}; }
};

inline Instrument stock(InstrumentId id, const QString& code) {
    Instrument in;
    in.id = id;
    in.code = code;
    return in;
}
inline market::LiveDemand demand(InstrumentId id, int priority, bool pinned = false) {
    market::LiveDemand d;
    d.instrument = stock(id, QString("S%1").arg(id));
    d.priority = priority;
    d.channels = hub::default_channels(priority);
    if (!d.channels) d.channels = hub::TradesChannel;
    d.pinned = pinned;
    return d;
}


template <class F>
bool wait_until(F done, int ms = 4000) {
    for (int i = 0; i < ms / 10 && !done(); ++i) spin(10);
    return done();
}

// A scripted HTTP transport: records every request; `handler` answers (default 404). Answers are
// delivered from the event loop, as a real transport does, and never after the transport is gone, as a
// real transport's replies go with its network manager: a scheduler destroyed with a reply on its way
// (a test that ends before a held or next-turn answer) never sees it in a later test. The test keeps
// `shared` after the transport is moved into a provider.
struct FakeHttp final : market::HttpTransport {
    struct Shared {
        std::mutex m;
        QVector<market::HttpRequest> requests;
        std::function<market::HttpResponse(const market::HttpRequest&)> handler;
        // Optional: how long to hold a request's reply, in ms (default: answered on the next event-loop turn, in order).
        std::function<int(const market::HttpRequest&)> delay;
        int count() {
            std::lock_guard l(m);
            return int(requests.size());
        }
        QVector<market::HttpRequest> all() {
            std::lock_guard l(m);
            return requests;
        }
        int count_path(const QString& path) {
            std::lock_guard l(m);
            int n = 0;
            for (const auto& r : requests) n += r.url.path() == path;
            return n;
        }
    };
    std::shared_ptr<Shared> shared = std::make_shared<Shared>();
    void get(const market::HttpRequest& req, std::function<void(market::HttpResponse)> done) override {
        std::function<market::HttpResponse(const market::HttpRequest&)> h;
        std::function<int(const market::HttpRequest&)> d;
        {
            std::lock_guard l(shared->m);
            shared->requests.push_back(req);
            h = shared->handler;
            d = shared->delay;
        }
        market::HttpResponse r;
        if (h) r = h(req);
        else r.status = 404;
        QTimer::singleShot(d ? d(req) : 0, &replies_, [done, r] { done(r); });
    }
    // Order traffic (POST, PATCH, DELETE) is recorded and answered the same way; the request keeps its method and body.
    void send(const market::HttpRequest& req, std::function<void(market::HttpResponse)> done) override { get(req, std::move(done)); }

private:
    QObject replies_;  // the pending answers' context: destroyed with the transport, they are never delivered
};

inline market::msgpack::Value mp(const QByteArray& b) {
    auto r = market::msgpack::decode(b);
    return r.value ? *r.value : market::msgpack::Value{};
}

// A local stand-in for Alpaca's stock stream (synthetic; the protocol from Alpaca's public docs):
// sends "connected", checks the auth message, keeps the subscription per channel and answers with
// the full subscription list. Frames are MessagePack. `refuse_code` answers the auth with that error.
class FakeAlpacaStream : public QObject {
public:
    QWebSocketServer server{"fake-alpaca", QWebSocketServer::NonSecureMode};
    QVector<market::msgpack::Value> received;  // every client message, decoded
    QHash<QString, QSet<QString>> subs;        // channel -> symbols
    int connections{0};
    int refuse_code{0};
    QString expect_key{"PKTEST"};
    QWebSocket* client{nullptr};
    // Each connection by its URL path ("/v2/sip", "/v1beta1/opra"); `target` (a path) sends to that
    // connection instead of the latest one.
    QHash<QString, QWebSocket*> clients;
    QString target;
    QWebSocket* replying_{nullptr};
    FakeAlpacaStream() {
        server.listen(QHostAddress::LocalHost, 0);
        QObject::connect(&server, &QWebSocketServer::newConnection, this, [this] {
            client = server.nextPendingConnection();
            clients.insert(client->requestUrl().path(), client);
            ++connections;
            // Replies go back on the connection that sent the message (the stock and option streams
            // may both be connected).
            QObject::connect(client, &QWebSocket::binaryMessageReceived, this, [this, c = client](const QByteArray& b) {
                replying_ = c;
                on_message(mp(b));
                replying_ = nullptr;
            });
            send_control("success", "connected");
        });
    }
    QString host() const { return QString("ws://127.0.0.1:%1").arg(server.serverPort()); }
    void send_raw(const QByteArray& b) {
        if (auto* c = replying_ ? replying_ : target.isEmpty() ? client : clients.value(target)) c->sendBinaryMessage(b);
    }
    // An option quote (q) in the documented MessagePack shape.
    void send_option_quote(const QString& sym, double bid, double ask, Millis t) {
        market::msgpack::Writer w;
        w.array(1).map(9).str("T").str("q").str("S").str(sym).str("bx").str("C").str("bp").number(bid).str("bs").integer(5);
        w.str("ax").str("C").str("ap").number(ask).str("as").integer(7);
        w.str("t").timestamp(t / 1000, std::uint32_t((t % 1000) * 1000000));
        send_raw(w.bytes());
    }
    void send_control(const char* type, const char* msg, int code = 0) {
        market::msgpack::Writer w;
        w.array(1).map(code ? 3 : 2).str("T").str(type).str("msg").str(msg);
        if (code) w.str("code").integer(code);
        send_raw(w.bytes());
    }
    void send_trade(const QString& sym, double price, Millis t, const QStringList& conditions = {"@"}, const QString& tape = "C",
                    int size = 100) {
        market::msgpack::Writer w;
        w.array(1).map(7).str("T").str("t").str("S").str(sym).str("p").number(price).str("s").integer(size);
        w.str("t").timestamp(t / 1000, std::uint32_t((t % 1000) * 1000000));
        w.str("c").array(std::uint32_t(conditions.size()));
        for (const auto& c : conditions) w.str(c);
        w.str("z").str(tape);
        send_raw(w.bytes());
    }
    void send_bar(const char* type, const QString& sym, Millis t, double c) {
        market::msgpack::Writer w;
        w.array(1).map(8).str("T").str(type).str("S").str(sym).str("o").number(c).str("h").number(c + 1).str("l").number(c - 1);
        w.str("c").number(c).str("v").integer(1000).str("t").timestamp(t / 1000);
        send_raw(w.bytes());
    }
    QVector<market::msgpack::Value> actions(const QString& action) const {
        QVector<market::msgpack::Value> out;
        for (const auto& m : received)
            if (m.find("action") && m.find("action")->to_string() == action) out.push_back(m);
        return out;
    }
    void drop() {
        if (client) client->abort();
    }

private:
    void on_message(const market::msgpack::Value& m) {
        received.push_back(m);
        const QString action = m.find("action") ? m.find("action")->to_string() : QString();
        if (action == "auth") {
            if (refuse_code) {
                send_control("error", refuse_code == 406 ? "connection limit exceeded" : "auth failed", refuse_code);
                return;
            }
            if (m.find("key") && m.find("key")->to_string() == expect_key) send_control("success", "authenticated");
            else send_control("error", "auth failed", 402);
            return;
        }
        if (action == "subscribe" || action == "unsubscribe") {
            for (std::size_t k = 0; k + 1 < m.map.size(); k += 2) {
                const QString ch = m.map[k].to_string();
                if (ch == "action") continue;
                for (const auto& s : m.map[k + 1].array) {
                    if (action == "subscribe") subs[ch].insert(s.to_string());
                    else subs[ch].remove(s.to_string());
                }
            }
            market::msgpack::Writer w;
            const QStringList chans{"trades", "quotes", "bars", "updatedBars", "dailyBars"};
            w.array(1).map(std::uint32_t(1 + chans.size())).str("T").str("subscription");
            for (const auto& ch : chans) {
                const auto list = subs.value(ch).values();
                w.str(ch).array(std::uint32_t(list.size()));
                for (const auto& s : list) w.str(s);
            }
            send_raw(w.bytes());
        }
    }
};

inline alpaca::Config alpaca_test_config(const QString& stream_host = {}) {
    alpaca::Config c;
    c.key_id = "PKTEST";
    c.secret = "test-secret";
    c.plan = "algo_trader_plus";
    c.feed = "sip";
    c.rate_per_minute = 6000;
    c.data_host = "https://data.test";
    c.trading_host_override = "https://trading.test";
    if (!stream_host.isEmpty()) c.stream_host = stream_host;
    return c;
}

inline market::HttpResponse http(int status, const QByteArray& body) {
    market::HttpResponse r;
    r.status = status;
    r.body = body;
    return r;
}

}  // namespace swa_test

using namespace swa;
using namespace swa_test;
using Catch::Approx;
