// SPDX-License-Identifier: Apache-2.0
#include <QDebug>
#include <QMetaObject>
#include <QPointer>
#include <QTimeZone>

#include "alpaca/alpaca_providers.hpp"

namespace swa::alpaca {

using market::FetchError;
using market::FetchResult;

// ================================================================ REST
AlpacaRest::AlpacaRest(Config cfg, std::unique_ptr<market::HttpTransport> transport, QObject* parent)
    : QObject(parent), cfg_(std::move(cfg)), scheduler_(std::move(transport), cfg_.scheduler_rules(), nullptr, this),
      pager_(scheduler_, cfg_) {
    scheduler_.set_response_hook([this](market::RequestScheduler::Request& r, const market::HttpResponse& resp) {
        if (resp.status == 403 && r.label.startsWith("bars"))
            set_not_entitled(cfg_.effective_feed(), "HTTP 403: the Alpaca plan doesn't include this feed");
        return market::RequestScheduler::Outcome::Default;
    });
}

void AlpacaRest::set_not_entitled(const QString& feed, const QString& message) {
    if (not_entitled_.contains(feed)) return;
    not_entitled_.insert(feed);
    qWarning().noquote() << "Alpaca: feed" << feed << "not entitled -" << message;
    QPointer<AlpacaRest> self(this);
    QMetaObject::invokeMethod(this, [self, feed, message] {
        if (self) Q_EMIT self->entitlement_changed(feed, message);
    }, Qt::QueuedConnection);
}

void AlpacaRest::snapshots(const QStringList& symbols, int priority, std::function<void(QVector<Snapshot>, FetchError)> done) {
    if (symbols.isEmpty()) {
        done({}, FetchError::None);
        return;
    }
    struct State {
        std::mutex m;
        QVector<Snapshot> out;
        FetchError error{FetchError::None};
        int pending{0};
    };
    auto st = std::make_shared<State>();
    QVector<QStringList> batches;
    for (int i = 0; i < symbols.size(); i += kSnapshotBatch) batches.push_back(symbols.mid(i, kSnapshotBatch));
    st->pending = int(batches.size());
    for (const auto& b : batches) {
        QUrlQuery q;
        q.addQueryItem("symbols", b.join(','));
        q.addQueryItem("feed", cfg_.effective_feed());
        pager_.run(Endpoint::Snapshots, q, priority, QString("snapshots %1 symbols").arg(b.size()),
                   [st](const QByteArray& body) {
                       auto snaps = parse_snapshots(body);
                       std::lock_guard l(st->m);
                       st->out += snaps;
                       return QString();
                   },
                   [st, done](const market::HttpResponse& last, int) {
                       bool finished = false;
                       QVector<Snapshot> out;
                       FetchError err;
                       {
                           std::lock_guard l(st->m);
                           if (last.status != 200) st->error = map_http(last.status, last.body);
                           finished = --st->pending == 0;
                           out = st->out;
                           err = st->error;
                       }
                       if (finished) done(out, err);
                   });
    }
}

void AlpacaRest::calendar(const QDate& from, const QDate& to, std::function<void(QVector<store::CalendarDay>)> done) {
    QUrlQuery q;
    q.addQueryItem("start", from.toString(Qt::ISODate));
    q.addQueryItem("end", to.toString(Qt::ISODate));
    auto days = std::make_shared<QVector<store::CalendarDay>>();
    pager_.run(Endpoint::Calendar, q, market::Background, "calendar",
               [days, from, to](const QByteArray& body) {
                   *days = parse_calendar(body, from, to);
                   return QString();
               },
               [days, done](const market::HttpResponse& last, int) {
                   if (last.status != 200) {
                       QString msg;
                       map_http(last.status, last.body, &msg);
                       qWarning().noquote() << "Alpaca calendar failed:" << msg;
                       done({});
                       return;
                   }
                   done(*days);
               });
}

void AlpacaRest::assets(std::function<void(QVector<Asset>, FetchError)> done) {
    QUrlQuery q;
    q.addQueryItem("status", "active");
    q.addQueryItem("asset_class", "us_equity");
    auto out = std::make_shared<QVector<Asset>>();
    pager_.run(Endpoint::Assets, q, market::Background, "assets",
               [out](const QByteArray& body) {
                   *out = parse_assets(body);
                   return QString();
               },
               [out, done](const market::HttpResponse& last, int) {
                   done(*out, last.status == 200 ? FetchError::None : map_http(last.status, last.body));
               });
}

// One record by symbol. Interactive: an order ticket is waiting for it. Not paged, not cached here (the router caches).
void AlpacaRest::asset(const QString& symbol, std::function<void(std::optional<Asset>, FetchError)> done) {
    const QString path = "/v2/assets/" + symbol;
    market::RequestScheduler::Request r;
    r.dedupe = "alpaca-asset:" + path;
    r.priority = market::Interactive;
    r.label = path;
    AlpacaRest* rest = this;
    r.build = [rest, path](const market::RequestScheduler::Request&) {
        market::HttpRequest h;
        h.url = QUrl(rest->config().trading_host() + path);
        h.headers = rest->config().auth_headers();
        return h;
    };
    scheduler_.submit(std::move(r), [done](const market::HttpResponse& resp) {
        if (resp.status == 404) return done(std::nullopt, FetchError::UnknownSymbol);
        if (resp.status != 200) return done(std::nullopt, map_http(resp.status, resp.body));
        Asset a;
        if (!parse_asset(resp.body, a)) return done(std::nullopt, FetchError::Other);
        done(a, FetchError::None);
    });
}

void AlpacaRest::option_contract(const QString& symbol, std::function<void(std::optional<OptionContractInfo>, FetchError)> done) {
    const QString path = "/v2/options/contracts/" + symbol;
    market::RequestScheduler::Request r;
    r.dedupe = "alpaca-contract:" + path;
    r.priority = market::Interactive;
    r.label = path;
    AlpacaRest* rest = this;
    r.build = [rest, path](const market::RequestScheduler::Request&) {
        market::HttpRequest h;
        h.url = QUrl(rest->config().trading_host() + path);
        h.headers = rest->config().auth_headers();
        return h;
    };
    scheduler_.submit(std::move(r), [done](const market::HttpResponse& resp) {
        if (resp.status == 404) return done(std::nullopt, FetchError::UnknownSymbol);
        if (resp.status != 200) return done(std::nullopt, map_http(resp.status, resp.body));
        bool ok = false;
        const OptionContractInfo c = parse_option_contract(resp.body, &ok);
        if (!ok) return done(std::nullopt, FetchError::Other);
        done(c, FetchError::None);
    });
}

// ================================================================ history
AlpacaHistoryProvider::AlpacaHistoryProvider(AlpacaRest& rest, market::MarketCalendar& cal, QObject* parent)
    : QObject(parent), rest_(rest), cal_(cal) {
    flush_timer_.setSingleShot(true);
    flush_timer_.setInterval(kBatchWindowMs);
    connect(&flush_timer_, &QTimer::timeout, this, &AlpacaHistoryProvider::flush);
}

int AlpacaHistoryProvider::max_range_days(SourceInterval iv) const {
    switch (iv) {
    case SourceInterval::M1: return 30;     // ~16,000 extended-hours minutes: two pages
    case SourceInterval::M5: return 120;
    case SourceInterval::H1: return 730;
    case SourceInterval::D1: return 36500;
    }
    return 365;
}

void AlpacaHistoryProvider::fetch(const Instrument& in, SourceInterval iv, Millis from, Millis to, int priority,
                                  std::function<void(FetchResult)> done) {
    if (!available()) {
        FetchResult r;
        r.error = FetchError::Auth;
        r.message = "no Alpaca API key";
        done(r);
        return;
    }
    if (rest_.not_entitled(rest_.config().effective_feed())) {
        FetchResult r;
        r.error = FetchError::NotEntitled;
        r.message = "feed " + rest_.config().effective_feed() + " not entitled";
        done(r);
        return;
    }
    const QString key = QString("%1|%2|%3|%4").arg(int(iv)).arg(from).arg(to).arg(priority);
    {
        std::lock_guard l(m_);
        auto& b = pending_[key];
        if (b.waiters.isEmpty()) {
            b.iv = iv;
            b.from = from;
            b.to = to;
            b.priority = priority;
        }
        b.waiters.push_back({in.symbol(), std::move(done)});
    }
    // Collect requests made together (a restored layout) into one multi-symbol request.
    QMetaObject::invokeMethod(this, [this] {
        if (!flush_timer_.isActive()) flush_timer_.start();
    }, Qt::QueuedConnection);
}

void AlpacaHistoryProvider::flush() {
    QHash<QString, Batch> batches;
    {
        std::lock_guard l(m_);
        batches.swap(pending_);
    }
    for (auto& b : batches) {
        // Split into requests of at most kBarsBatch distinct symbols.
        QVector<Waiter> rest = b.waiters;
        while (!rest.isEmpty()) {
            Batch part{b.iv, b.from, b.to, b.priority, {}};
            QSet<QString> symbols;
            QVector<Waiter> later;
            for (auto& w : rest) {
                if (symbols.contains(w.symbol) || symbols.size() < kBarsBatch) {
                    symbols.insert(w.symbol);
                    part.waiters.push_back(std::move(w));
                } else {
                    later.push_back(std::move(w));
                }
            }
            rest = std::move(later);
            send(std::move(part));
        }
    }
}

void AlpacaHistoryProvider::send(Batch b) {
    QStringList symbols;
    for (const auto& w : b.waiters)
        if (!symbols.contains(w.symbol)) symbols << w.symbol;
    QUrlQuery q;
    q.addQueryItem("symbols", symbols.join(','));
    q.addQueryItem("timeframe", timeframe(b.iv));
    // Alpaca stamps a daily bar at midnight in New York, the app at the open: ask from midnight for a range that starts at one.
    Millis start = b.from;
    if (b.iv == SourceInterval::D1) {
        const QDate date = cal_.trading_date("US", b.from);
        if (b.from <= cal_.daily_bar_time("US", date)) start = date.startOfDay(QTimeZone("America/New_York")).toMSecsSinceEpoch();
    }
    q.addQueryItem("start", QDateTime::fromMSecsSinceEpoch(start, QTimeZone::UTC).toString(Qt::ISODate));
    q.addQueryItem("end", QDateTime::fromMSecsSinceEpoch(b.to, QTimeZone::UTC).toString(Qt::ISODate));
    q.addQueryItem("adjustment", "split");
    q.addQueryItem("feed", rest_.config().effective_feed());
    q.addQueryItem("sort", "asc");
    ++requests_;
    struct Acc {
        std::mutex m;
        QHash<QString, QVector<BarRec>> bars;
    };
    auto acc = std::make_shared<Acc>();
    auto* cal = &cal_;
    const SourceInterval iv = b.iv;
    const Millis from = b.from, to = b.to;
    auto waiters = std::make_shared<QVector<Waiter>>(std::move(b.waiters));
    QPointer<AlpacaHistoryProvider> self(this);
    const int priority = b.priority;
    rest_.pager().run(
        Endpoint::Bars, q, priority < market::Background ? priority : market::Background,
        QString("bars %1 %2").arg(symbols.size() == 1 ? symbols.front() : QString("%1 symbols").arg(symbols.size()), source_name(iv)),
        [acc, cal, iv](const QByteArray& body) {
            auto page = parse_bars(body, iv, [cal](const QDate& d) { return cal->daily_bar_time("US", d); });
            std::lock_guard l(acc->m);
            for (auto it = page.bars.begin(); it != page.bars.end(); ++it) acc->bars[it.key()] += it.value();
            return page.next_page;
        },
        [self, acc, waiters, symbols, iv, from, to, priority](const market::HttpResponse& last, int) {
            if (last.status != 200) {
                QString msg;
                const FetchError e = map_http(last.status, last.body, &msg);
                // One unknown symbol fails a multi-symbol request: ask for each symbol on its own.
                if (symbols.size() > 1 && (e == FetchError::UnknownSymbol || e == FetchError::Other) && self) {
                    for (const auto& w : *waiters) {
                        QMetaObject::invokeMethod(self.data(), [self, iv, from, to, priority, w] {
                            if (self) self->send(Batch{iv, from, to, priority, {w}});
                        }, Qt::QueuedConnection);
                    }
                    return;
                }
                for (const auto& w : *waiters) {
                    FetchResult r;
                    r.error = e;
                    r.message = msg;
                    w.done(r);
                }
                return;
            }
            std::lock_guard l(acc->m);
            for (const auto& w : *waiters) {
                FetchResult r;
                r.bars = acc->bars.value(w.symbol);
                // An empty answer is "nothing traded in the range" (weekends, holidays, before listing).
                if (r.bars.isEmpty()) r.error = FetchError::NoData;
                w.done(r);
            }
        });
}

void AlpacaHistoryProvider::split_factor(const Instrument& in, const QDate& from, const QDate& to,
                                         std::function<void(std::optional<double>)> done) {
    QUrlQuery q;
    q.addQueryItem("symbols", in.symbol());
    q.addQueryItem("types", "forward_split,reverse_split");
    q.addQueryItem("start", from.toString(Qt::ISODate));
    q.addQueryItem("end", to.toString(Qt::ISODate));
    struct Acc {
        std::mutex m;
        double factor{1.0};
    };
    auto acc = std::make_shared<Acc>();
    const QString sym = in.symbol();
    rest_.pager().run(Endpoint::CorporateActions, q, market::Background, "corporate actions " + sym,
                      [acc, sym](const QByteArray& body) {
                          const auto p = parse_splits(body, sym);
                          std::lock_guard l(acc->m);
                          acc->factor *= p.factor;
                          return p.next_page;
                      },
                      [acc, done](const market::HttpResponse& last, int) {
                          if (last.status != 200) {
                              done(std::nullopt);
                              return;
                          }
                          std::lock_guard l(acc->m);
                          done(acc->factor);
                      });
}

}  // namespace swa::alpaca
