// SPDX-License-Identifier: Apache-2.0
#include "trades/round_trips.hpp"

#include <QDateTime>
#include <QLocale>
#include <QMap>
#include <QSet>
#include <QTimeZone>

#include <algorithm>
#include <cmath>
#include <deque>
#include <numeric>
#include <utility>
#include <vector>

#include "base/format.hpp"
#include "market/symbology.hpp"
#include "store/setting_keys.hpp"

namespace swa::trades {

namespace {

constexpr double kQtyEps = 1e-9;
constexpr int kRegularClose = 16 * 60;

QString money_key(double v) { return QString::number(v, 'f', 6); }

Millis ny_time(const Env& env, const QDate& d, int minute) {
    if (env.ny_time) return env.ny_time(d, minute);
    // No calendar: Eastern Standard Time, which is wrong by an hour in summer. main.cpp and the tests set ny_time.
    return QDateTime(d, QTime(0, 0), QTimeZone::UTC).toMSecsSinceEpoch() + (qint64(minute) + 5 * 60) * 60000;
}

}  // namespace

QDate fill_date(Millis t, const Env& env) {
    QDate d = env.trading_date ? env.trading_date(t) : QDateTime::fromMSecsSinceEpoch(t, QTimeZone::UTC).date();
    // At most a long weekend plus a holiday; the bound only guards against a calendar that names every day a holiday.
    for (int i = 0; i < 14 && d.isValid(); ++i) {
        if (d.dayOfWeek() <= 5 && !(env.holiday && env.holiday(d))) break;
        d = d.addDays(1);
    }
    return d;
}

namespace {

// One broker's rows (or the rows with no broker), oldest event first: the duplicate guard keeps the lowest id.
Normalised normalise_broker(const QVector<const orders::FillRow*>& rows, const Env& env) {
    Normalised out;
    QSet<QString> corrected;
    QHash<QString, double> commissions;
    // The recorded underlying (0016) by exec id. Oldest first, so a correction finds the row it corrects already here, and
    // takes its mark when it has none of its own (C1 records none for a correction).
    struct Mark {
        double px{0};
        QString basis;
        Millis at{0};
    };
    QHash<QString, Mark> marks;
    QHash<QString, market::PaperFlag> paper_by_account;  // the paper flag an app order's op recorded for its account
    for (const auto* r : rows) {
        if (r->source == "execution") {
            if (!r->corrects.isEmpty()) corrected.insert(r->corrects);
            if (r->underlying_px) marks.insert(r->exec_id, {*r->underlying_px, r->underlying_basis, r->underlying_at});
            else if (!r->corrects.isEmpty())
                if (auto m = marks.constFind(r->corrects); m != marks.constEnd()) marks.insert(r->exec_id, *m);
            if (r->paper != market::PaperFlag::Unknown && !r->broker.isEmpty())
                paper_by_account.insert(r->broker + "/" + r->account, r->paper);
        } else if (r->source == "commission" && r->commission && std::isfinite(*r->commission)) {
            commissions.insert(r->exec_id, *r->commission);  // waits for its execution, whichever came first
        }
    }

    // The environment is asked once per symbol, broker and account: in the app these read the stores.
    QHash<QString, std::optional<InstrumentInfo>> instruments;
    auto instrument = [&](const QString& symbol) -> std::optional<InstrumentInfo> {
        if (!env.instrument) return std::nullopt;
        auto it = instruments.constFind(symbol);
        if (it == instruments.constEnd()) it = instruments.insert(symbol, env.instrument(symbol));
        return *it;
    };
    QHash<QString, bool> reports;
    auto reports_commission = [&](const QString& broker) {
        if (!env.reports_commission) return true;
        auto it = reports.constFind(broker);
        if (it == reports.constEnd()) it = reports.insert(broker, env.reports_commission(broker));
        return *it;
    };
    QHash<QString, FeeRate> rates;
    auto fee_rate = [&](const QString& broker) {
        if (!env.fee_rate) return FeeRate{};
        auto it = rates.constFind(broker);
        if (it == rates.constEnd()) it = rates.insert(broker, env.fee_rate(broker));
        return *it;
    };
    auto paper_of = [&](const QString& broker, const QString& account) {
        const QString key = broker + "/" + account;
        auto it = paper_by_account.constFind(key);
        if (it != paper_by_account.constEnd()) return *it;
        const auto p = env.paper_of ? env.paper_of(broker, account) : market::PaperFlag::Unknown;
        paper_by_account.insert(key, p);
        return p;
    };

    // A symbol's OCC parse, and a time's trading day: fills repeat both, and the date of a time depends only on its UTC hour
    // (New York's offset from UTC is a whole number of hours).
    struct Parsed {
        std::optional<market::symbology::Occ> occ;
        QString compact;
    };
    QHash<QString, Parsed> parsed;
    auto parse = [&](const QString& symbol) -> const Parsed& {
        auto it = parsed.constFind(symbol);
        if (it == parsed.constEnd()) {
            Parsed p;
            p.occ = market::symbology::parse_occ(symbol);
            if (p.occ) p.compact = market::symbology::occ_compact(*p.occ);
            it = parsed.insert(symbol, p);
        }
        return *it;
    };
    QHash<qint64, QDate> dates;
    auto date_of = [&](Millis t) {
        const qint64 hour = t >= 0 ? t / 3600000 : (t - 3599999) / 3600000;
        auto it = dates.constFind(hour);
        if (it == dates.constEnd()) it = dates.insert(hour, fill_date(hour * 3600000, env));
        return *it;
    };

    QSet<QString> seen;  // the duplicate guard's keys
    for (const auto* rp : rows) {
        const auto& r = *rp;
        if (r.source != "execution") continue;
        if (corrected.contains(r.exec_id)) {
            ++out.corrected;
            continue;
        }
        auto skip = [&](Skipped::Reason why) {
            const auto paper = r.paper != market::PaperFlag::Unknown || r.broker.isEmpty() ? r.paper : paper_of(r.broker, r.account);
            out.skipped.push_back({r.id, r.broker, r.account, r.symbol, why, r.time, paper});
        };
        if (r.broker.isEmpty()) {
            skip(Skipped::Reason::NoBroker);
            continue;
        }
        if (!(r.qty > kQtyEps) || !std::isfinite(r.qty) || !std::isfinite(r.price) || r.price < 0 || r.symbol.isEmpty()) {
            skip(Skipped::Reason::Malformed);
            continue;
        }
        Fill f;
        f.id = r.id;
        f.exec_id = r.exec_id;
        f.order_ref = r.order_ref;
        f.order_key = !r.perm_ref.isEmpty() ? r.perm_ref : !r.broker_order_id.isEmpty() ? r.broker_order_id : r.order_ref;
        f.broker = r.broker;
        f.account = r.account;
        f.side = r.side;
        f.qty = r.qty;
        f.price = r.price;
        f.time = r.time;
        f.cum_qty = r.cum_qty;
        // D15: an OCC option, or a symbol the master knows as a US stock or ETF. Nothing else.
        std::optional<InstrumentInfo> info;
        bool own_root = false;
        const auto is_stock = [&](const QString& code) {
            const auto i = instrument(code);
            return i && (i->kind == InstrumentKind::Stock || i->kind == InstrumentKind::Etf);
        };
        const Parsed& p = parse(r.symbol);
        if (const auto& occ = p.occ) {
            f.option = true;
            f.symbol = p.compact;
            f.root = occ->root;
            f.expiry = occ->expiry;
            f.right = occ->right;
            f.strike = occ->strike;
            info = instrument(f.symbol);
            // A root ending in a digit is an adjusted class (AAPL1 under AAPL), unless the master knows the root itself as a
            // stock or ETF (DEMO1): then it is its own underlying. The master's underlying for the contract comes first; the
            // root rule is shared with it (market::symbology::root_underlying, 0016 C2).
            own_root = !f.root.isEmpty() && f.root.back().isDigit() && is_stock(f.root);
            f.underlying = info && !info->underlying.isEmpty() ? info->underlying : market::symbology::root_underlying(f.root, is_stock);
            if (auto m = marks.constFind(r.exec_id); m != marks.constEnd()) {
                f.underlying_px = m->px;
                f.underlying_basis = m->basis;
                f.underlying_at = m->at;
            }
        } else {
            info = instrument(r.symbol);
            if (!info || info->kind == InstrumentKind::Option) {
                skip(Skipped::Reason::OtherInstrument);
                continue;
            }
            f.symbol = r.symbol;
            f.underlying = r.symbol;
        }
        // One fill under two exec ids (Alpaca's stream and its FILL activity): same order and cumulative quantity.
        if (r.cum_qty && *r.cum_qty > 0) {
            const QString key = QStringList{f.broker, f.account, f.order_key, money_key(*r.cum_qty), money_key(f.qty),
                                            money_key(f.price)}.join(QChar(0x1f));
            if (seen.contains(key)) {
                out.duplicates.push_back(r.id);
                continue;
            }
            seen.insert(key);
        }
        // Fees (D6).
        if (auto c = commissions.constFind(r.exec_id); c != commissions.constEnd()) {
            f.fee = *c;
            f.fee_state = FeeState::Reported;
        } else if (reports_commission(f.broker)) {
            f.fee_state = FeeState::Pending;
        } else {
            const FeeRate rate = fee_rate(f.broker);
            const auto per = f.option ? rate.per_contract : rate.per_share;
            if (per && std::isfinite(*per) && *per >= 0) {
                f.fee = *per * f.qty;
                f.fee_state = FeeState::Estimated;
            } else {
                f.fee_state = FeeState::NotReported;
            }
        }
        // Paper: the op's, else another op's for the same account, else the broker's login, else Unknown.
        f.paper = r.paper != market::PaperFlag::Unknown ? r.paper : paper_of(f.broker, f.account);
        f.date = date_of(f.time);
        // Multiplier: the order's request, else the master, else 100 for an option (assumed), else 1 for a stock.
        bool from_op = false;
        if (r.multiplier > 0) {
            f.multiplier = r.multiplier;
            from_op = true;
        } else if (info && info->multiplier > 0) {
            f.multiplier = info->multiplier;
        } else if (f.option) {
            f.multiplier = 100;
            f.multiplier_assumed = true;
        } else {
            f.multiplier = 1;
        }
        if (f.option && !from_op && !own_root && !f.root.isEmpty() && f.root.back().isDigit()) f.multiplier_assumed = true;
        out.fills.push_back(std::move(f));
    }
    return out;
}

// The parts' lists of `T` from the id `from` on, each in id order, appended to `out` in id order.
template <class T, class List, class Id>
void append_by_id(QVector<T>& out, const QVector<const Normalised*>& parts, qint64 from, List list, Id id) {
    struct Run {
        typename QVector<T>::const_iterator at, end;
    };
    std::vector<Run> runs;
    for (const auto* p : parts) {
        const QVector<T>& l = list(*p);
        const auto at = std::lower_bound(l.cbegin(), l.cend(), from, [&](const T& x, qint64 v) { return id(x) < v; });
        if (at != l.cend()) runs.push_back({at, l.cend()});
    }
    while (!runs.empty()) {
        const auto next = std::min_element(runs.begin(), runs.end(), [&](const Run& a, const Run& b) { return id(*a.at) < id(*b.at); });
        out.push_back(*next->at);
        if (++next->at == next->end) runs.erase(next);
    }
}

}  // namespace

void merge_normalised(Normalised& out, const QVector<const Normalised*>& parts, qint64 from) {
    const auto fills = [](const Normalised& n) -> const QVector<Fill>& { return n.fills; };
    QVector<const Normalised*> filled;
    for (const auto* p : parts)
        if (!p->fills.isEmpty()) filled.push_back(p);
    if (filled.size() == 1) {
        out.fills = filled[0]->fills;  // shared, not copied
    } else {
        const auto keep = std::lower_bound(out.fills.cbegin(), out.fills.cend(), from, [](const Fill& f, qint64 v) { return f.id < v; });
        out.fills.resize(keep - out.fills.cbegin());
        append_by_id(out.fills, filled, from, fills, [](const Fill& f) { return f.id; });
    }
    out.skipped.clear();
    out.duplicates.clear();
    out.corrected = out.before_start = 0;
    append_by_id(out.skipped, parts, 0, [](const Normalised& n) -> const QVector<Skipped>& { return n.skipped; },
                 [](const Skipped& s) { return s.id; });
    append_by_id(out.duplicates, parts, 0, [](const Normalised& n) -> const QVector<qint64>& { return n.duplicates; },
                 [](qint64 id) { return id; });
    for (const auto* p : parts) {
        out.corrected += p->corrected;
        out.before_start += p->before_start;
    }
}

Normalised normalise(const QVector<orders::FillRow>& in_rows, const Env& env) {
    // Oldest event first, by broker: an exec id names an execution of one broker.
    QHash<QString, QVector<const orders::FillRow*>> brokers;
    for (const auto& r : in_rows) brokers[r.broker].push_back(&r);
    QVector<Normalised> each;
    each.reserve(brokers.size());
    for (auto& rows : brokers) {
        std::stable_sort(rows.begin(), rows.end(), [](const auto* a, const auto* b) { return a->id < b->id; });
        each.push_back(normalise_broker(rows, env));
    }
    if (each.size() == 1) return std::move(each[0]);
    QVector<const Normalised*> parts;
    for (const auto& n : std::as_const(each)) parts.push_back(&n);
    Normalised out;
    merge_normalised(out, parts);
    return out;
}

void apply_history_start(Normalised& n, const Env& env) {
    if (!env.history_start) return;
    // Asked once per account: the service resolves the starts from the settings before a rebuild.
    QHash<QString, std::optional<Millis>> starts;
    auto before = [&](const QString& broker, const QString& account, market::PaperFlag paper, Millis t) {
        if (paper != market::PaperFlag::Paper || broker.isEmpty()) return false;  // a live or unknown fill always stays
        const QString key = broker + "/" + account;
        auto it = starts.constFind(key);
        if (it == starts.constEnd()) it = starts.insert(key, env.history_start(broker, account));
        return it->has_value() && t < **it;
    };
    const auto kept = std::remove_if(n.fills.begin(), n.fills.end(),
                                     [&](const Fill& f) { return before(f.broker, f.account, f.paper, f.time); });
    n.before_start += int(std::distance(kept, n.fills.end()));
    n.fills.erase(kept, n.fills.end());
    n.skipped.removeIf([&](const Skipped& s) { return before(s.broker, s.account, s.paper, s.time); });
}

// ---------------------------------------------------------------- trades
namespace {

struct Lot {
    double qty{0}, price{0};
    int leg{0};  // the opening leg's index in Trade::legs
};

// One contract's fills in time order, folded into trades.
class Builder {
public:
    Builder(Trades& out, const Env& env, Millis now) : out_(out), env_(env), now_(now) {}

