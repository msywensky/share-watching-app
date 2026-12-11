// SPDX-License-Identifier: Apache-2.0
#include "ib/ib_options.hpp"

#include <QDateTime>
#include <QDebug>
#include <QPointer>
#include <QSet>
#include <QTimer>

#include <algorithm>
#include <cmath>

#include "ib/ib.hpp"
#include "ibproto/ib_errors.hpp"
#include "market/symbology.hpp"

namespace swa::ib {

namespace {

Millis now_ms() { return QDateTime::currentMSecsSinceEpoch(); }

// Runs `fn` once: the answer, an error and the timeout race, and only the first counts.
template <class R>
std::function<void(R)> once(std::function<void(R)> fn) {
    auto done = std::make_shared<std::atomic<bool>>(false);
    return [fn = std::move(fn), done](R r) {
        if (!done->exchange(true)) fn(std::move(r));
    };
}

market::ChainSpec failed_spec(quint64 generation, market::FetchError err, const QString& message) {
    market::ChainSpec s;
    s.provider = kId;
    s.feed = "ib";
    s.generation = generation;
    s.error = err;
    s.message = message;
    return s;
}

market::ChainContracts failed_contracts(quint64 generation, market::FetchError err, const QString& message) {
    market::ChainContracts r;
    r.generation = generation;
    r.error = err;
    r.message = message;
    return r;
}

// Adjusted or non-standard deliverables: a multiplier other than 100, or a class with a digit ("AAPL1", "2AAPL").
bool standard_class(const QString& trading_class, double multiplier) {
    if (std::abs(multiplier - 100) > 1e-9) return false;
    return std::none_of(trading_class.begin(), trading_class.end(), [](QChar c) { return c.isDigit(); });
}

double multiplier_of(const QString& s) {
    bool ok = false;
    const double m = s.toDouble(&ok);
    return ok && m > 0 ? m : 100.0;
}

}  // namespace

IbOptionChainProvider::IbOptionChainProvider(IbClient& client, IbContracts& contracts, market::BrokerContractCache& cache,
                                             market::MarketCalendar& cal, QObject* parent)
    : QObject(parent), client_(client), contracts_(contracts), cache_(cache), cal_(cal) {
    client_.on_message(ibproto::msg_in::SecDefOptParam, [this](ibproto::FieldReader& r) {
        ibproto::OptionParams p;
        if (!ibproto::decode_sec_def_opt_param(r, p)) return;
        std::lock_guard l(m_);
        if (auto it = sec_defs_.find(p.req_id); it != sec_defs_.end()) it->second.got.push_back(std::move(p));
    });
    client_.on_message(ibproto::msg_in::SecDefOptParamEnd, [this](ibproto::FieldReader& r) {
        int id = 0;
        if (ibproto::decode_sec_def_opt_param_end(r, id)) finish_sec_def(id, market::FetchError::None, {});
    });
    client_.on_error([this](const ibproto::ErrorMsg& e) {
        if (e.id < 0) return;
        const auto cls = ibproto::classify_error(e.code, e.text);
        if (cls == ibproto::ErrorClass::Informational) return;
        {
            std::lock_guard l(m_);
            if (!sec_defs_.count(e.id)) return;
        }
        const auto err = cls == ibproto::ErrorClass::NoSecurityDefinition ? market::FetchError::UnknownSymbol
                         : cls == ibproto::ErrorClass::NotConnected       ? market::FetchError::Disconnected
                                                                          : market::FetchError::Other;
        finish_sec_def(e.id, err, QString("IB error %1: %2").arg(e.code).arg(e.text));
    });
    client_.on_lost([this] {
        std::unordered_map<int, SecDef> all;
        {
            std::lock_guard l(m_);
            all.swap(sec_defs_);
        }
        for (auto& [id, s] : all) s.done(failed_spec(s.generation, market::FetchError::Disconnected, "The IB connection was lost"));
    });
}

QString IbOptionChainProvider::id() const { return kId; }

// ================================================================ parsing
market::ChainSpec IbOptionChainProvider::spec_from(const QVector<ibproto::OptionParams>& params, const QDate& today) {
    market::ChainSpec spec;
    spec.provider = kId;
    spec.feed = "ib";
    QSet<QDate> expiries;
    QSet<double> strikes;
    QSet<QString> seen;
    for (const auto& p : params) {
        if (p.exchange != "SMART") continue;  // the same chain once per exchange: SMART routes to all of them
        for (const auto& e : p.expirations) {
            const QDate d = QDate::fromString(e.left(8), "yyyyMMdd");
            if (d.isValid() && (!today.isValid() || d >= today)) expiries.insert(d);
        }
        for (double k : p.strikes)
            if (k > 0) strikes.insert(k);
        const QString root = p.trading_class.trimmed().toUpper();
        if (root.isEmpty() || seen.contains(root)) continue;
        seen.insert(root);
        const double m = multiplier_of(p.multiplier);
        spec.roots.push_back({root, m, standard_class(root, m)});
    }
    spec.expiries = QVector<QDate>(expiries.begin(), expiries.end());
    spec.strikes = QVector<double>(strikes.begin(), strikes.end());
    std::sort(spec.expiries.begin(), spec.expiries.end());
    std::sort(spec.strikes.begin(), spec.strikes.end());
    std::sort(spec.roots.begin(), spec.roots.end(), [](const auto& a, const auto& b) { return a.root < b.root; });
    return spec;
}

std::optional<Instrument> IbOptionChainProvider::instrument_from(const ibproto::ContractDetails& d, InstrumentId underlying) {
    const auto& c = d.contract;
    if (c.sec_type != "OPT" || c.con_id <= 0) return std::nullopt;
    const auto occ = market::symbology::parse_occ(c.local_symbol);
    if (!occ) return std::nullopt;
    Instrument in;
    in.code = market::symbology::occ_compact(*occ);
    in.kind = InstrumentKind::Option;
    in.exchange = "USOPT";
    in.currency = c.currency.isEmpty() ? QString("USD") : c.currency;
    in.underlying = underlying;
    in.expiry = occ->expiry;
    in.strike = c.strike > 0 ? c.strike : occ->strike;
    in.right = occ->right;
    in.multiplier = multiplier_of(c.multiplier);
    in.option_root = c.trading_class.isEmpty() ? occ->root : c.trading_class.trimmed().toUpper();
    return in;
}

ibproto::Contract IbOptionChainProvider::chain_request(const Instrument& underlying, const QDate& expiry, const QString& root) {
    ibproto::Contract c;
    c.sec_type = "OPT";
    c.symbol = market::symbology::to_ib_stock(underlying.code).value_or(QString());
    c.last_trade_or_month = expiry.toString("yyyyMMdd");
    c.exchange = "SMART";
    c.currency = underlying.currency.isEmpty() ? QString("USD") : underlying.currency;
    c.trading_class = root;
    return c;  // strike 0 and right blank: every contract of the expiry
}

// ================================================================ expiries
void IbOptionChainProvider::expiries(const Instrument& underlying, quint64 generation, std::function<void(market::ChainSpec)> done) {
    auto finish = once<market::ChainSpec>(std::move(done));
    QTimer::singleShot(timeout_ms_, this, [finish, generation, sym = underlying.symbol()] {
        finish(failed_spec(generation, market::FetchError::Other, "IB did not send the option parameters of " + sym + " in time"));
    });
    if (!client_.connected()) {
        finish(failed_spec(generation, market::FetchError::Disconnected, "Not connected to IB"));
        return;
    }
    const QDate today = cal_.trading_date("USOPT", now_ms());
    QPointer<IbOptionChainProvider> self(this);
    contracts_.resolve(underlying, [self, finish, generation, today, sym = underlying.symbol()](std::optional<ResolvedContract> rc) {
        if (!self) return;
        if (!rc || rc->contract.con_id <= 0) {
            finish(self->client_.connected() ? failed_spec(generation, market::FetchError::UnknownSymbol, "IB has no contract for " + sym)
                                             : failed_spec(generation, market::FetchError::Disconnected, "Not connected to IB"));
            return;
        }
        const ibproto::Contract stock = rc->contract;
        self->client_.post(
            [self, stock, finish, generation, today](ibproto::Connection& c) {
                if (!self) return;
                const int id = c.next_request_id();
                {
                    std::lock_guard l(self->m_);
                    self->sec_defs_[id] = SecDef{{}, finish, generation, today};
                }
                ++self->requests_;
                c.send(ibproto::encode_req_sec_def_opt_params(id, stock.symbol, "", "STK", stock.con_id));
            },
            [finish, generation] { finish(failed_spec(generation, market::FetchError::Disconnected, "Not connected to IB")); });
    });
}

void IbOptionChainProvider::finish_sec_def(int req_id, market::FetchError err, const QString& message) {
    SecDef s;
    {
        std::lock_guard l(m_);
        const auto it = sec_defs_.find(req_id);
        if (it == sec_defs_.end()) return;
        s = std::move(it->second);
        sec_defs_.erase(it);
    }
    if (err != market::FetchError::None) {
        qWarning().noquote() << "IB option parameters failed:" << message;
        s.done(failed_spec(s.generation, err, message));
        return;
    }
    market::ChainSpec spec = spec_from(s.got, s.today);
    spec.generation = s.generation;
    s.done(spec);
}

// ================================================================ contracts
void IbOptionChainProvider::contracts(const Instrument& underlying, const QDate& expiry, const QString& root, quint64 generation,
                                      std::function<void(market::ChainContracts)> done) {
    auto finish = once<market::ChainContracts>(std::move(done));
    const QString what = QString("%1 %2%3").arg(underlying.symbol(), expiry.toString(Qt::ISODate), root.isEmpty() ? QString() : " " + root);
    QTimer::singleShot(timeout_ms_, this, [finish, generation, what] {
        finish(failed_contracts(generation, market::FetchError::Other, "IB did not send the option contracts of " + what + " in time"));
    });
    const ibproto::Contract asked = chain_request(underlying, expiry, root);
    if (asked.symbol.isEmpty()) {
        finish(failed_contracts(generation, market::FetchError::UnknownSymbol, "IB cannot be asked for options on " + underlying.symbol()));
        return;
    }
    if (!client_.connected()) {
        finish(failed_contracts(generation, market::FetchError::Disconnected, "Not connected to IB"));
        return;
    }
    QPointer<IbOptionChainProvider> self(this);
    const InstrumentId und = underlying.id;
    contracts_.details(asked, [self, finish, generation, und, expiry, what](IbContracts::Details got, bool ok) {
        if (!self) return;
        if (!ok) {
            finish(self->client_.connected() ? failed_contracts(generation, market::FetchError::UnknownSymbol, "IB has no option contracts for " + what)
                                             : failed_contracts(generation, market::FetchError::Disconnected, "Not connected to IB"));
            return;
        }
        market::ChainContracts r;
        r.generation = generation;
        QVector<store::BrokerContractRow> rows;
        int skipped = 0;
        for (const auto& d : got) {
            const auto in = instrument_from(d, und);
            if (!in || in->expiry != expiry) {
                ++skipped;
                continue;
            }
            r.contracts.push_back({*in, kNaN, {}});  // open interest streams with the row (generic tick 101)
            rows.push_back(IbContracts::to_row(*in, IbContracts::from_details(d, "SMART")));
        }
        // The IB details (contract ids) go to the cache: streaming a row later needs no contract request.
        if (!rows.isEmpty()) self->cache_.put_many(rows);
        qInfo().noquote() << "IB option contracts:" << what << r.contracts.size() << "contracts"
                          << (skipped ? QString("(%1 skipped: not an OCC option of that expiry)").arg(skipped) : QString());
        finish(r);
    });
}

}  // namespace swa::ib
