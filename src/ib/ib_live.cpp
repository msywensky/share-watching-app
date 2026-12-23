// SPDX-License-Identifier: Apache-2.0
#include "ib/ib_live.hpp"

#include <QDateTime>
#include <QDebug>
#include <QMetaObject>
#include <QPointer>
#include <QTimer>

#include <algorithm>
#include <cmath>

#include "ib/ib_history.hpp"
#include "ibproto/ib_errors.hpp"
#include "market/symbology.hpp"
#include "store/setting_keys.hpp"
#include "store/stores.hpp"

namespace swa::ib {

namespace {


// IB sends -1 (or 0) for a price it does not have (no bid, for example).
double price_or_nan(double v) { return std::isfinite(v) && v > 0 ? v : kNaN; }
double size_or_nan(double v) { return std::isfinite(v) && v >= 0 ? v : kNaN; }

bool is_delayed_tick(int type) { return (type >= tick::DelayedBid && type <= tick::DelayedOpen) || type == tick::DelayedLastTimestamp; }

}  // namespace

// ================================================================ tick fields
std::uint8_t TickFields::apply_price(int type, double value, Millis now) {
    if (is_delayed_tick(type)) delayed = true;
    const double p = price_or_nan(value);
    switch (type) {
    case tick::Bid:
    case tick::DelayedBid: bid = p; quote_time = now; return Quote;
    case tick::Ask:
    case tick::DelayedAsk: ask = p; quote_time = now; return Quote;
    case tick::Last:
    case tick::DelayedLast:
        if (!std::isfinite(p)) return 0;
        last = p;
        if (!last_time) last_time = now;
        return Session | LastPrice;
    case tick::High:
    case tick::DelayedHigh: high = p; return Session;
    case tick::Low:
    case tick::DelayedLow: low = p; return Session;
    case tick::Close:
    case tick::DelayedClose: prev_close = p; return Session;
    case tick::Open:
    case tick::DelayedOpen: open = p; return Session;
    default: return 0;
    }
}

std::uint8_t TickFields::apply_size(int type, double value, Millis now) {
    if (is_delayed_tick(type)) delayed = true;
    const double s = size_or_nan(value);
    switch (type) {
    case tick::BidSize:
    case tick::DelayedBidSize: bid_size = s; quote_time = now; return Quote;
    case tick::AskSize:
    case tick::DelayedAskSize: ask_size = s; quote_time = now; return Quote;
    case tick::LastSize:
    case tick::DelayedLastSize: last_size = s; return 0;
    case tick::Volume:
    case tick::DelayedVolume: volume = s; return Session;  // units to confirm against a known day (0009)
    default: return 0;
    }
}

std::optional<RtVolume> parse_rt_volume(const QString& s) {
    const QStringList p = s.split(';');
    if (p.size() < 4) return std::nullopt;
    RtVolume r;
    bool ok = false;
    const double price = p[0].toDouble(&ok);
    if (ok && price > 0) r.price = price;
    const double size = p[1].toDouble(&ok);
    if (ok && size >= 0) r.size = size;
    r.time = p[2].toLongLong(&ok);
    if (!ok) r.time = 0;
    const double total = p[3].toDouble(&ok);
    if (ok && total >= 0) r.total_volume = total;
    return r;
}

// ================================================================ option ticks
bool option_price_tick(hub::OptionTick& out, int type, double value, Millis now, hub::FieldOrigin origin) {
    hub::OptionField* f = nullptr;
    bool zero_ok = false;  // a bid of 0 is real (nobody bids); IB's -1 is no value
    switch (type) {
    case tick::Bid:
    case tick::DelayedBid: f = &out.bid; zero_ok = true; break;
    case tick::Ask:
    case tick::DelayedAsk: f = &out.ask; break;
    case tick::Last:
    case tick::DelayedLast: f = &out.last; break;
    case tick::Close:
    case tick::DelayedClose: f = &out.previous_close; break;
    default: return false;
    }
    if (!std::isfinite(value) || value < 0 || (value == 0 && !zero_ok)) return false;
    *f = {value, now, origin};
    return true;
}

bool option_size_tick(hub::OptionTick& out, int type, double value, QChar right, Millis now, hub::FieldOrigin origin) {
    hub::OptionField* f = nullptr;
    switch (type) {
    case tick::Volume:
    case tick::DelayedVolume: f = &out.volume; break;
    case tick::OpenInterest: f = &out.open_interest; break;
    // Generic tick 101 reports open interest as the call or the put figure: only the contract's own counts.
    case tick::CallOpenInterest: if (right == 'C') f = &out.open_interest; break;
    case tick::PutOpenInterest: if (right == 'P') f = &out.open_interest; break;
    default: return false;
    }
    if (!f || !std::isfinite(value) || value < 0) return false;
    *f = {value, now, origin};
    return true;
}

bool option_computation_tick(hub::OptionTick& out, const ibproto::OptionComputation& c, Millis now) {
    // The model computation; the bid/ask/last computations (10-12) are IB's IVs of single prices.
    if (c.tick_type != tick::ModelOption && c.tick_type != tick::DelayedModelOption) return false;
    bool any = false;
    auto set = [&](hub::OptionField& f, const std::optional<double>& v) {
        if (!v || !std::isfinite(*v)) return;
        f = {*v, now, hub::FieldOrigin::BrokerModel};
        any = true;
    };
    set(out.iv, c.implied_vol);
    set(out.delta, c.delta);
    set(out.gamma, c.gamma);
    set(out.theta, c.theta);
    set(out.vega, c.vega);
    set(out.model_price, c.opt_price);
    set(out.und_price, c.und_price);
    return any;
}

namespace {
QChar right_of(const Instrument& in) {
    if (!in.is_option()) return {};
    if (in.right == 'C' || in.right == 'P') return in.right;
    const auto occ = market::symbology::parse_occ(in.code);
    return occ ? occ->right : QChar();
}

// A minute of the keepUpToDate stream: final (stored by HistoryService) or the one still forming.
hub::LiveBar stream_bar(InstrumentId id, const BarRec& b, bool final, quint64 generation) {
    hub::LiveBar lb;
    lb.instrument = id;
    lb.bar = b;
    lb.bar.status = final ? 0 : kBarProvisional;
    lb.closed = final;
    lb.final = final;
    lb.feed = kId;
    lb.provider = kId;
    lb.generation = generation;
    return lb;
}
}  // namespace

// ================================================================ provider
IbLiveProvider::IbLiveProvider(IbClient& client, IbContracts& contracts, hub::DataHub& hub, market::MarketCalendar& cal, Options opts,
                               IbPacer* pacer, store::UserStore* user, QObject* parent)
    : QObject(parent), client_(client), contracts_(contracts), hub_(hub), cal_(cal), opts_(opts), pacer_(pacer), user_(user) {
    if (opts_.lines <= 0) opts_.lines = kDefaultLines;
    if (user_) {
        // A capacity learned from error 101 in an earlier session, for the same configured number of lines.
        const QStringList p = store::get_setting(*user_, store::keys::ib_learned_lines).split(':');
        if (p.size() == 2 && p[0].toInt() == opts_.lines) {
            const int learned = p[1].toInt();
            if (learned >= kLearnFloor && learned < opts_.lines) persisted_capacity_ = learned;
        }
    }
    client_.on_message(ibproto::msg_in::TickPrice, [this](ibproto::FieldReader& r) {
        ibproto::TickPrice t;
        if (ibproto::decode_tick_price(r, t)) on_tick_price(t);
    });
    client_.on_message(ibproto::msg_in::TickSize, [this](ibproto::FieldReader& r) {
        ibproto::TickSize t;
        if (ibproto::decode_tick_size(r, t)) on_tick_size(t);
    });
    client_.on_message(ibproto::msg_in::TickString, [this](ibproto::FieldReader& r) {
        ibproto::TickString t;
        if (ibproto::decode_tick_string(r, t)) on_tick_string(t);
    });
    client_.on_message(ibproto::msg_in::TickGeneric, [](ibproto::FieldReader& r) {
        ibproto::TickGeneric t;
        ibproto::decode_tick_generic(r, t);  // e.g. a halt notice: not used yet
    });
    client_.on_message(ibproto::msg_in::TickOptionComputation, [this](ibproto::FieldReader& r) {
        ibproto::OptionComputation c;
        if (ibproto::decode_tick_option_computation(r, c)) on_option_computation(c);
    });
    client_.on_message(ibproto::msg_in::TickSnapshotEnd, [this](ibproto::FieldReader& r) {
        int id = 0;
        if (!ibproto::decode_tick_snapshot_end(r, id)) return;
        quint64 token = 0;
        {
            std::lock_guard l(m_);
            const auto it = by_req_.constFind(id);
            if (it == by_req_.constEnd() || it->kind != ReqKind::Snap) return;
            for (auto s = snaps_.begin(); s != snaps_.end(); ++s)
                if (s->req_id == id) token = s.key();
        }
        if (!token) return;
        QPointer<IbLiveProvider> self(this);
        QMetaObject::invokeMethod(this, [self, token] {
            if (self) self->finish_snapshot(token, true, market::FetchError::None);
        }, Qt::QueuedConnection);
    });
    client_.on_message(ibproto::msg_in::MarketDataType, [this](ibproto::FieldReader& r) {
        ibproto::MarketDataType t;
        if (ibproto::decode_market_data_type(r, t)) on_data_type(t.req_id, t.type);
    });
    client_.on_message(ibproto::msg_in::TickReqParams, [this](ibproto::FieldReader& r) {
        ibproto::TickReqParams t;
        if (ibproto::decode_tick_req_params(r, t)) on_req_params(t.req_id);
    });
    client_.on_message(ibproto::msg_in::TickByTick, [this](ibproto::FieldReader& r) {
        ibproto::TickByTick t;
        if (ibproto::decode_tick_by_tick(r, t)) on_tick_by_tick(t);
    });
    client_.on_message(ibproto::msg_in::HistoricalData, [this](ibproto::FieldReader& r) {
        ibproto::HistoricalData d;
        if (ibproto::decode_historical_data(r, d)) on_bars(d);
    });
    client_.on_message(ibproto::msg_in::HistoricalDataUpdate, [this](ibproto::FieldReader& r) {
        ibproto::HistoricalUpdate u;
        if (ibproto::decode_historical_update(r, u)) on_bar_update(u);
    });
    client_.on_error([this](const ibproto::ErrorMsg& e) { on_error(e); });
    client_.on_ready([this](ibproto::Connection& c) { on_ready(c); });
    client_.on_lost([this] { on_lost(); });
    update_lines();
}

IbLiveProvider::~IbLiveProvider() = default;

void IbLiveProvider::set_pools_listener(std::function<void()> fn) {
    std::lock_guard l(m_);
    pools_listener_ = std::move(fn);
}

int IbLiveProvider::capacity() const {
    std::lock_guard l(m_);
    int c = opts_.lines;
    if (persisted_capacity_ > 0) c = std::min(c, persisted_capacity_);
    if (session_capacity_ >= 0) c = std::min(c, session_capacity_);
    return c;
}

QVector<market::ResourcePool> IbLiveProvider::pools() const {
    return {{"lines", std::max(0, capacity() - kSnapshotLines)}};
}

QVector<market::ResourceCost> IbLiveProvider::stream_cost(const market::LiveDemand& d) const {
    // One line for the quote stream, and one for a keepUpToDate stream until it is measured that it holds none.
    const bool bars = (d.channels & market::FinalBars) && !d.instrument.is_option();
    return {{"lines", bars ? 2 : 1}};
}

int IbLiveProvider::lines_used() const {
    std::lock_guard l(m_);
    int n = snaps_in_flight_;
    for (const auto& s : subs_) n += int(s.mkt_id >= 0) + int(s.bars_id >= 0);
    return n;
}

int IbLiveProvider::tick_by_tick_capacity() const {
    std::lock_guard l(m_);
    return tbt_capacity_;
}

QSet<InstrumentId> IbLiveProvider::tick_by_tick() const {
    std::lock_guard l(m_);
    QSet<InstrumentId> out;
    for (const auto& s : subs_)
        if (s.tbt_id >= 0) out.insert(s.in.id);
    return out;
}

bool IbLiveProvider::not_entitled(InstrumentId id) const {
    std::lock_guard l(m_);
    return not_entitled_.contains(id);
}

QHash<InstrumentId, market::SubState> IbLiveProvider::states() const {
    std::lock_guard l(m_);
    QHash<InstrumentId, market::SubState> out;
    for (auto it = subs_.begin(); it != subs_.end(); ++it) out.insert(it.key(), it->state);
    return out;
}

void IbLiveProvider::update_lines() {
    client_.set_lines(lines_used(), capacity());
}

void IbLiveProvider::pools_changed() {
    std::function<void()> fn;
    {
        std::lock_guard l(m_);
        fn = pools_listener_;
    }
    if (fn) fn();
    update_lines();
}

// ================================================================ demand (GUI thread)
void IbLiveProvider::apply(const market::DemandDiff& diff) {
    QVector<QPair<int, int>> cancels;  // (ReqKind, request id)
    QVector<InstrumentId> fresh, start, gone;
    {
        std::lock_guard l(m_);
        generation_ = std::max(generation_, diff.generation);
        for (auto id : diff.removed) {
            auto it = subs_.find(id);
            if (it == subs_.end()) continue;
            if (it->mkt_id >= 0) cancels.push_back({int(ReqKind::Mkt), it->mkt_id});
            if (it->tbt_id >= 0) cancels.push_back({int(ReqKind::Tbt), it->tbt_id});
            if (it->bars_id >= 0) cancels.push_back({int(ReqKind::Bars), it->bars_id});
            for (int rid : {it->mkt_id, it->tbt_id, it->bars_id})
                if (rid >= 0) by_req_.remove(rid);
            subs_.erase(it);
            gone.push_back(id);
        }
        auto upsert = [&](const market::LiveDemand& d) {
            auto it = subs_.find(d.instrument.id);
            if (it == subs_.end()) {
                Sub s;
                s.in = d.instrument;
                s.seq = ++next_seq_;
                it = subs_.insert(d.instrument.id, s);
                fresh.push_back(d.instrument.id);
            }
            it->channels = d.channels;
            it->priority = d.priority;
            it->pinned = d.pinned;
            const bool bars = (d.channels & market::FinalBars) && !d.instrument.is_option();
            if (bars && !it->bars_wanted) start.push_back(d.instrument.id);
            if (!bars && it->bars_id >= 0) {
                cancels.push_back({int(ReqKind::Bars), it->bars_id});
                by_req_.remove(it->bars_id);
                it->bars_id = -1;
                it->forming = {};
            }
            it->bars_wanted = bars;
        };
        for (const auto& d : diff.added) upsert(d);
        for (const auto& d : diff.changed) upsert(d);
        QVector<InstrumentId> tbt;
        choose_tick_by_tick(cancels, tbt);
        for (auto id : tbt)
            if (!fresh.contains(id) && !start.contains(id)) start.push_back(id);
    }
    for (auto id : gone) publish_feed(id, "off");
    send_cancels(cancels);
    for (auto id : fresh) resolve_and_subscribe(id);
    for (auto id : start)
        if (!fresh.contains(id)) subscribe(id, 0);
    update_lines();
}

void IbLiveProvider::choose_tick_by_tick(QVector<QPair<int, int>>& cancels, QVector<InstrumentId>& starts) {
    // Charts (and an open ticket) with trades, best first; current holders keep it within their band.
    QVector<const Sub*> eligible;
    for (const auto& s : subs_)
        if (!s.in.is_option() && !s.refused && (s.channels & market::Trades) && s.priority <= hub::ChartDemand) eligible.push_back(&s);
    std::sort(eligible.begin(), eligible.end(), [](const Sub* a, const Sub* b) {
        if (a->priority != b->priority) return a->priority < b->priority;
        if (a->pinned != b->pinned) return a->pinned;
        if (a->want_tbt != b->want_tbt) return a->want_tbt;
        return a->seq < b->seq;
    });
    QSet<InstrumentId> chosen;
    for (int i = 0; i < eligible.size() && i < tbt_capacity_; ++i) chosen.insert(eligible[i]->in.id);
    for (auto it = subs_.begin(); it != subs_.end(); ++it) {
        const bool should = chosen.contains(it.key());
        if (should && !it->want_tbt) {
            it->want_tbt = true;
            starts.push_back(it.key());
        } else if (!should && it->want_tbt) {
            it->want_tbt = false;
            if (it->tbt_id >= 0) {
                cancels.push_back({int(ReqKind::Tbt), it->tbt_id});
                by_req_.remove(it->tbt_id);
                it->tbt_id = -1;
            }
        }
    }
}

void IbLiveProvider::send_cancels(const QVector<QPair<int, int>>& cancels) {
    if (cancels.isEmpty()) return;
    const Millis now = now_ms();
    last_cancel_at_ = now;
    next_request_at_ = now + cancel_gap_ms_;  // the lines are free at IB a moment after the cancel
    cancels_ += cancels.size();
    client_.post([cancels](ibproto::Connection& c) {
        for (const auto& [kind, id] : cancels) {
            switch (ReqKind(kind)) {
            case ReqKind::Mkt:
            case ReqKind::Snap: c.send(ibproto::encode_cancel_mkt_data(id)); break;
            case ReqKind::Tbt: c.send(ibproto::encode_cancel_tick_by_tick(id)); break;
            case ReqKind::Bars: c.send(ibproto::encode_cancel_historical_data(id)); break;
            }
        }
    });
}

void IbLiveProvider::resolve_and_subscribe(InstrumentId id) {
    Instrument in;
    {
        std::lock_guard l(m_);
        auto it = subs_.find(id);
        if (it == subs_.end() || it->resolving || it->contract || it->refused) return;
        it->resolving = true;
        in = it->in;
    }
    QPointer<IbLiveProvider> self(this);
    contracts_.resolve(in, [self, id, in](std::optional<ResolvedContract> rc) {
        if (!self) return;
        bool refused = false;
        {
            std::lock_guard l(self->m_);
            auto it = self->subs_.find(id);
            if (it == self->subs_.end()) return;
            it->resolving = false;
            if (rc) {
                it->contract = rc->contract;
            } else if (self->client_.connected()) {
                it->refused = true;  // IB does not know it: not asked again this session
                it->state = market::SubState::Suspended;
                refused = true;
            }
        }
        if (refused) self->publish_feed(id, "refused", "IB has no contract for " + in.symbol());
        else if (rc) self->subscribe(id, 0);
    });
}

void IbLiveProvider::subscribe(InstrumentId id, int delay_ms) {
    const Millis wait = std::max<Millis>(delay_ms, next_request_at_ - now_ms());
    QPointer<IbLiveProvider> self(this);
    if (wait > 0) {
        QTimer::singleShot(int(wait), this, [self, id] {
            if (self) self->subscribe(id, 0);
        });
        return;
    }
    bool bars = false;
    {
        std::lock_guard l(m_);
        auto it = subs_.find(id);
        if (it == subs_.end() || !it->contract || it->refused) return;
        bars = it->bars_wanted && it->bars_id < 0;
    }
    client_.post([self, id](ibproto::Connection& c) {
        if (!self) return;
        ibproto::Contract contract;
        int mkt = -1, tbt = -1;
        bool option = false;
        {
            std::lock_guard l(self->m_);
            auto it = self->subs_.find(id);
            if (it == self->subs_.end() || !it->contract || it->refused) return;
            contract = *it->contract;
            option = it->in.is_option();
            if (it->mkt_id < 0) {
                mkt = it->mkt_id = c.next_request_id();
                self->by_req_.insert(mkt, {id, ReqKind::Mkt});
            }
            if (it->want_tbt && it->tbt_id < 0) {
                tbt = it->tbt_id = c.next_request_id();
                self->by_req_.insert(tbt, {id, ReqKind::Tbt});
            }
        }
        // Stocks: RT Trade Volume (375) for trades; RTVolume (233) would add IB's unreportable trades. Options:
        // volume, open interest and implied volatility. Never a regulatory snapshot (billed per request).
        if (mkt >= 0) {
            c.send(ibproto::encode_req_mkt_data(mkt, contract, option ? QString(kOptionGenericTicks) : QString("375"), false));
            ++self->requests_;
        }
        if (tbt >= 0) {
            c.send(ibproto::encode_req_tick_by_tick(tbt, contract, "Last", 0, false));  // not AllLast: see ib_live.hpp
            ++self->requests_;
        }
        if (mkt >= 0 || tbt >= 0)
            QMetaObject::invokeMethod(self.data(), [self] {
                if (self) self->update_lines();
            }, Qt::QueuedConnection);
    });
    if (bars) start_bars(id);
}

void IbLiveProvider::start_bars(InstrumentId id) {
    ibproto::Contract contract;
    {
        std::lock_guard l(m_);
        auto it = subs_.find(id);
        if (it == subs_.end() || !it->contract || !it->bars_wanted || it->bars_id >= 0) return;
        contract = *it->contract;
    }
    QPointer<IbLiveProvider> self(this);
    market::RequestScheduler::Request paced;
    paced.kind = kPacedHistorical;
    paced.group = QString::number(contract.con_id);
    paced.dedupe = "keep|" + paced.group;
    if (pacer_) {
        if (const int wait = pacer_->admission(paced); wait > 0) {
            QTimer::singleShot(wait, this, [self, id] {
                if (self) self->start_bars(id);
            });
            return;
        }
    }
    client_.post([self, id, contract, paced](ibproto::Connection& c) {
        if (!self) return;
        int rid = -1;
        {
            std::lock_guard l(self->m_);
            auto it = self->subs_.find(id);
            if (it == self->subs_.end() || !it->bars_wanted || it->bars_id >= 0) return;
            rid = it->bars_id = c.next_request_id();
            it->forming = {};
            self->by_req_.insert(rid, {id, ReqKind::Bars});
        }
        if (self->pacer_) self->pacer_->on_sent(paced);
        // keepUpToDate: the end time must be empty (IB's one exception to the UTC end time).
        c.send(ibproto::encode_req_historical_data(rid, contract, QString(), "1800 S", "1 min", "TRADES", false, 2, true));
        ++self->requests_;
        QMetaObject::invokeMethod(self.data(), [self] {
            if (self) self->update_lines();
        }, Qt::QueuedConnection);
    });
}

void IbLiveProvider::schedule_bars_restart(InstrumentId id) {
    QPointer<IbLiveProvider> self(this);
    QTimer::singleShot(restart_bars_ms_, this, [self, id] {
        if (!self) return;
        Millis gap_from = 0;
        {
            std::lock_guard l(self->m_);
            auto it = self->subs_.find(id);
            if (it == self->subs_.end() || !it->bars_wanted) return;
            if (it->last_final > 0) gap_from = it->last_final + 60000;
        }
        // The minutes since the last finished bar are fetched again (reconciliation), then the stream restarts.
        const Millis now = now_ms();
        if (gap_from > 0 && gap_from < now) {
            hub::LiveBar lb;
            lb.instrument = id;
            lb.refetch = true;
            lb.bar.t = gap_from;
            lb.bar.t_end = now / 60000 * 60000;
            lb.feed = kId;
            lb.provider = kId;
            {
                std::lock_guard l(self->m_);
                lb.generation = self->generation_;
            }
            if (lb.bar.t_end > lb.bar.t) self->hub_.publish(hub::LiveBarTopic{id}, lb);
        }
        self->start_bars(id);
    });
}

// ================================================================ connection (feed thread)
void IbLiveProvider::on_ready(ibproto::Connection& c) {
    // The market data type is per session: delayed data where there is no real-time subscription (real-time
    // data still comes where there is one). Sent before any request.
    if (opts_.delayed_fallback) c.send(ibproto::encode_req_market_data_type(3));
    hub_.publish(hub::FeedStatusTopic{0}, hub::FeedStatus{0, "live", "Interactive Brokers"});
    QPointer<IbLiveProvider> self(this);
    QMetaObject::invokeMethod(this, [self] {
        if (!self) return;
        QVector<InstrumentId> ids, gaps;
        {
            std::lock_guard l(self->m_);
            for (auto it = self->subs_.begin(); it != self->subs_.end(); ++it) {
                if (it->refused) continue;
                ids.push_back(it.key());
                if (it->bars_wanted && it->last_final > 0) gaps.push_back(it.key());
            }
        }
        for (auto id : ids) {
            bool resolved = false;
            {
                std::lock_guard l(self->m_);
                resolved = self->subs_.value(id).contract.has_value();
            }
            if (resolved) self->subscribe(id, 0);
            else self->resolve_and_subscribe(id);
        }
        for (auto id : gaps) self->schedule_bars_restart(id);  // reconcile what the disconnection missed
        self->pump_snapshots();
    }, Qt::QueuedConnection);
}

void IbLiveProvider::on_lost() {
    QVector<InstrumentId> ids;
    QList<quint64> snaps;
    {
        std::lock_guard l(m_);
        for (auto it = subs_.begin(); it != subs_.end(); ++it) {
            it->mkt_id = it->tbt_id = it->bars_id = -1;
            it->state = market::SubState::Desired;
            it->forming = {};
            it->feed_live = false;
            it->opt = {};  // the new connection sends every field again
            ids.push_back(it.key());
        }
        by_req_.clear();
        snaps = snaps_.keys();
    }
    hub_.publish(hub::FeedStatusTopic{0}, hub::FeedStatus{0, "connecting", "Interactive Brokers: reconnecting"});
    for (auto id : ids) publish_feed(id, "offline", "IB connection lost");
    QPointer<IbLiveProvider> self(this);
    QMetaObject::invokeMethod(this, [self, snaps] {
        if (!self) return;
        for (auto t : snaps) self->finish_snapshot(t, false, market::FetchError::Disconnected);
        self->update_lines();
    }, Qt::QueuedConnection);
}

// ================================================================ ticks (feed thread)
void IbLiveProvider::on_tick_price(const ibproto::TickPrice& t) {
    const Millis now = now_ms();
    InstrumentId id = 0;
    std::uint8_t changed = 0;
    bool trade = false;
    hub::OptionTick opt;
    bool opt_changed = false;
    quint64 gen = 0;
    {
        std::lock_guard l(m_);
        const auto ref = by_req_.constFind(t.req_id);
        if (ref == by_req_.constEnd()) return;
        if (ref->kind == ReqKind::Snap) {
            for (auto& s : snaps_)
                if (s.req_id == t.req_id) {
                    if (s.option) option_price_tick(s.opt, t.tick_type, t.price, now, hub::FieldOrigin::Snapshot);
                    else s.f.apply_price(t.tick_type, t.price, now);
                }
            return;
        }
        if (ref->kind != ReqKind::Mkt) return;
        auto it = subs_.find(ref->id);
        if (it == subs_.end()) return;
        id = ref->id;
        if (it->in.is_option()) {
            opt_changed = option_price_tick(it->opt, t.tick_type, t.price, now, hub::FieldOrigin::Stream);
            opt = it->opt;
            gen = generation_;
        } else {
            changed = it->f.apply_price(t.tick_type, t.price, now);
        // Without RT Trade Volume (delayed data has none) the last price is the trade; never while tick-by-tick runs.
        trade = (changed & TickFields::LastPrice) && !it->seen_rtvolume && it->tbt_id < 0 && (it->channels & market::Trades);
        }
    }
    if (opt_changed) publish_option(id, opt, gen);
    publish_changes(id, changed);
    if (trade) publish_trade(id, price_or_nan(t.price), kNaN, now, hub::TradeUpdatesLast);
}

void IbLiveProvider::on_tick_size(const ibproto::TickSize& t) {
    const Millis now = now_ms();
    InstrumentId id = 0;
    std::uint8_t changed = 0;
    hub::OptionTick opt;
    bool opt_changed = false;
    quint64 gen = 0;
    {
        std::lock_guard l(m_);
        const auto ref = by_req_.constFind(t.req_id);
        if (ref == by_req_.constEnd()) return;
        if (ref->kind == ReqKind::Snap) {
            for (auto& s : snaps_)
                if (s.req_id == t.req_id) {
                    if (s.option) option_size_tick(s.opt, t.tick_type, t.size, s.right, now, hub::FieldOrigin::Snapshot);
                    else s.f.apply_size(t.tick_type, t.size, now);
                }
            return;
        }
        if (ref->kind != ReqKind::Mkt) return;
        auto it = subs_.find(ref->id);
        if (it == subs_.end()) return;
        id = ref->id;
        if (it->in.is_option()) {
            opt_changed = option_size_tick(it->opt, t.tick_type, t.size, right_of(it->in), now, hub::FieldOrigin::Stream);
            opt = it->opt;
            gen = generation_;
        } else {
            changed = it->f.apply_size(t.tick_type, t.size, now);
        }
    }
    if (opt_changed) publish_option(id, opt, gen);
    publish_changes(id, changed);
}

void IbLiveProvider::on_option_computation(const ibproto::OptionComputation& c) {
    const Millis now = now_ms();
    InstrumentId id = 0;
    hub::OptionTick opt;
    quint64 gen = 0;
    {
        std::lock_guard l(m_);
        const auto ref = by_req_.constFind(c.req_id);
        if (ref == by_req_.constEnd()) return;
        if (ref->kind == ReqKind::Snap) {
            for (auto& s : snaps_)
                if (s.req_id == c.req_id && s.option) option_computation_tick(s.opt, c, now);
            return;
        }
        if (ref->kind != ReqKind::Mkt) return;
        auto it = subs_.find(ref->id);
        if (it == subs_.end() || !it->in.is_option()) return;
        if (!option_computation_tick(it->opt, c, now)) return;
        opt = it->opt;
        id = ref->id;
        gen = generation_;
    }
    publish_option(id, opt, gen);
}

void IbLiveProvider::publish_option(InstrumentId id, hub::OptionTick t, quint64 generation) {
    if (!id) return;
    t.instrument = id;
    t.provider = kId;
    t.generation = generation;
    hub_.publish(hub::OptionTickTopic{id}, t);
}

void IbLiveProvider::on_tick_string(const ibproto::TickString& t) {
    InstrumentId id = 0;
    std::optional<RtVolume> rt;
    bool trade = false;
    {
        std::lock_guard l(m_);
        const auto ref = by_req_.constFind(t.req_id);
        if (ref == by_req_.constEnd()) return;
        TickFields* f = nullptr;
        Sub* sub = nullptr;
        if (ref->kind == ReqKind::Snap) {
            for (auto& s : snaps_)
                if (s.req_id == t.req_id) f = &s.f;
        } else if (ref->kind == ReqKind::Mkt) {
            auto it = subs_.find(ref->id);
            if (it != subs_.end()) {
                sub = &*it;
                f = &it->f;
            }
        }
        if (!f) return;
        if (t.tick_type == tick::LastTimestamp || t.tick_type == tick::DelayedLastTimestamp) {
            bool ok = false;
            const qint64 secs = t.value.toLongLong(&ok);
            if (ok && secs > 0) f->last_time = secs * 1000;
            return;
        }
        if (t.tick_type != tick::RtTradeVolume || !sub) return;
        rt = parse_rt_volume(t.value);
        if (!rt) return;
        id = ref->id;
        sub->seen_rtvolume = true;
        // The session volume stays tick 8's: this total leaves out the unreportable trades, so the two would
        // take turns.
        if (std::isfinite(rt->price)) {
            sub->f.last = rt->price;
            if (rt->time) sub->f.last_time = rt->time;
            // Tick-by-tick, where it runs, already carries every trade.
            trade = sub->tbt_id < 0 && (sub->channels & market::Trades);
        }
    }
    publish_changes(id, TickFields::Session);
    if (trade) publish_trade(id, rt->price, rt->size, rt->time ? rt->time : now_ms(), hub::TradeUpdatesAll);
}

void IbLiveProvider::on_tick_by_tick(const ibproto::TickByTick& t) {
    // Only the "Last" kind is asked for (ib_live.hpp): AllLast's extra trade types never reach a bar.
    if (t.kind != ibproto::TickByTick::Kind::Last) return;
    // TickAttribLast: 1 = past limit, 2 = unreported (as ib_async 2.1.0 decodes the mask; THIRD_PARTY_NOTICES).
    // An unreported print adds volume but sets no price, like the SIP rules' average-price trades.
    const bool unreported = t.attrib_mask & 2;
    InstrumentId id = 0;
    {
        std::lock_guard l(m_);
        const auto ref = by_req_.constFind(t.req_id);
        if (ref == by_req_.constEnd() || ref->kind != ReqKind::Tbt) return;
        auto it = subs_.find(ref->id);
        if (it == subs_.end()) return;
        id = ref->id;
        if (t.price > 0 && !unreported) {
            it->f.last = t.price;
            it->f.last_time = t.time * 1000;
        }
    }
    if (t.price > 0)
        publish_trade(id, t.price, size_or_nan(t.size), t.time * 1000, unreported ? hub::TradeUpdatesVolume : hub::TradeUpdatesAll);
}

void IbLiveProvider::on_req_params(int req_id) {
    InstrumentId id = 0;
    bool delayed = false;
    {
        std::lock_guard l(m_);
        const auto ref = by_req_.constFind(req_id);
        if (ref == by_req_.constEnd() || ref->kind != ReqKind::Mkt) return;
        auto it = subs_.find(ref->id);
        if (it == subs_.end()) return;
        it->state = market::SubState::Acknowledged;  // IB answers a reqMktData it accepted with tickReqParams
        it->feed_live = true;
        id = ref->id;
        delayed = it->f.delayed;
    }
    publish_feed(id, delayed ? "delayed" : "live", delayed ? "IB delayed data (no real-time subscription)" : QString());
}

void IbLiveProvider::on_data_type(int req_id, int type) {
    InstrumentId id = 0;
    bool delayed = false;
    {
        std::lock_guard l(m_);
        const auto ref = by_req_.constFind(req_id);
        if (ref == by_req_.constEnd()) return;
        delayed = type == 3 || type == 4;
        if (ref->kind == ReqKind::Snap) {
            for (auto& s : snaps_)
                if (s.req_id == req_id) s.f.delayed = s.opt.delayed = delayed;
            return;
        }
        if (ref->kind != ReqKind::Mkt) return;
        auto it = subs_.find(ref->id);
        if (it == subs_.end()) return;
        it->f.delayed = it->opt.delayed = delayed;
        id = ref->id;
    }
    publish_feed(id, delayed ? "delayed" : "live", delayed ? "IB delayed data (no real-time subscription)" : QString());
}

void IbLiveProvider::on_bars(const ibproto::HistoricalData& d) {
    QVector<hub::LiveBar> publish;
    {
        std::lock_guard l(m_);
        const auto ref = by_req_.constFind(d.req_id);
        if (ref == by_req_.constEnd() || ref->kind != ReqKind::Bars) return;
        auto it = subs_.find(ref->id);
        if (it == subs_.end() || d.bars.isEmpty()) return;
        // The first answer of a keepUpToDate stream (its last half hour): the last bar is still forming, the
        // ones before it are finished. Those not yet published are, as final minutes: a chart's load leaves
        // a short tail to the live feed, and trades build minutes only from the moment they arrive, so these
        // fill the minutes in between. After a restart only the minutes since the last final one are new.
        for (qsizetype i = 0; i + 1 < d.bars.size(); ++i) {
            const auto b = IbHistoryProvider::to_bar(d.bars[i], SourceInterval::M1, cal_);
            if (!b || b->t <= it->last_final) continue;
            it->last_final = b->t;
            publish.push_back(stream_bar(ref->id, *b, true, generation_));
        }
        if (const auto b = IbHistoryProvider::to_bar(d.bars.back(), SourceInterval::M1, cal_)) {
            it->forming = *b;
            if (b->t > it->last_final) publish.push_back(stream_bar(ref->id, *b, false, generation_));
        }
    }
    for (const auto& lb : publish) hub_.publish(hub::LiveBarTopic{lb.instrument}, lb);
}

void IbLiveProvider::on_bar_update(const ibproto::HistoricalUpdate& u) {
    const auto bar = IbHistoryProvider::to_bar(u.bar, SourceInterval::M1, cal_);
    if (!bar) return;
    QVector<hub::LiveBar> publish;
    {
        std::lock_guard l(m_);
        const auto ref = by_req_.constFind(u.req_id);
        if (ref == by_req_.constEnd() || ref->kind != ReqKind::Bars) return;
        auto it = subs_.find(ref->id);
        if (it == subs_.end()) return;
        if (bar->t <= it->last_final) return;  // a late update for a finished bar: ignored
        if (it->forming.t != 0 && bar->t < it->forming.t) return;
        if (it->forming.t > it->last_final && bar->t > it->forming.t) {
            // An update for a later minute: the forming one is finished.
            it->last_final = it->forming.t;
            publish.push_back(stream_bar(ref->id, it->forming, true, generation_));
        }
        it->forming = *bar;
        publish.push_back(stream_bar(ref->id, it->forming, false, generation_));
    }
    for (const auto& lb : publish) hub_.publish(hub::LiveBarTopic{lb.instrument}, lb);
}

void IbLiveProvider::on_error(const ibproto::ErrorMsg& e) {
    if (e.id < 0 || ibproto::is_informational(e.code)) return;
    ReqRef ref;
    quint64 snap_token = 0;
    {
        std::lock_guard l(m_);
        const auto it = by_req_.constFind(e.id);
        if (it == by_req_.constEnd()) return;
        ref = *it;
        if (ref.kind == ReqKind::Snap)
            for (auto s = snaps_.begin(); s != snaps_.end(); ++s)
                if (s->req_id == e.id) snap_token = s.key();
    }
    const auto cls = ibproto::classify_error(e.code, e.text);
    QPointer<IbLiveProvider> self(this);
    auto on_gui = [this, self](std::function<void()> fn) {
        QMetaObject::invokeMethod(this, [self, fn] {
            if (self) fn();
        }, Qt::QueuedConnection);
    };

    if (ref.kind == ReqKind::Snap) {
        if (e.code == 10167 || e.code == 10168 || e.code == 10090 || e.code == 10091) return;  // data still comes
        const auto err = cls == ibproto::ErrorClass::NotSubscribed || e.code == 10089 ? market::FetchError::NotEntitled
                         : cls == ibproto::ErrorClass::NoSecurityDefinition ? market::FetchError::UnknownSymbol
                         : market::FetchError::Other;
        if (cls == ibproto::ErrorClass::MaxTickers) learn_capacity();
        on_gui([this, snap_token, err] { finish_snapshot(snap_token, false, err); });
        return;
    }

    if (ref.kind == ReqKind::Bars) {
        if (e.code == 366) return;  // the answer to our own cancel
        {
            std::lock_guard l(m_);
            by_req_.remove(e.id);
            auto it = subs_.find(ref.id);
            if (it == subs_.end() || it->bars_id != e.id) return;
            it->bars_id = -1;
            it->forming = {};
        }
        qWarning().noquote() << "IB: keepUpToDate stream ended (" << e.code << e.text << "); restarting";
        on_gui([this, id = ref.id] {
            schedule_bars_restart(id);
            update_lines();
        });
        return;
    }

    if (ref.kind == ReqKind::Tbt) {
        if (e.code == 300) return;  // cancelling an id IB already dropped
        int now_running = 0;
        {
            std::lock_guard l(m_);
            by_req_.remove(e.id);
            for (const auto& s : subs_)
                if (s.tbt_id >= 0 && s.tbt_id != e.id) ++now_running;
            auto it = subs_.find(ref.id);
            if (it != subs_.end() && it->tbt_id == e.id) {
                it->tbt_id = -1;
                it->want_tbt = false;  // trades from RTVolume again
            }
            if (e.code == 10190 || e.text.contains("tick-by-tick", Qt::CaseInsensitive)) tbt_capacity_ = now_running;
        }
        qWarning().noquote() << "IB: tick-by-tick refused (" << e.code << e.text << "); trades from RTVolume";
        return;
    }

    // A market data line.
    switch (cls) {
    case ibproto::ErrorClass::MaxTickers: {
        {
            std::lock_guard l(m_);
            by_req_.remove(e.id);
            auto it = subs_.find(ref.id);
            if (it != subs_.end() && it->mkt_id == e.id) {
                it->mkt_id = -1;
                it->state = market::SubState::Suspended;
            }
        }
        learn_capacity();
        return;
    }
    case ibproto::ErrorClass::NotSubscribed:
    case ibproto::ErrorClass::NoSecurityDefinition:
        break;
    case ibproto::ErrorClass::DelayedData: {
        // Not subscribed, but delayed data is shown instead: the line stays, labelled delayed.
        {
            std::lock_guard l(m_);
            auto it = subs_.find(ref.id);
            if (it != subs_.end()) it->f.delayed = true;
        }
        publish_feed(ref.id, "delayed", "IB delayed data (no real-time subscription)");
        return;
    }
    default:
        if (e.code == 10089) break;  // needs another market data subscription for the API
        if (e.code == 300 || e.code == 10090 || e.code == 10091 || e.code >= 2000) return;  // notices; data still comes
        qWarning().noquote() << "IB market data error" << e.code << "for request" << e.id << ":" << e.text;
        return;
    }
    // Not entitled, or no such contract: the line is gone and is not asked for again this session.
    QString symbol;
    {
        std::lock_guard l(m_);
        by_req_.remove(e.id);
        auto it = subs_.find(ref.id);
        if (it == subs_.end()) return;
        it->mkt_id = -1;
        it->refused = true;
        it->state = market::SubState::Suspended;
        not_entitled_.insert(ref.id);
        symbol = it->in.symbol();
    }
    qWarning().noquote() << "IB: no market data for" << symbol << "(" << e.code << e.text << ")";
    publish_feed(ref.id, "refused", cls == ibproto::ErrorClass::NoSecurityDefinition ? "IB has no contract for " + symbol
                                                                                      : "not entitled to IB market data for " + symbol);
    on_gui([this] { update_lines(); });
}

void IbLiveProvider::learn_capacity() {
    int held = 0;
    {
        std::lock_guard l(m_);
        held = snaps_in_flight_;
        for (const auto& s : subs_) held += int(s.mkt_id >= 0) + int(s.bars_id >= 0);
        session_capacity_ = session_capacity_ < 0 ? held : std::min(session_capacity_, held);
    }
    qWarning().noquote() << "IB: too many market data lines (error 101); capacity lowered to" << held << "for this session";
    QPointer<IbLiveProvider> self(this);
    QMetaObject::invokeMethod(this, [self, held] {
        if (!self) return;
        self->persist_learned(held);
        self->pools_changed();
    }, Qt::QueuedConnection);
}

void IbLiveProvider::persist_learned(int learned) {
    // Kept for later sessions only when it cannot be the transient result of churn.
    if (now_ms() - last_cancel_at_ < kChurnWindowMs) return;
    if (learned < kLearnFloor || learned >= opts_.lines) return;
    {
        std::lock_guard l(m_);
        persisted_capacity_ = learned;
    }
    if (user_) store::set_setting(*user_, store::keys::ib_learned_lines, QString("%1:%2").arg(opts_.lines).arg(learned));
    qInfo().noquote() << "IB: market data lines kept at" << learned << "(set the number in Settings → Brokers to try more)";
}

// ================================================================ publishing (any thread)
void IbLiveProvider::publish_feed(InstrumentId id, const QString& state, const QString& message) {
    hub_.publish(hub::FeedStatusTopic{id}, hub::FeedStatus{id, state, message});
}

void IbLiveProvider::publish_trade(InstrumentId id, double price, double size, Millis time, std::uint8_t updates) {
    if (!id || !std::isfinite(price)) return;
    hub::TradeEvent t;
    t.instrument = id;
    t.price = price;
    t.size = size;
    t.updates = updates;
    t.last = (updates & hub::TradeUpdatesLast) ? price : kNaN;  // an unreported print doesn't move the last price
    t.time = time;
    t.provider = kId;
    {
        std::lock_guard l(m_);
        t.generation = generation_;
    }
    hub_.publish(hub::TradeTopic{id}, t);
}

void IbLiveProvider::publish_changes(InstrumentId id, std::uint8_t changed) {
    if (!id || !changed) return;
    TickFields f;
    std::uint8_t channels = 0;
    quint64 gen = 0;
    {
        std::lock_guard l(m_);
        const auto it = subs_.constFind(id);
        if (it == subs_.constEnd()) return;
        f = it->f;
        channels = it->channels;
        gen = generation_;
    }
    if ((changed & TickFields::Quote) && (channels & market::Quotes)) {
        hub::QuoteEvent q;
        q.instrument = id;
        q.bid = f.bid;
        q.ask = f.ask;
        q.bid_size = f.bid_size;
        q.ask_size = f.ask_size;
        q.time = f.quote_time;
        q.delayed = f.delayed;
        q.provider = kId;
        q.generation = gen;
        hub_.publish(hub::QuoteTopic{id}, q);
    }
    if ((changed & TickFields::Session) && (channels & market::SessionBar)) {
        hub::SessionStats st;
        st.instrument = id;
        st.open = f.open;
        st.high = f.high;
        st.low = f.low;
        st.last = f.last;
        st.volume = f.volume;
        st.previous_close = f.prev_close;
        st.time = f.last_time;
        const Millis now = now_ms();
        st.session_open_time = cal_.daily_bar_time("US", cal_.trading_date("US", now));
        st.provider = kId;
        st.generation = gen;
        hub_.publish(hub::SessionTopic{id}, st);
    }
}

// ================================================================ snapshots (GUI thread)
void IbLiveProvider::snapshot(const QVector<Instrument>& batch, std::uint8_t missing, Millis deadline,
                              std::function<void(QVector<market::SnapshotResult>)> done) {
    if (batch.isEmpty()) {
        QMetaObject::invokeMethod(this, [done] { done({}); }, Qt::QueuedConnection);
        return;
    }
    const quint64 b = ++next_batch_;
    batches_.insert(b, SnapBatch{{}, int(batch.size()), std::move(done)});
    const Millis now = now_ms();
    const Millis until = deadline > now ? std::min<Millis>(deadline, now + kSnapshotTimeoutMs) : now + kSnapshotTimeoutMs;
    for (const auto& in : batch) snap_queue_.push_back({in, missing, until, b});
    // Whatever is still queued at the deadline fails (no line came free in time).
    QPointer<IbLiveProvider> self(this);
    QTimer::singleShot(int(until - now) + 50, this, [self, b] {
        if (!self) return;
        for (auto it = self->snap_queue_.begin(); it != self->snap_queue_.end();) {
            if (it->batch != b) {
                ++it;
                continue;
            }
            market::SnapshotResult r;
            r.id = it->in.id;
            r.error = market::FetchError::Disconnected;
            r.completed_at = now_ms();
            auto bt = self->batches_.find(b);
            it = self->snap_queue_.erase(it);
            if (bt == self->batches_.end()) continue;
            bt->results.push_back(r);
            if (--bt->left == 0) {
                auto fn = std::move(bt->done);
                auto results = bt->results;
                self->batches_.erase(bt);
                fn(results);
            }
        }
    });
    pump_snapshots();
}

void IbLiveProvider::pump_snapshots() {
    for (;;) {
        {
            std::lock_guard l(m_);
            if (snaps_.size() >= kSnapshotLines) return;  // started (or starting) snapshots hold the reserved lines
        }
        if (snap_queue_.empty()) return;
        QueuedSnap q = snap_queue_.front();
        snap_queue_.pop_front();
        const quint64 token = ++next_batch_;  // one counter for batches and snapshot tokens: never equal
        {
            std::lock_guard l(m_);
            Snap s;
            s.id = q.in.id;
            s.missing = q.missing;
            s.batch = q.batch;
            s.option = q.in.is_option();
            s.right = right_of(q.in);
            snaps_.insert(token, s);
        }
        if (now_ms() > q.deadline) {
            finish_snapshot(token, false, market::FetchError::Disconnected);
            continue;
        }
        QPointer<IbLiveProvider> self(this);
        contracts_.resolve(q.in, [self, q, token](std::optional<ResolvedContract> rc) {
            if (!self) return;
            if (!rc) {
                self->finish_snapshot(token, false,
                                      self->client_.connected() ? market::FetchError::UnknownSymbol : market::FetchError::Disconnected);
                return;
            }
            const ibproto::Contract c = rc->contract;
            self->client_.post(
                [self, token, c](ibproto::Connection& conn) {
                    if (!self) return;
                    int rid = -1;
                    {
                        std::lock_guard l(self->m_);
                        auto it = self->snaps_.find(token);
                        if (it == self->snaps_.end()) return;
                        rid = it->req_id = conn.next_request_id();
                        self->by_req_.insert(rid, {it->id, ReqKind::Snap});
                        ++self->snaps_in_flight_;
                    }
                    // A snapshot never carries generic ticks: IB refuses them (error 321).
                    conn.send(ibproto::encode_req_mkt_data(rid, c, QString(), true));
                    ++self->requests_;
                },
                [self, token] {
                    QMetaObject::invokeMethod(self.data(), [self, token] {
                        if (self) self->finish_snapshot(token, false, market::FetchError::Disconnected);
                    }, Qt::QueuedConnection);
                });
            QTimer::singleShot(int(std::max<Millis>(0, q.deadline - now_ms())), self.data(), [self, token] {
                if (self) self->finish_snapshot(token, false, market::FetchError::Other);  // no answer by the deadline
            });
        });
    }
}

void IbLiveProvider::finish_snapshot(quint64 token, bool ok, market::FetchError err) {
    Snap s;
    std::uint8_t channels = 0;
    quint64 gen = 0;
    {
        std::lock_guard l(m_);
        auto it = snaps_.find(token);
        if (it == snaps_.end()) return;
        s = *it;
        snaps_.erase(it);
        if (s.req_id >= 0) {
            by_req_.remove(s.req_id);
            --snaps_in_flight_;
        }
        gen = generation_;
        channels = s.missing;
    }
    if (!ok && s.req_id >= 0 && err != market::FetchError::Disconnected) {
        const int rid = s.req_id;  // timed out, or refused: make sure IB holds nothing for it
        client_.post([rid](ibproto::Connection& c) { c.send(ibproto::encode_cancel_mkt_data(rid)); });
    }
    if (ok && s.option) {
        // Everything the snapshot carried, at once; no open interest (a snapshot has no generic ticks).
        hub::OptionTick t = s.opt;
        t.snapshot = true;
        publish_option(s.id, t, gen);
    } else if (ok) {
        const TickFields& f = s.f;
        const Millis now = now_ms();
        if ((channels & market::Trades) && std::isfinite(f.last)) {
            hub::TradeEvent t;
            t.instrument = s.id;
            t.price = f.last;
            t.last = f.last;
            t.size = f.last_size;
            t.updates = hub::TradeUpdatesLast;
            t.time = f.last_time ? f.last_time : now;
            t.origin = hub::FieldOrigin::Snapshot;
            t.provider = kId;
            t.generation = gen;
            hub_.publish(hub::TradeTopic{s.id}, t);
        }
        if ((channels & market::Quotes) && (std::isfinite(f.bid) || std::isfinite(f.ask))) {
            hub::QuoteEvent q;
            q.instrument = s.id;
            q.bid = f.bid;
            q.ask = f.ask;
            q.bid_size = f.bid_size;
            q.ask_size = f.ask_size;
            q.time = f.quote_time ? f.quote_time : now;
            q.origin = hub::FieldOrigin::Snapshot;
            q.delayed = f.delayed;
            q.provider = kId;
            q.generation = gen;
            hub_.publish(hub::QuoteTopic{s.id}, q);
        }
        if (channels & market::SessionBar) {
            hub::SessionStats st;
            st.instrument = s.id;
            st.open = f.open;
            st.high = f.high;
            st.low = f.low;
            st.last = f.last;
            st.volume = f.volume;
            st.previous_close = f.prev_close;
            st.time = f.last_time ? f.last_time : now;
            st.session_open_time = cal_.daily_bar_time("US", cal_.trading_date("US", now));
            st.origin = hub::FieldOrigin::Snapshot;
            st.provider = kId;
            st.generation = gen;
            hub_.publish(hub::SessionTopic{s.id}, st);
        }
    }
    market::SnapshotResult r;
    r.id = s.id;
    r.ok = ok;
    r.error = ok ? market::FetchError::None : err;
    r.completed_at = now_ms();
    if (auto bt = batches_.find(s.batch); bt != batches_.end()) {
        bt->results.push_back(r);
        if (--bt->left == 0) {
            auto fn = std::move(bt->done);
            auto results = bt->results;
            batches_.erase(bt);
            fn(results);
        }
    }
    update_lines();
    pump_snapshots();
}

}  // namespace swa::ib