    void add(const Fill& f) {
        double q = f.qty;
        const int dir = f.side == market::Side::Buy ? 1 : -1;
        // The part that brings the position back toward zero closes; the rest opens (a new trade past zero).
        if (std::abs(pos_) > kQtyEps && (pos_ > 0 ? 1 : -1) != dir) {
            const double part = std::min(q, std::abs(pos_));
            close_part(f, part, f.price, f.time, f.date, false);
            q -= part;
            if (std::abs(pos_) <= kQtyEps) finish(f.time, f.date);
        }
        if (q > kQtyEps) {
            if (!cur_) start(f, dir > 0);
            open_part(f, q);
        }
    }

    // The end of the data for this contract: an option past its expiry closes by the estimate; anything else stays open.
    void end() {
        if (!cur_) return;
        Trade& t = *cur_;
        if (t.option && t.expiry.isValid()) {
            const int minute = env_.early_close ? env_.early_close(t.expiry).value_or(kRegularClose) : kRegularClose;
            const Millis close_t = ny_time(env_, t.expiry, minute);
            if (now_ >= close_t) {
                double price = 0;
                if (auto cs = cash_settled(t.root)) {
                    const auto c = env_.close_on ? env_.close_on(cs->index, t.expiry) : std::nullopt;
                    if (c && std::isfinite(*c)) {
                        price = t.right == QChar('C') ? std::max(0.0, *c - t.strike) : std::max(0.0, t.strike - *c);
                        t.am_settled = cs->am;
                    } else {
                        t.check = Trade::Check::CashValueUnknown;
                    }
                } else if (env_.close_on) {
                    const auto c = env_.close_on(t.underlying, t.expiry);
                    const bool itm = c && std::isfinite(*c) && (t.right == QChar('C') ? *c > t.strike : *c < t.strike);
                    if (itm) t.check = Trade::Check::MayBeExercised;
                }
                t.expired = true;
                Fill synthetic;
                synthetic.fee_state = FeeState::Reported;
                synthetic.side = pos_ > 0 ? market::Side::Sell : market::Side::Buy;
                close_part(synthetic, std::abs(pos_), price, close_t, t.expiry, true);
                finish(close_t, t.expiry);
                return;
            }
        }
        t.open_qty = std::abs(pos_);
        t.realised = realised_;
        t.qty = opened_;
        t.entry = opened_ > 0 ? open_value_ / opened_ : 0;
        t.exit = closed_qty_ > 0 ? close_value_ / closed_qty_ : 0;
        t.gross = realised_;
        t.net = t.gross - t.fees;
        settle_fee_state(t);
        out_.open.push_back(t);
        cur_.reset();
    }

private:
    void start(const Fill& f, bool is_long) {
        Trade t;
        t.broker = f.broker;
        t.account = f.account;
        t.paper = f.paper;
        t.symbol = f.symbol;
        t.option = f.option;
        t.root = f.root;
        t.underlying = f.underlying;
        t.expiry = f.expiry;
        t.right = f.right;
        t.strike = f.strike;
        t.is_long = is_long;
        t.open_time = f.time;
        t.open_date = f.date;
        t.zero_dte = f.option && f.expiry.isValid() && f.date == f.expiry;
        t.multiplier = f.multiplier;
        cur_ = t;
        pos_ = 0;
        lots_.clear();
        opened_ = open_value_ = closed_qty_ = close_value_ = realised_ = 0;
    }

