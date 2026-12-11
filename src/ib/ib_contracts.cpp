// SPDX-License-Identifier: Apache-2.0
#include "ib/ib_contracts.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QJsonValue>

#include "ibproto/ib_errors.hpp"
#include "market/symbology.hpp"

namespace swa::ib {

QString IbContracts::primary_exchange_for_ib(const QString& venue) {
    const QString v = venue.trimmed().toUpper();
    if (v == "NASDAQ" || v == "NYSE" || v == "ARCA" || v == "AMEX" || v == "BATS" || v == "IEX") return v;
    if (v == "NYSE ARCA") return "ARCA";
    if (v == "NYSE AMERICAN") return "AMEX";
    return {};  // unknown venue: let SMART resolve it
}

std::optional<ibproto::Contract> IbContracts::request_for(const Instrument& in) {
    ibproto::Contract c;
    c.exchange = "SMART";
    c.currency = in.currency.isEmpty() ? QString("USD") : in.currency;
    if (in.is_option()) {
        const auto occ = market::symbology::parse_occ(in.code);
        if (!occ) return std::nullopt;
        c.sec_type = "OPT";
        c.local_symbol = market::symbology::occ_padded(*occ);
        return c;
    }
    const auto ib_symbol = market::symbology::to_ib_stock(in.code);
    if (!ib_symbol) return std::nullopt;
    c.sec_type = "STK";
    c.symbol = *ib_symbol;
    c.primary_exchange = primary_exchange_for_ib(in.primary_exchange);
    return c;
}

store::BrokerContractRow IbContracts::to_row(const Instrument& in, const ResolvedContract& rc) {
    const auto& c = rc.contract;
    QJsonObject d;
    d["conId"] = double(c.con_id);
    d["symbol"] = c.symbol;
    d["secType"] = c.sec_type;
    d["lastTradeOrMonth"] = c.last_trade_or_month;
    d["strike"] = c.strike;
    d["right"] = c.right;
    d["multiplier"] = c.multiplier;
    d["exchange"] = c.exchange;
    d["primaryExchange"] = c.primary_exchange;
    d["currency"] = c.currency;
    d["localSymbol"] = c.local_symbol;
    d["tradingClass"] = c.trading_class;
    d["minTick"] = rc.min_tick;
    d["marketRuleIds"] = rc.market_rule_ids;
    d["validExchanges"] = rc.valid_exchanges;
    d["liquidHours"] = rc.liquid_hours;
    d["tradingHours"] = rc.trading_hours;
    d["timeZoneId"] = rc.time_zone_id;
    d["underConId"] = double(rc.under_con_id);
    return {"ib", in.code, QString::number(c.con_id), true, d, QDateTime::currentMSecsSinceEpoch()};
}

std::optional<ResolvedContract> IbContracts::from_row(const store::BrokerContractRow& row) {
    const QJsonObject& d = row.detail;
    const qint64 con_id = qint64(d.value("conId").toDouble());
    if (row.broker != "ib" || con_id <= 0) return std::nullopt;
    ResolvedContract rc;
    auto& c = rc.contract;
    c.con_id = con_id;
    c.symbol = d.value("symbol").toString();
    c.sec_type = d.value("secType").toString();
    c.last_trade_or_month = d.value("lastTradeOrMonth").toString();
    c.strike = d.value("strike").toDouble();
    c.right = d.value("right").toString();
    c.multiplier = d.value("multiplier").toString();
    c.exchange = d.value("exchange").toString();
    c.primary_exchange = d.value("primaryExchange").toString();
    c.currency = d.value("currency").toString();
    c.local_symbol = d.value("localSymbol").toString();
    c.trading_class = d.value("tradingClass").toString();
    rc.min_tick = d.value("minTick").toDouble();
    rc.market_rule_ids = d.value("marketRuleIds").toString();
    rc.valid_exchanges = d.value("validExchanges").toString();
    rc.liquid_hours = d.value("liquidHours").toString();
    rc.trading_hours = d.value("tradingHours").toString();
    rc.time_zone_id = d.value("timeZoneId").toString();
    rc.under_con_id = qint64(d.value("underConId").toDouble());
    return rc;
}

int ResolvedContract::market_rule_for(const QString& exchange) const {
    const QStringList rules = market_rule_ids.split(',', Qt::SkipEmptyParts);
    const QStringList exchanges = valid_exchanges.split(',', Qt::SkipEmptyParts);
    if (rules.isEmpty()) return 0;
    if (rules.size() == exchanges.size())
        for (int i = 0; i < exchanges.size(); ++i)
            if (exchanges[i].trimmed().compare(exchange, Qt::CaseInsensitive) == 0) return rules[i].trimmed().toInt();
    // Every exchange on one rule (common for stocks): that rule.
    for (const auto& r : rules)
        if (r.trimmed() != rules.front().trimmed()) return 0;
    return rules.front().trimmed().toInt();
}

IbContracts::IbContracts(IbClient& client, market::BrokerContractCache& cache) : client_(client), cache_(cache) {
    client_.on_message(ibproto::msg_in::ContractData, [this](ibproto::FieldReader& r) {
        ibproto::ContractDetails d;
        if (!ibproto::decode_contract_data(r, d)) return;
        std::lock_guard l(m_);
        if (auto it = pending_.find(d.req_id); it != pending_.end()) it->second.got.push_back(std::move(d));
    });
    client_.on_message(ibproto::msg_in::ContractDataEnd, [this](ibproto::FieldReader& r) {
        int id = 0;
        if (ibproto::decode_contract_data_end(r, id)) finish(id, true);
    });
    client_.on_error([this](const ibproto::ErrorMsg& e) {
        if (e.id < 0) return;
        const auto cls = ibproto::classify_error(e.code, e.text);
        if (cls == ibproto::ErrorClass::NoSecurityDefinition || cls == ibproto::ErrorClass::NotConnected) finish(e.id, false);
    });
    client_.on_lost([this] { fail_all(); });
}

void IbContracts::finish(int req_id, bool ok) {
    Pending p;
    {
        std::lock_guard l(m_);
        const auto it = pending_.find(req_id);
        if (it == pending_.end()) return;
        p = std::move(it->second);
        pending_.erase(it);
    }
    if (p.all) {
        auto all = std::move(p.all);
        for (auto& d : p.got) d.contract.exchange = p.asked.exchange;
        QMetaObject::invokeMethod(qApp, [all = std::move(all), got = std::move(p.got), ok] { all(got, ok); }, Qt::QueuedConnection);
        return;
    }
    std::optional<ResolvedContract> best;
    if (ok) {
        // Exactly one answer, or the one whose local symbol is the one asked for. Anything else is ambiguous.
        const ibproto::ContractDetails* pick = nullptr;
        if (p.got.size() == 1) {
            pick = &p.got.front();
        } else if (!p.asked.local_symbol.isEmpty()) {
            for (const auto& d : p.got)
                if (d.contract.local_symbol == p.asked.local_symbol) pick = pick ? nullptr : &d;
        }
        if (pick && pick->contract.con_id > 0) {
            best = from_details(*pick, p.asked.exchange);
        } else {
            qWarning().noquote() << "IB: contract for" << p.symbol << "is" << (p.got.empty() ? "unknown" : "ambiguous") << "(" << p.got.size() << "answers)";
        }
    }
    std::optional<store::BrokerContractRow> row;
    if (best) row = to_row(p.instrument, *best);
    auto complete = std::move(p.complete);
    QMetaObject::invokeMethod(qApp, [complete = std::move(complete), row] { complete(row); }, Qt::QueuedConnection);
}

ResolvedContract IbContracts::from_details(const ibproto::ContractDetails& d, const QString& asked_exchange) {
    ResolvedContract rc;
    rc.contract = d.contract;
    rc.contract.exchange = asked_exchange;  // the answer carries the routing exchange we asked for
    rc.min_tick = d.min_tick;
    rc.market_rule_ids = d.market_rule_ids;
    rc.valid_exchanges = d.valid_exchanges;
    rc.liquid_hours = d.liquid_hours;
    rc.trading_hours = d.trading_hours;
    rc.time_zone_id = d.time_zone_id;
    rc.under_con_id = d.under_con_id;
    return rc;
}

void IbContracts::details(const ibproto::Contract& asked, std::function<void(Details, bool)> done) {
    auto once = std::make_shared<std::atomic<bool>>(false);
    auto finish_once = [done = std::move(done), once](Details got, bool ok) {
        if (!once->exchange(true)) done(std::move(got), ok);
    };
    client_.post(
        [this, asked, finish_once](ibproto::Connection& c) {
            const int id = c.next_request_id();
            {
                std::lock_guard l(m_);
                Pending p;
                p.symbol = asked.symbol + " " + asked.sec_type + " " + asked.last_trade_or_month;
                p.asked = asked;
                p.all = finish_once;
                pending_[id] = std::move(p);
            }
            ++requests_;
            c.send(ibproto::encode_req_contract_data(id, asked));
        },
        [finish_once] {
            QMetaObject::invokeMethod(qApp, [finish_once] { finish_once({}, false); }, Qt::QueuedConnection);
        });
}

void IbContracts::fail_all() {
    std::unordered_map<int, Pending> all;
    {
        std::lock_guard l(m_);
        all.swap(pending_);
    }
    for (auto& [id, p] : all) {
        if (p.all) {
            QMetaObject::invokeMethod(qApp, [fn = std::move(p.all)] { fn({}, false); }, Qt::QueuedConnection);
            continue;
        }
        auto complete = std::move(p.complete);
        QMetaObject::invokeMethod(qApp, [complete = std::move(complete)] { complete(std::nullopt); }, Qt::QueuedConnection);
    }
}

void IbContracts::resolve(const Instrument& in, std::function<void(std::optional<ResolvedContract>)> done, qint64 max_age_ms) {
    // One completion path for a cache hit, an answer from IB and nothing: queued to the GUI thread.
    auto deliver = [done = std::move(done)](std::optional<ResolvedContract> rc) {
        QMetaObject::invokeMethod(qApp, [done, rc = std::move(rc)] { done(rc); }, Qt::QueuedConnection);
    };
    const auto asked = request_for(in);
    if (!asked) {
        deliver(std::nullopt);
        return;
    }
    cache_.resolve(
        "ib", in.code, max_age_ms,
        [this, in, asked = *asked](std::function<void(std::optional<store::BrokerContractRow>)> complete) {
            // A shared pointer so exactly one of "answered" and "unavailable" completes it.
            auto once = std::make_shared<std::atomic<bool>>(false);
            auto finish_once = [complete, once](std::optional<store::BrokerContractRow> row) {
                if (!once->exchange(true)) complete(std::move(row));
            };
            client_.post(
                [this, in, asked, finish_once](ibproto::Connection& c) {
                    const int id = c.next_request_id();
                    {
                        std::lock_guard l(m_);
                        pending_[id] = Pending{in.code, asked, {}, finish_once, in};
                    }
                    ++requests_;
                    c.send(ibproto::encode_req_contract_data(id, asked));
                },
                [finish_once] {
                    QMetaObject::invokeMethod(qApp, [finish_once] { finish_once(std::nullopt); }, Qt::QueuedConnection);
                });
        },
        [deliver](std::optional<store::BrokerContractRow> row) {
            deliver(row ? from_row(*row) : std::nullopt);
        });
}

}  // namespace swa::ib
