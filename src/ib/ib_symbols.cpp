// SPDX-License-Identifier: Apache-2.0
#include "ib/ib_symbols.hpp"

#include <QDateTime>
#include <QMetaObject>
#include <QPointer>

#include <algorithm>

#include "ibproto/ib_errors.hpp"
#include "market/symbology.hpp"
#include "store/stores.hpp"

namespace swa::ib {

namespace {

// "yyyyMMdd:HHmm" -> (date, minutes after midnight); also a bare "HHmm" on `fallback`.
std::optional<std::pair<QDate, int>> parse_point(const QString& s, const QDate& fallback) {
    const QString t = s.trimmed();
    QDate d = fallback;
    QString hm = t;
    if (t.contains(':')) {
        d = QDate::fromString(t.section(':', 0, 0), "yyyyMMdd");
        hm = t.section(':', 1);
    }
    if (!d.isValid() || hm.size() != 4) return std::nullopt;
    bool ok_h = false, ok_m = false;
    const int h = hm.left(2).toInt(&ok_h), m = hm.mid(2).toInt(&ok_m);
    if (!ok_h || !ok_m || h > 24 || m > 59) return std::nullopt;
    return std::make_pair(d, h * 60 + m);
}

}  // namespace

bool is_new_york_zone(const QString& z) {
    const QString t = z.trimmed();
    return t.isEmpty() || t == "US/Eastern" || t == "America/New_York" || t == "EST5EDT" || t == "EST";
}

QVector<store::CalendarDay> parse_liquid_hours(const QString& liquid_hours) {
    QMap<QDate, store::CalendarDay> days;
    for (const QString& entry : liquid_hours.split(';', Qt::SkipEmptyParts)) {
        const QString e = entry.trimmed();
        const QDate date = QDate::fromString(e.section(':', 0, 0), "yyyyMMdd");
        if (!date.isValid()) continue;
        if (e.section(':', 1).trimmed().compare("CLOSED", Qt::CaseInsensitive) == 0) {
            if (!days.contains(date)) days.insert(date, store::CalendarDay{date, -1, -1, "ib"});
            continue;
        }
        for (const QString& session : e.split(',', Qt::SkipEmptyParts)) {
            const auto open = parse_point(session.section('-', 0, 0), date);
            const auto close = parse_point(session.section('-', 1), date);
            if (!open || !close) continue;
            const QDate day = open->first;
            int close_min = close->second;
            if (close->first > day) close_min = 24 * 60;  // ends after midnight: the day's part only
            if (close->first < day || close_min <= open->second) continue;
            auto& d = days[day];
            if (d.date != day || d.closed()) d = store::CalendarDay{day, open->second, close_min, "ib"};
            else {
                d.open_min = std::min(d.open_min, open->second);
                d.close_min = std::max(d.close_min, close_min);
            }
        }
    }
    QVector<store::CalendarDay> out;
    for (const auto& d : days) out.push_back(d);
    return out;
}

std::optional<Instrument> IbSymbolProvider::to_instrument(const ibproto::SymbolMatch& m) {
    const auto& c = m.contract;
    if (c.sec_type != "STK" || c.currency != "USD") return std::nullopt;
    const QString venue = c.primary_exchange.toUpper();
    static const QHash<QString, QString> names{{"NASDAQ", "NASDAQ"},     {"NYSE", "NYSE"},     {"ARCA", "NYSE Arca"},
                                               {"AMEX", "NYSE American"}, {"BATS", "Cboe BZX"}, {"IEX", "IEX"}};
    if (!names.contains(venue)) return std::nullopt;  // not a US listing (or OTC): not in the master's universe
    const auto code = market::symbology::from_ib_stock(c.symbol);
    if (!code) return std::nullopt;
    Instrument in;
    in.code = *code;
    in.name = m.description;
    in.primary_exchange = names.value(venue);
    return in;
}

IbSymbolProvider::IbSymbolProvider(IbClient& client, std::unique_ptr<market::HttpTransport> nasdaq_transport, QObject* parent)
    : QObject(parent), client_(client), nasdaq_(std::move(nasdaq_transport)) {
    turn_.setSingleShot(true);
    connect(&turn_, &QTimer::timeout, this, &IbSymbolProvider::send_next);
    client_.on_message(ibproto::msg_in::SymbolSamples, [this](ibproto::FieldReader& r) {
        ibproto::SymbolSamples s;
        if (!ibproto::decode_symbol_samples(r, s)) return;
        QVector<Instrument> found;
        for (const auto& m : s.matches)
            if (auto in = to_instrument(m)) found.push_back(*in);
        answer(s.req_id, found);
    });
    client_.on_error([this](const ibproto::ErrorMsg& e) {
        if (e.id >= 0 && !ibproto::is_informational(e.code)) answer(e.id, {});
    });
    client_.on_lost([this] {
        QList<int> ids;
        {
            std::lock_guard l(m_);
            ids = in_flight_.keys();
        }
        for (int id : ids) answer(id, {});
    });
}

void IbSymbolProvider::answer(int req_id, QVector<Instrument> found) {
    Search s;
    {
        std::lock_guard l(m_);
        auto it = in_flight_.find(req_id);
        if (it == in_flight_.end()) return;
        s = std::move(*it);
        in_flight_.erase(it);
    }
    if (s.limit > 0 && found.size() > s.limit) found.resize(s.limit);
    QMetaObject::invokeMethod(this, [done = std::move(s.done), found] { done(found); }, Qt::QueuedConnection);
}

void IbSymbolProvider::search(const QString& q, int limit, std::function<void(QVector<Instrument>)> done) {
    const QString pattern = q.trimmed();
    if (pattern.isEmpty() || !client_.connected()) {
        QMetaObject::invokeMethod(this, [done] { done({}); }, Qt::QueuedConnection);
        return;
    }
    if (queued_) {  // replaced by the newer search
        auto old = std::move(queued_->done);
        QMetaObject::invokeMethod(this, [old] { old({}); }, Qt::QueuedConnection);
    }
    queued_ = Search{pattern, limit, std::move(done)};
    const qint64 wait = last_sent_ + kMinIntervalMs - QDateTime::currentMSecsSinceEpoch();
    if (wait > 0) {
        if (!turn_.isActive()) turn_.start(int(wait));
        return;
    }
    send_next();
}

void IbSymbolProvider::send_next() {
    if (!queued_) return;
    Search s = std::move(*queued_);
    queued_.reset();
    last_sent_ = QDateTime::currentMSecsSinceEpoch();
    ++requests_;
    QPointer<IbSymbolProvider> self(this);
    auto shared = std::make_shared<Search>(std::move(s));
    client_.post(
        [self, shared](ibproto::Connection& c) {
            if (!self) return;
            const int id = c.next_request_id();
            {
                std::lock_guard l(self->m_);
                self->in_flight_.insert(id, *shared);
            }
            c.send(ibproto::encode_req_matching_symbols(id, shared->q));
            QMetaObject::invokeMethod(self.data(), [self, id] {
                if (self) QTimer::singleShot(kTimeoutMs, self.data(), [self, id] {
                    if (self) self->answer(id, {});
                });
            }, Qt::QueuedConnection);
        },
        [self, shared] {
            if (self) QMetaObject::invokeMethod(self.data(), [shared] { shared->done({}); }, Qt::QueuedConnection);
        });
}

}  // namespace swa::ib