    void add_fee(const Fill& f, double part, Leg& leg) {
        Trade& t = *cur_;
        leg.fee = f.qty > 0 ? f.fee * part / f.qty : 0;
        leg.fee_state = f.fee_state;
        t.fees += leg.fee;
        if (f.fee_state == FeeState::Estimated) t.fees_estimated += leg.fee;
        if (f.paper != market::PaperFlag::Unknown && t.paper == market::PaperFlag::Unknown) t.paper = f.paper;
        if (f.multiplier_assumed) t.multiplier_assumed = true;
    }

    void open_part(const Fill& f, double part) {
        Trade& t = *cur_;
        Leg leg{f.id, f.time, f.side, part, f.price, 0, f.fee_state, true};
        add_fee(f, part, leg);
        t.legs.push_back(leg);
        lots_.push_back({part, f.price, int(t.legs.size()) - 1});
        opened_ += part;
        open_value_ += part * f.price;
        pos_ += t.is_long ? part : -part;
    }

    void close_part(const Fill& f, double part, double price, Millis time, const QDate& date, bool synthetic) {
        (void)date;
        Trade& t = *cur_;
        Leg leg{synthetic ? 0 : f.id, time, f.side, part, price, 0, f.fee_state, false};
        if (!synthetic) add_fee(f, part, leg);
        t.legs.push_back(leg);
        const int close_leg = int(t.legs.size()) - 1;
        const double dir = t.is_long ? 1 : -1;
        double left = part;
        while (left > kQtyEps && !lots_.empty()) {
            Lot& lot = lots_.front();
            const double m = std::min(left, lot.qty);
            const double gross = dir * (price - lot.price) * m * t.multiplier;
            realised_ += gross;
            t.matches.push_back({lot.leg, close_leg, m, gross});
            lot.qty -= m;
            left -= m;
            if (lot.qty <= kQtyEps) lots_.pop_front();
        }
        closed_qty_ += part;
        close_value_ += part * price;
        pos_ += t.is_long ? -part : part;
        if (std::abs(pos_) <= kQtyEps) pos_ = 0;
    }

