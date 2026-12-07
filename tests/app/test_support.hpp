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
#include "app/live.hpp"
#include "base/base.hpp"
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

}  // namespace swa_test

using namespace swa;
using namespace swa_test;
using Catch::Approx;