    static void settle_fee_state(Trade& t) {
        bool pending = false, any_known = false, not_reported = false, estimated = false;
        for (const auto& l : t.legs) {
            if (l.fill_id == 0) continue;  // the estimate at expiry has no fee
            switch (l.fee_state) {
            case FeeState::Pending: pending = true; break;
            case FeeState::NotReported: not_reported = true; break;
            case FeeState::Estimated: estimated = true; any_known = true; break;
            case FeeState::Reported: any_known = true; break;
            }
        }
        t.fees_complete = !pending && !not_reported;
        (void)any_known;
        // The order the Fees column shows (D14): pending, else not reported, else estimated, else reported.
        t.fee_state = pending        ? FeeState::Pending
                      : not_reported ? FeeState::NotReported
                      : estimated    ? FeeState::Estimated
                                     : FeeState::Reported;
    }

    void finish(Millis time, const QDate& date) {
        Trade& t = *cur_;
        t.closed = true;
        t.close_time = time;
        t.close_date = date;
        t.qty = opened_;
        t.entry = opened_ > 0 ? open_value_ / opened_ : 0;
        t.exit = closed_qty_ > 0 ? close_value_ / closed_qty_ : 0;
        t.gross = realised_;  // the sum of the FIFO matches = (Exit - Entry) x Qty x multiplier (negated for a short)
        t.net = t.gross - t.fees;
        settle_fee_state(t);
        out_.closed.push_back(t);
        cur_.reset();
        pos_ = 0;
        lots_.clear();
    }

    Trades& out_;
    const Env& env_;
    Millis now_;
    std::optional<Trade> cur_;
    double pos_{0};  // signed
    std::deque<Lot> lots_;
    double opened_{0}, open_value_{0}, closed_qty_{0}, close_value_{0}, realised_{0};
};

}  // namespace

namespace {
qint64 opening_fill(const Trade& t) { return t.legs.isEmpty() ? 0 : t.legs.front().fill_id; }
}  // namespace

bool closes_before(const Trade& a, const Trade& b) {
    return a.close_time != b.close_time ? a.close_time < b.close_time : opens_before(a, b);
}

bool opens_before(const Trade& a, const Trade& b) {
    return a.open_time != b.open_time ? a.open_time < b.open_time : opening_fill(a) < opening_fill(b);
}

Trades build_trades(const QVector<Fill>& fills, const Env& env) {
    Trades out;
    const Millis now = env.now ? env.now() : now_ms();
    QHash<QString, QVector<int>> groups;
    QStringList keys;
    for (int i = 0; i < fills.size(); ++i) {
        const auto& f = fills[i];
        const QString key = f.broker + QChar(0x1f) + f.account + QChar(0x1f) + f.symbol;
        auto it = groups.find(key);
        if (it == groups.end()) {
            keys.push_back(key);
            it = groups.insert(key, {});
        }
        it->push_back(i);
    }
    for (const auto& key : keys) {
        auto idx = groups.value(key);
        std::stable_sort(idx.begin(), idx.end(), [&](int a, int b) {
            return fills[a].time != fills[b].time ? fills[a].time < fills[b].time : fills[a].id < fills[b].id;
        });
        Builder b(out, env, now);
        for (int i : idx) b.add(fills[i]);
        b.end();
    }
    std::sort(out.closed.begin(), out.closed.end(), closes_before);
    std::sort(out.open.begin(), out.open.end(), opens_before);
    return out;
}

QString contract_label(const Trade& t) {
    if (!t.option) return t.symbol;
    const QString base = t.root + " " + fmt::strike(t.strike) + t.right;
    if (t.zero_dte) return base + " 0DTE";
    return base + " " + fmt::english_dates().toString(t.expiry, "d MMM yy");
}

QString side_label(const Trade& t) {
    const QString side = t.is_long ? "BUY" : "SELL";
    if (!t.option) return side;
    return side + (t.right == QChar('C') ? " CALL" : " PUT");
}

QString hold_label(Millis ms) {
    const qint64 s = std::max<qint64>(0, ms / 1000);
    if (s < 60) return QString("%1s").arg(s);
    const qint64 m = s / 60;
    if (m < 60) return QString("%1m").arg(m);
    const qint64 h = m / 60;
    if (h < 24) return QString("%1h %2m").arg(h).arg(m % 60, 2, 10, QChar('0'));
    return QString("%1d %2h").arg(h / 24).arg(h % 24);
}

// ---------------------------------------------------------------- selections
QVector<Timeframe> timeframes(const QDate& today) {
    const int y = today.year();
    QVector<Timeframe> out;
    out.push_back({"YTD", y, QDate(y, 1, 1), today, true});
    for (int k = 1; k <= 2; ++k) out.push_back({QString::number(y - k), y - k, QDate(y - k, 1, 1), QDate(y - k, 12, 31), false});
    return out;
}

QVector<int> months(const Timeframe& tf, const QDate& today) {
    QVector<int> out;
    const int last = tf.year < today.year() ? 12 : tf.year == today.year() ? today.month() : 0;
    for (int m = 1; m <= last; ++m) out.push_back(m);
    return out;
}

QDate Selection::first() const {
    if (month < 1 || month > 12 || !from.isValid()) return from;
    return std::max(from, QDate(from.year(), month, 1));
}

QDate Selection::last() const {
    if (month < 1 || month > 12 || !from.isValid()) return to;
    const QDate start(from.year(), month, 1);
    return std::min(to, start.addMonths(1).addDays(-1));
}

bool selected(const Trade& t, const Selection& s) {
    if (!t.closed) return false;
    // One account at a time (D2): a selection without one selects nothing.
    if (s.broker.isEmpty() || t.broker != s.broker || t.account != s.account) return false;
    if (t.close_date < s.first() || t.close_date > s.last()) return false;
    if (!s.underlying.isEmpty() && t.underlying != s.underlying) return false;
    if (s.kind == KindFilter::Options && !t.option) return false;
    if (s.kind == KindFilter::Stocks && t.option) return false;
    return true;
}

QVector<Trade> select(const QVector<Trade>& closed, const Selection& s) {
    QVector<Trade> out;
    for (const auto& t : closed)
        if (selected(t, s)) out.push_back(t);
    return out;
}

QVector<Trade> closing_between(const QVector<Trade>& closed, const Selection& s, const QDate& from, const QDate& to) {
    QVector<Trade> out;
    for (const auto& t : closed)
        if (selected(t, s) && t.close_date >= from && t.close_date <= to) out.push_back(t);
    return out;
}

// ---------------------------------------------------------------- statistics
std::optional<double> median(QVector<double> v) {
    if (v.isEmpty()) return std::nullopt;
    std::sort(v.begin(), v.end());
    const int n = v.size();
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}

namespace {

std::optional<double> mean(const QVector<double>& v) {
    if (v.isEmpty()) return std::nullopt;
    return std::accumulate(v.begin(), v.end(), 0.0) / v.size();
}

QMap<QDate, QPair<double, int>> daily(const QVector<Trade>& list) {
    QMap<QDate, QPair<double, int>> out;
    for (const auto& t : list) {
        auto& d = out[t.close_date];
        d.first += t.net;
        d.second += 1;
    }
    return out;
}

}  // namespace

Summary summarise(const QVector<Trade>& closed, const Selection& s) {
    Summary r;
    const auto list = select(closed, s);
    QVector<double> nets, win_nets, loss_nets, holds;
    for (const auto& t : list) {
        ++r.trades;
        r.gross += t.gross;
        r.net += t.net;
        r.fees += t.fees;
        r.fees_estimated += t.fees_estimated;
        if (!t.fees_complete) r.fees_complete = false;
        for (const auto& l : t.legs) {
            if (l.fill_id == 0) continue;
            if (l.fee_state == FeeState::Reported || l.fee_state == FeeState::Estimated) r.any_fee = true;
            if (l.fee_state == FeeState::Pending) r.fees_pending = true;
        }
        nets.push_back(t.net);
        holds.push_back(double(t.hold()));
        if (t.win()) {
            ++r.wins;
            r.won += t.net;
            win_nets.push_back(t.net);
            if (!r.largest_win || t.net > r.largest_win->net) r.largest_win = Extreme{t.net, t.close_date, contract_label(t)};
        } else if (t.loss()) {
            ++r.losses;
            r.lost += t.net;
            loss_nets.push_back(t.net);
            if (!r.largest_loss || t.net < r.largest_loss->net) r.largest_loss = Extreme{t.net, t.close_date, contract_label(t)};
        } else {
            ++r.scratches;
        }
        if (t.option) {
            ++r.option_trades;
            r.contracts += t.qty;
            if (t.zero_dte) {
                ++r.zero_dte;
                r.zero_dte_contracts += t.qty;
            }
        }
    }
    if (r.wins + r.losses > 0) r.win_rate = double(r.wins) / (r.wins + r.losses);
    if (r.losses > 0 && std::abs(r.lost) > 0) r.profit_factor = r.won / std::abs(r.lost);
    const auto days = daily(list);
    r.days = days.size();
    QVector<double> day_nets;
    for (const auto& d : days) day_nets.push_back(d.first);
    if (r.days > 0) r.avg_day = r.net / r.days;
    r.med_day = median(day_nets);
    if (r.trades > 0) r.avg_trade = r.net / r.trades;
    r.med_trade = median(nets);
    r.avg_win = mean(win_nets);
    r.med_win = median(win_nets);
    r.avg_loss = mean(loss_nets);
    r.med_loss = median(loss_nets);
    if (const auto h = mean(holds)) r.avg_hold = Millis(std::llround(*h));
    if (const auto h = median(holds)) r.med_hold = Millis(std::llround(*h));
    // Max drawdown on the cumulative curve by day, the peak starting at 0.
    double total = 0, peak = 0;
    QDate peak_date;
    for (auto it = days.cbegin(); it != days.cend(); ++it) {
        total += it.value().first;
        if (total > peak) {
            peak = total;
            peak_date = it.key();
        }
        if (total - peak < r.max_drawdown - 1e-9) {
            r.max_drawdown = total - peak;
            r.dd_peak = peak_date;
            r.dd_trough = it.key();
        }
    }
    return r;
}

QVector<CurvePoint> cumulative(const QVector<Trade>& closed, const Selection& s) {
    QVector<CurvePoint> out;
    double total = 0;
    const auto days = daily(select(closed, s));
    for (auto it = days.cbegin(); it != days.cend(); ++it) {
        total += it.value().first;
        out.push_back({it.key(), it.value().first, total, it.value().second});
    }
    return out;
}

QVector<TickerRow> by_ticker(const QVector<Trade>& closed, Selection s) {
    s.underlying.clear();
    QHash<QString, TickerRow> rows;
    for (const auto& t : select(closed, s)) {
        auto& r = rows[t.underlying];
        r.underlying = t.underlying;
        ++r.trades;
        r.net += t.net;
        if (t.win()) ++r.wins;
        if (t.loss()) ++r.losses;
        (t.option ? r.contracts : r.shares) += t.qty;
    }
    QVector<TickerRow> out;
    for (auto& r : rows) {
        if (r.wins + r.losses > 0) r.win_rate = double(r.wins) / (r.wins + r.losses);
        out.push_back(r);
    }
    std::sort(out.begin(), out.end(), [](const TickerRow& a, const TickerRow& b) {
        return std::abs(a.net - b.net) > 1e-9 ? a.net > b.net : a.underlying < b.underlying;
    });
    return out;
}

CallsPuts calls_puts(const QVector<Trade>& closed, const Selection& s) {
    CallsPuts out;
    for (const auto& t : select(closed, s)) {
        if (!t.option) continue;
        RightRow& r = t.right == QChar('C') ? out.calls : out.puts;
        ++r.trades;
        r.net += t.net;
        r.contracts += t.qty;
        if (t.win()) ++r.wins;
        if (t.loss()) ++r.losses;
    }
    for (RightRow* r : {&out.calls, &out.puts})
        if (r->wins + r->losses > 0) r->win_rate = double(r->wins) / (r->wins + r->losses);
    return out;
}

// ---------------------------------------------------------------- calendar
MonthGrid month_grid(const QVector<Trade>& closed, const Selection& s, int year, int month, const Env& env) {
    MonthGrid g;
    g.year = year;
    g.month = month;
    const QDate first(year, month, 1);
    if (!first.isValid()) return g;
    const QDate last = first.addMonths(1).addDays(-1);
    QDate first_weekday = first;
    while (first_weekday.dayOfWeek() > 5) first_weekday = first_weekday.addDays(1);
    QDate last_weekday = last;
    while (last_weekday.dayOfWeek() > 5) last_weekday = last_weekday.addDays(-1);
    Selection whole = s;
    whole.month = 0;
    const auto days = daily(closing_between(closed, whole, first, last));
    for (QDate monday = first_weekday.addDays(1 - first_weekday.dayOfWeek()); monday <= last_weekday; monday = monday.addDays(7)) {
        WeekRow row;
        row.monday = monday;
        for (int i = 0; i < 5; ++i) {
            DayCell& c = row.days[i];
            c.date = monday.addDays(i);
            c.in_month = c.date.month() == month && c.date.year() == year;
            if (!c.in_month) continue;
            if (auto it = days.constFind(c.date); it != days.constEnd()) {
                c.net = it->first;
                c.trades = it->second;
            }
            if (env.holiday) c.holiday = env.holiday(c.date);
            row.total += c.net;
            row.trades += c.trades;
            if (c.trades > 0 && c.net > 0.005) ++g.green;
            if (c.trades > 0 && c.net < -0.005) ++g.red;
        }
        g.net += row.total;
        g.trades += row.trades;
        g.rows.push_back(row);
    }
    if (g.green + g.red > 0) g.win_ratio = double(g.green) / (g.green + g.red);
    return g;
}

std::optional<int> latest_month(const QVector<Trade>& closed, Selection s) {
    s.month = 0;
    std::optional<QDate> latest;
    for (const auto& t : closed)
        if (selected(t, s) && (!latest || t.close_date > *latest)) latest = t.close_date;
    if (!latest) return std::nullopt;
    return latest->month();
}

// ---------------------------------------------------------------- accounts, underlyings, completeness
QVector<Account> accounts(const QVector<Fill>& fills, const std::function<bool(const QString&)>& hidden) {
    QHash<QString, Account> map;
    QHash<QString, bool> hide;
    for (const auto& f : fills) {
        if (hidden) {
            auto it = hide.constFind(f.broker);
            if (it == hide.constEnd()) it = hide.insert(f.broker, hidden(f.broker));
            if (*it) continue;
        }
        auto& a = map[f.broker + "/" + f.account];
        a.broker = f.broker;
        a.account = f.account;
        if (a.paper == market::PaperFlag::Unknown) a.paper = f.paper;
    }
    QVector<Account> out(map.begin(), map.end());
    sort_accounts(out);
    return out;
}

void sort_accounts(QVector<Account>& list) {
    auto rank = [](market::PaperFlag p) { return p == market::PaperFlag::Live ? 0 : p == market::PaperFlag::Paper ? 1 : 2; };
    std::sort(list.begin(), list.end(), [&](const Account& a, const Account& b) {
        if (rank(a.paper) != rank(b.paper)) return rank(a.paper) < rank(b.paper);
        return a.broker != b.broker ? a.broker < b.broker : a.account < b.account;
    });
}

std::optional<Account> default_account(const QVector<Account>& list, const QString& saved_key) {
    if (list.isEmpty()) return std::nullopt;
    for (const auto& a : list)
        if (a.key() == saved_key) return a;
    for (const auto p : {market::PaperFlag::Live, market::PaperFlag::Paper})
        for (const auto& a : list)
            if (a.paper == p) return a;
    return list.front();
}

QStringList underlyings(const QVector<Trade>& closed, Selection s) {
    s.underlying.clear();
    QSet<QString> set;
    for (const auto& t : closed)
        if (selected(t, s)) set.insert(t.underlying);
    QStringList out(set.begin(), set.end());
    out.sort();
    return out;
}

Completeness completeness(const QVector<Trade>& open, const QHash<QString, market::PositionList>& positions, int skipped,
                          const std::function<bool(const QString&, const QString&)>& on_login, const QString& broker,
                          const QString& account, const QVector<Trade>& closed) {
    Completeness c;
    c.skipped = skipped;
    auto wanted = [&](const QString& b, const QString& a) {
        if (!broker.isEmpty() && (b != broker || a != account)) return false;
        return !on_login || on_login(b, a);
    };
    auto key = [](const QString& b, const QString& a, const QString& sym) { return QStringList{b, a, sym}.join(QChar(0x1f)); };
    QMap<QString, Difference> rows;  // sorted by key: broker, account, symbol
    QSet<QString> not_compared;
    for (const auto& t : open) {
        if (t.closed) continue;
        auto list = positions.constFind(t.broker);
        if (list == positions.constEnd() || !list->complete) {
            if (broker.isEmpty() || (t.broker == broker && t.account == account)) not_compared.insert(t.broker);
            continue;
        }
        if (!wanted(t.broker, t.account)) continue;
        auto& d = rows[key(t.broker, t.account, t.symbol)];
        d.broker = t.broker;
        d.account = t.account;
        d.symbol = t.symbol;
        d.journal += t.is_long ? t.open_qty : -t.open_qty;
    }
    for (auto it = positions.constBegin(); it != positions.constEnd(); ++it) {
        if (!it->complete) {
            if (broker.isEmpty() || it.key() == broker) not_compared.insert(it.key());
            continue;
        }
        for (const auto& p : it->positions) {
            if (!p.kind) continue;  // cash, futures, bonds, ...: not compared (D15)
            if (!wanted(it.key(), p.account)) continue;
            QString sym = p.symbol;
            if (*p.kind == InstrumentKind::Option)
                if (auto occ = market::symbology::parse_occ(sym)) sym = market::symbology::occ_compact(*occ);
            auto& d = rows[key(it.key(), p.account, sym)];
            d.broker = it.key();
            d.account = p.account;
            d.symbol = sym;
            d.broker_qty += p.qty;
        }
    }
    // Options the estimate closed at expiry: the broker may list them until its overnight processing.
    QHash<QString, double> expired;  // key -> the quantity that was open at expiry, signed
    for (const auto& t : closed)
        if (t.expired) {
            double at_expiry = 0;
            for (const auto& l : t.legs)
                if (l.fill_id == 0) at_expiry += l.qty;  // the estimate's closing leg
            expired[key(t.broker, t.account, t.symbol)] += t.is_long ? at_expiry : -at_expiry;
        }
    for (auto it = rows.constBegin(); it != rows.constEnd(); ++it) {
        const Difference& d = *it;
        if (std::abs(d.journal - d.broker_qty) <= 1e-6) continue;
        auto e = expired.constFind(it.key());
        if (e != expired.constEnd() && std::abs(d.journal + *e - d.broker_qty) <= 1e-6) continue;
        c.differences.push_back(d);
    }
    c.not_compared = QStringList(not_compared.begin(), not_compared.end());
    c.not_compared.sort();
    return c;
}


QString fee_setting_key(const QString& broker, bool per_share) {
    return QString(per_share ? store::keys::kFeePerSharePrefix : store::keys::kFeePerContractPrefix) + broker;
}

std::optional<double> parse_fee_rate(const QString& text) {
    const QString t = text.trimmed();
    bool ok = false;
    const double v = t.toDouble(&ok);
    if (t.isEmpty() || !ok || !std::isfinite(v) || v < 0) return std::nullopt;
    return v;
}

QString history_start_key(const QString& broker, const QString& account) {
    return store::keys::kHistoryStartPrefix + broker + "." + account;
}

std::optional<Millis> parse_history_start(const QString& text) {
    bool ok = false;
    const qint64 v = text.trimmed().toLongLong(&ok);
    if (!ok || v <= 0) return std::nullopt;
    return v;
}

}  // namespace swa::trades
