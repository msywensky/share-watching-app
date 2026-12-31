// SPDX-License-Identifier: Apache-2.0
#include "trading/journal.hpp"

#include <QCryptographicHash>
#include <QDate>
#include <QDateTime>
#include <QSet>
#include <QJsonArray>
#include <QJsonDocument>

#include <cmath>
#include <map>

#include "store/db.hpp"
#include "store/stores.hpp"
#include "trading/order_state.hpp"

namespace swa::orders {

using market::OrderState;

QString op_kind_name(market::OrderOp::Kind k) {
    switch (k) {
    case market::OrderOp::Place: return "place";
    case market::OrderOp::Amend: return "amend";
    case market::OrderOp::Cancel: return "cancel";
    }
    return "place";
}

QString paper_name(market::PaperFlag p) {
    switch (p) {
    case market::PaperFlag::Paper: return "paper";
    case market::PaperFlag::Live: return "live";
    case market::PaperFlag::Unknown: return "unknown";
    }
    return "unknown";
}

market::PaperFlag paper_from_name(const QString& s) {
    if (s == "paper") return market::PaperFlag::Paper;
    if (s == "live") return market::PaperFlag::Live;
    return market::PaperFlag::Unknown;
}

namespace {

QJsonValue num(double v) { return std::isfinite(v) ? QJsonValue(v) : QJsonValue(); }
double num_from(const QJsonValue& v) { return v.isDouble() ? v.toDouble() : kNaN; }

// B9: an order's trigger (market::PriceTrigger), in the request and in a status event's details.
QJsonObject trigger_to_json(const market::PriceTrigger& t) {
    QJsonObject j;
    j["instrument"] = qint64(t.instrument);
    j["symbol"] = t.symbol;
    j["ref"] = t.contract_ref;
    j["above"] = t.at_or_above;
    j["price"] = num(t.price);
    j["method"] = market::trigger_method_key(t.method);
    j["rth"] = t.regular_hours_only;
    return j;
}

// A trigger that can't be read in full keeps no contract and no price: it is still there, so the order is never taken for
// one without a trigger, and it is incomplete, so the order service and the routers refuse to send it (fail closed).
market::PriceTrigger trigger_from_json(const QJsonObject& j) {
    market::PriceTrigger t;
    const auto method = market::trigger_method_from_key(j["method"].toString());
    const bool whole = j["ref"].isString() && j["price"].isDouble() && j["above"].isBool() && j["rth"].isBool() && method;
    if (!whole) return t;
    t.instrument = j["instrument"].toInteger();
    t.symbol = j["symbol"].toString();
    t.contract_ref = j["ref"].toString();
    t.at_or_above = j["above"].toBool();
    t.price = num_from(j["price"]);
    t.method = *method;
    t.regular_hours_only = j["rth"].toBool();
    return t;
}

QString text_of(const QJsonObject& o) { return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)); }
QJsonObject obj_of(const QString& s) { return QJsonDocument::fromJson(s.toUtf8()).object(); }

}  // namespace

QJsonObject request_to_json(const market::OrderRequest& r) {
    QJsonObject in;
    in["id"] = qint64(r.instrument.id);
    in["symbol"] = r.instrument.code;
    in["exchange"] = r.instrument.exchange;
    in["name"] = r.instrument.name;
    in["kind"] = kind_name(r.instrument.kind);
    in["currency"] = r.instrument.currency;
    in["multiplier"] = r.instrument.multiplier;
    if (r.instrument.is_option()) {
        in["underlying"] = qint64(r.instrument.underlying);
        in["expiry"] = r.instrument.expiry.toString(Qt::ISODate);
        in["strike"] = num(r.instrument.strike);
        in["right"] = QString(r.instrument.right);
        in["root"] = r.instrument.option_root;
    }
    QJsonObject c;
    c["ref"] = r.contract.ref;
    c["tradable"] = r.contract.tradable;
    c["standard"] = r.contract.standard;
    c["multiplier"] = r.contract.multiplier;
    QJsonArray ladder;
    for (const auto& [from, inc] : r.contract.ladder.tiers) ladder.append(QJsonArray{from, inc});
    c["ladder"] = ladder;
    QJsonObject o;
    o["broker"] = r.broker;
    o["account"] = r.account;
    o["instrument"] = in;
    o["contract"] = c;
    o["side"] = r.side == market::Side::Buy ? "BUY" : "SELL";
    o["quantity"] = r.quantity;
    o["type"] = market::order_type_code(r.type);
    o["limit"] = num(r.limit_price);
    // Written only for a stop type (B1), so an order without one hashes as it did before.
    if (market::has_stop(r.type)) o["stop"] = num(r.stop_price);
    o["tif"] = "DAY";
    o["order_ref"] = r.order_ref;
    // Written only when decided (A4), so a request without it hashes as it did before.
    if (r.effect != market::PositionEffect::Unset) o["effect"] = r.effect == market::PositionEffect::Close ? "close" : "open";
    // A bracket's leg (B2), written only on one, so a single order hashes as it did before. The id and the parent are set
    // when the bracket is sent, after its confirmation's hash: the hash binds the role, the payload records all three.
    if (r.bracket_role != market::BracketRole::None) o["bracket_role"] = market::bracket_role_key(r.bracket_role);
    if (!r.bracket_id.isEmpty()) o["bracket_id"] = r.bracket_id;
    if (!r.parent_ref.isEmpty()) o["parent_ref"] = r.parent_ref;
    // B9: written only on an order that has one, so every other payload, and its hash, is as before.
    if (r.trigger) o["trigger"] = trigger_to_json(*r.trigger);
    // Decision 0020: an option bracket's legs say what their exits' prices are in. Written only there, so a stock's
    // payload, and its hash, is as before.
    if (r.exit_basis != market::ExitBasis::Own) o["exit_basis"] = market::exit_basis_key(r.exit_basis);
    // Decision 0024: one of a pair of exits without an entry. Written only there, so every other payload is as before.
    if (r.exits_only) o["exits_only"] = true;
    if (r.closes_only) o["closes_only"] = true;
    return o;
}

market::OrderRequest request_from_json(const QJsonObject& o) {
    market::OrderRequest r;
    r.broker = o["broker"].toString();
    r.account = o["account"].toString();
    const auto in = o["instrument"].toObject();
    r.instrument.id = in["id"].toInteger();
    r.instrument.code = in["symbol"].toString();
    r.instrument.exchange = in["exchange"].toString("US");
    r.instrument.name = in["name"].toString();
    r.instrument.kind = kind_from(in["kind"].toString());
    r.instrument.currency = in["currency"].toString("USD");
    r.instrument.multiplier = in["multiplier"].toDouble(1);
    if (r.instrument.is_option()) {
        r.instrument.underlying = in["underlying"].toInteger();
        r.instrument.expiry = QDate::fromString(in["expiry"].toString(), Qt::ISODate);
        r.instrument.strike = num_from(in["strike"]);
        const QString right = in["right"].toString();
        if (!right.isEmpty()) r.instrument.right = right.at(0);
        r.instrument.option_root = in["root"].toString();
    }
    const auto c = o["contract"].toObject();
    r.contract.ref = c["ref"].toString();
    r.contract.tradable = c["tradable"].toBool();
    r.contract.standard = c["standard"].toBool(true);
    r.contract.multiplier = c["multiplier"].toDouble(1);
    for (const auto& t : c["ladder"].toArray()) {
        const auto a = t.toArray();
        if (a.size() == 2) r.contract.ladder.tiers.push_back({a[0].toDouble(), a[1].toDouble()});
    }
    r.side = o["side"].toString() == "SELL" ? market::Side::Sell : market::Side::Buy;
    r.quantity = o["quantity"].toDouble();
    r.type = market::order_type_from_code(o["type"].toString()).value_or(market::OrderType::Limit);
    r.limit_price = num_from(o["limit"]);
    r.stop_price = num_from(o["stop"]);
    r.tif = market::Tif::Day;
    r.order_ref = o["order_ref"].toString();
    const QString effect = o["effect"].toString();
    r.effect = effect == "close" ? market::PositionEffect::Close : effect == "open" ? market::PositionEffect::Open : market::PositionEffect::Unset;
    r.bracket_role = market::bracket_role_from_key(o["bracket_role"].toString());
    r.bracket_id = o["bracket_id"].toString();
    r.parent_ref = o["parent_ref"].toString();
    r.exits_only = o["exits_only"].toBool();
    r.closes_only = o["closes_only"].toBool();
    if (o.contains("trigger")) r.trigger = trigger_from_json(o["trigger"].toObject());
    // Decision 0020. An option bracket's leg without the key was written before premium exits existed, when only B10 could
    // write one: its exits waited for the underlying. Whether its group really has that shape is checked where it is used
    // (OrderService::bracket_problem), never guessed from a trigger here.
    if (o.contains("exit_basis")) r.exit_basis = market::exit_basis_from_key(o["exit_basis"].toString());
    else if (r.instrument.is_option() && r.bracket_role != market::BracketRole::None) r.exit_basis = market::ExitBasis::Underlying;
    return r;
}

QByteArray payload_hash(market::OrderOp::Kind kind, const market::OrderRequest& r, const QString& broker_order_id) {
    QJsonObject o;
    o["kind"] = op_kind_name(kind);
    o["request"] = request_to_json(r);
    o["broker_order_id"] = broker_order_id;
    return QCryptographicHash::hash(QJsonDocument(o).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex();
}

// ================================================================ OrderJournal
OrderJournal::OrderJournal(store::UserStore& user) : user_(user) {}

bool OrderJournal::record_op(const market::OrderOp& op, Millis now, const QJsonObject& acks) { return record_ops({op}, now, acks); }

bool OrderJournal::record_ops(const QVector<market::OrderOp>& ops, Millis now, const QJsonObject& acks) {
    if (fail_next_) {
        fail_next_ = false;
        return false;
    }
    // All of them or none (a bracket's three legs, B2): one job, inside a savepoint, so a failed insert rolls back the ones
    // before it without touching the other jobs of the writer's batch.
    bool all = true;
    const bool committed = user_.writer().run([&](store::Db& db) {
        db.exec("SAVEPOINT record_ops");
        for (const auto& op : ops)
            if (!insert_op(db, op, now, acks)) {
                all = false;
                break;
            }
        if (all) db.exec("RELEASE record_ops");
        else {
            db.exec("ROLLBACK TO record_ops");
            db.exec("RELEASE record_ops");
        }
    });
    return all && committed;
}

bool OrderJournal::insert_op(store::Db& db, const market::OrderOp& op, Millis now, const QJsonObject& acks) {
    QJsonObject payload;
    payload["kind"] = op_kind_name(op.kind);
    payload["request"] = request_to_json(op.request);
    payload["broker_order_id"] = op.broker_order_id;
    payload["replaces_ref"] = op.replaces_ref;
    auto s = db.prepare(
            "INSERT INTO order_op (op_id, kind, order_ref, replaces_ref, profile, broker, account, paper, broker_order_id, "
            "connection_generation, payload_json, payload_hash, acks_json, created_at, client_id) "
            "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15)");
        s.bind(1, op.op_id).bind(2, op_kind_name(op.kind)).bind(3, op.request.order_ref);
        if (op.replaces_ref.isEmpty()) s.bind_null(4);
        else s.bind(4, op.replaces_ref);
        s.bind(5, op.profile).bind(6, op.request.broker).bind(7, op.account).bind(8, paper_name(op.paper));
        if (op.broker_order_id.isEmpty()) s.bind_null(9);
        else s.bind(9, op.broker_order_id);
        s.bind(10, qint64(op.connection_generation)).bind(11, text_of(payload)).bind(12, QString::fromLatin1(op.payload_hash));
        s.bind(13, text_of(acks)).bind(14, now);
        // An integer column: IB's client id is a number, and SQLite stores the text as one.
        if (op.client_id.isEmpty()) s.bind_null(15);
        else s.bind(15, op.client_id);
        return s.run();
}

void OrderJournal::mark_dispatched(const QString& op_id, Millis at, const QString& broker_order_id) {
    user_.writer().post([op_id, at, broker_order_id](store::Db& db) {
        auto s = db.prepare("UPDATE order_op SET dispatched_at = ?1, broker_order_id = COALESCE(?2, broker_order_id) WHERE op_id = ?3");
        s.bind(1, at);
        if (broker_order_id.isEmpty()) s.bind_null(2);
        else s.bind(2, broker_order_id);
        s.bind(3, op_id).run();
    });
}

void OrderJournal::append_update(const QString& order_ref, const market::OrderUpdate& u, const QString& op_id) {
    QJsonObject raw;
    if (!u.message.isEmpty()) raw["message"] = u.message;
    if (u.warning_only) raw["warning"] = true;
    if (!u.app_owned) raw["outside"] = true;
    if (u.replaced_by) raw["replaced_by"] = u.replaced_by->order_ref;
    if (u.details) {
        raw["symbol"] = u.details->symbol;
        raw["side"] = u.details->side == market::Side::Buy ? "BUY" : "SELL";
        raw["quantity"] = u.details->quantity;
        raw["type"] = market::order_type_code(u.details->type);
        raw["limit"] = num(u.details->limit_price);
        if (market::has_stop(u.details->type)) raw["stop"] = num(u.details->stop_price);
        // B9: the order's conditions as the broker reported them, so a restart knows they were changed outside the app.
        if (u.details->trigger) raw["trigger"] = trigger_to_json(*u.details->trigger);
        if (u.details->conditions_unread) raw["conditions"] = "unread";
    }
    const QString source = u.source.isEmpty() ? QString("order_status") : u.source;
    const Millis at = u.time ? u.time : QDateTime::currentMSecsSinceEpoch();
    const QString state = u.warning_only ? QString() : market::order_state_key(u.state);
    user_.writer().post([=](store::Db& db) {
        auto s = db.prepare(
            "INSERT INTO order_event (order_ref, source, state, broker_status, filled, avg_fill, at, raw_json, account, "
            "broker_order_id, perm_ref, op_id, remaining) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13)");
        s.bind(1, order_ref).bind(2, source);
        if (state.isEmpty()) s.bind_null(3);
        else s.bind(3, state);
        if (u.broker_status.isEmpty()) s.bind_null(4);
        else s.bind(4, u.broker_status);
        s.bind(5, u.filled).bind(6, u.avg_fill > 0 ? u.avg_fill : kNaN).bind(7, at).bind(8, text_of(raw)).bind(9, u.account);
        if (u.handle.broker_order_id.isEmpty()) s.bind_null(10);
        else s.bind(10, u.handle.broker_order_id);
        if (u.perm_ref.isEmpty()) s.bind_null(11);
        else s.bind(11, u.perm_ref);
        if (op_id.isEmpty()) s.bind_null(12);
        else s.bind(12, op_id);
        if (u.remaining && std::isfinite(*u.remaining)) s.bind(13, *u.remaining);
        else s.bind_null(13);
        s.run();
    });
}

void OrderJournal::append_execution(const QString& order_ref, const market::Execution& x, const QString& op_id,
                                    const std::optional<UnderlyingMark>& underlying) {
    // Only a mark of the form the fill read takes (0016): a finite positive price, "mid" or "last", a time.
    const bool mark = underlying && std::isfinite(underlying->px) && underlying->px > 0 && underlying->at > 0 &&
                      (underlying->basis == "mid" || underlying->basis == "last");
    const UnderlyingMark u = mark ? *underlying : UnderlyingMark{};
    user_.writer().post([=](store::Db& db) {
        auto s = db.prepare(
            "INSERT OR IGNORE INTO order_event (order_ref, source, exec_id, qty, price, at, account, broker_order_id, perm_ref, "
            "corrects, raw_json, op_id) VALUES (?1, 'execution', ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11)");
        QJsonObject raw;
        raw["symbol"] = x.symbol;
        raw["side"] = x.side == market::Side::Buy ? "BUY" : "SELL";
        if (x.cum_qty > 0) raw["cum_qty"] = x.cum_qty;
        if (mark) raw["underlying"] = QJsonObject{{"px", u.px}, {"basis", u.basis}, {"at", qint64(u.at)}};
        s.bind(1, order_ref).bind(2, x.exec_id).bind(3, x.qty).bind(4, x.price).bind(5, x.time).bind(6, x.account);
        if (x.broker_order_id.isEmpty()) s.bind_null(7);
        else s.bind(7, x.broker_order_id);
        if (x.perm_ref.isEmpty()) s.bind_null(8);
        else s.bind(8, x.perm_ref);
        if (x.corrects.isEmpty()) s.bind_null(9);
        else s.bind(9, x.corrects);
        s.bind(10, text_of(raw));
        if (op_id.isEmpty()) s.bind_null(11);
        else s.bind(11, op_id);
        s.run();
        if (x.commission) {
            auto c = db.prepare(
                "INSERT OR IGNORE INTO order_event (order_ref, source, exec_id, commission, at, account, op_id) "
                "VALUES (?1, 'commission', ?2, ?3, ?4, ?5, ?6)");
            c.bind(1, order_ref).bind(2, x.exec_id).bind(3, *x.commission).bind(4, x.time).bind(5, x.account);
            if (op_id.isEmpty()) c.bind_null(6);
            else c.bind(6, op_id);
            c.run();
        }
    });
}

namespace {

// The ops of the orders `which` keeps, oldest first.
QString op_read_sql(const QString& which) {
    return "SELECT order_ref, kind, replaces_ref, broker, account, paper, broker_order_id, payload_json, created_at, dispatched_at, "
           "op_id, client_id FROM order_op WHERE " + which + " ORDER BY created_at, rowid";
}

// The orders `ops` reads, with the events `which_events` keeps folded in (`bind_events` binds its parameter, given the
// refs read). The one replay behind the start-up read and the one-order read. The caller holds the store's lock. `failed`:
// either read broke off.
QVector<JournalOrder> replay(store::Db& db, store::Stmt ops, const QString& which_events,
                             const std::function<void(store::Stmt&, const QVector<QString>&)>& bind_events, bool* failed) {
    bool broke_off = false;
    std::map<QString, JournalOrder> orders;
    std::map<QString, QString> cancels;  // per order: the op id of its last cancel
    QVector<QString> order;  // first-seen order
    {
        auto& s = ops;
        while (s.step()) {
            const QString ref = s.text(0);
            auto [it, fresh] = orders.try_emplace(ref);
            auto& o = it->second;
            if (fresh) {
                order.push_back(ref);
                o.order_ref = ref;
                o.created_at = s.i64(8);
            }
            const QString kind = s.text(1);
            if (!s.is_null(2)) o.replaces_ref = s.text(2);
            o.broker = s.text(3);
            o.account = s.text(4);
            o.paper = paper_from_name(s.text(5));
            if (!s.is_null(6)) o.broker_order_id = s.text(6);
            if (kind != "cancel") {
                const bool first = o.max_quantity == 0;
                o.request = request_from_json(obj_of(s.text(7))["request"].toObject());
                if (first) o.placed = o.request;
                o.max_quantity = std::max(o.max_quantity, o.request.quantity);
            }
            if (o.client_id.isEmpty() && !s.is_null(11)) o.client_id = s.text(11);
            o.last_op_kind = kind;
            if (kind == "cancel") cancels[ref] = s.text(10);
            o.last_op_dispatched = !s.is_null(9);
            o.last_op_id = s.text(10);
            o.updated_at = std::max(o.updated_at, s.i64(8));
            // A replace is recorded under the replacement's ref; the order it replaces writes its events under it from then
            // on, as the running app does (OrderService::send).
            if (!s.is_null(2))
                if (auto r = orders.find(s.text(2)); r != orders.end() && r->first != ref) r->second.last_op_id = s.text(10);
        }
        broke_off = s.failed();
    }
    {
        auto s = db.prepare(
            "SELECT order_ref, source, state, broker_status, exec_id, qty, price, commission, at, raw_json, broker_order_id, "
            "perm_ref, corrects, account, filled, op_id FROM order_event WHERE " + which_events + " ORDER BY id");
        bind_events(s, order);
        std::map<QString, std::map<QString, market::Execution>> execs;
        std::map<QString, std::map<QString, double>> commissions;
        QSet<QString> corrected;
        std::map<QString, double> largest;  // per order: the largest quantity any report gave it (max_quantity has the ops')
        while (s.step()) {
            const QString ref = s.text(0);
            auto it = orders.find(ref);
            if (it == orders.end()) continue;  // orders from outside the app come back with the broker's reconciliation
            auto& o = it->second;
            const QString source = s.text(1);
            if (!s.is_null(10)) o.broker_order_id = s.text(10);
            if (!s.is_null(11)) o.perm_ref = s.text(11);
            o.updated_at = std::max(o.updated_at, s.i64(8));
            if (source == "execution") {
                market::Execution x;
                x.order_ref = ref;
                x.exec_id = s.text(4);
                x.qty = s.f64(5);
                x.price = s.f64(6);
                x.time = s.i64(8);
                x.account = s.text(13);
                x.corrects = s.is_null(12) ? QString() : s.text(12);
                const auto raw = obj_of(s.text(9));
                x.symbol = raw["symbol"].toString();
                x.side = raw["side"].toString() == "SELL" ? market::Side::Sell : market::Side::Buy;
                if (!x.corrects.isEmpty()) {
                    corrected.insert(x.corrects);
                    o.corrected.insert(x.corrects);
                }
                execs[ref][x.exec_id] = x;
            } else if (source == "commission") {
                commissions[ref][s.text(4)] = s.f64(7);
            } else {
                bool late = false;    // after a final state: kept in the log, and the order shows nothing of it
                bool worked = false;  // a report of an order still working
                if (!s.is_null(2))
                    if (auto st = market::order_state_from_key(s.text(2))) {
                        // The app's own word that the order is live after its last cancel (OrderService::set_state, on_update).
                        if (source == "local" && *st != OrderState::PendingCancel && *st != OrderState::Unknown &&
                            !market::order_state_terminal(*st))
                            if (const auto c = cancels.find(ref); c != cancels.end() && s.text(15) == c->second) o.cancel_undone = true;
                        const auto was = o.state;
                        const bool final_word = was == OrderState::Rejected && !o.state_from_error;
                        apply(o, *st, source);
                        late = was && market::order_state_terminal(*was) && o.state == was && (*st != *was || (final_word && source == "error"));
                        worked = !late && (*st == OrderState::Working || *st == OrderState::PartiallyFilled || *st == OrderState::Submitting);
                        if (!s.is_null(14)) o.status_filled = std::max(o.status_filled, s.f64(14));
                        // As in the app: a state other than Unknown ends "resolved". An error's alone doesn't: if it didn't end
                        // the order either, the app's own Unknown follows it.
                        if (*st == OrderState::Unknown) o.resolved = o.resolved || (source == "local" && s.text(3) == "resolved");
                        else if (source != "error") o.resolved = false;
                    }
                if (!s.is_null(3)) o.broker_status = s.text(3);
                const auto raw = obj_of(s.text(9));
                if (raw.contains("message") && !late) o.message = raw["message"].toString();
                // The broker's own description, as append_update wrote it (a code it doesn't know is skipped).
                if (const auto type = market::order_type_from_code(raw["type"].toString()); type && raw["quantity"].isDouble()) {
                    market::OrderDetails d;
                    d.type = *type;
                    d.quantity = raw["quantity"].toDouble();
                    d.limit_price = num_from(raw["limit"]);
                    d.stop_price = num_from(raw["stop"]);
                    if (raw.contains("trigger")) d.trigger = trigger_from_json(raw["trigger"].toObject());
                    d.conditions_unread = raw["conditions"].toString() == "unread";
                    o.reported = d;
                    if (worked) o.described = d;
                    largest[ref] = std::max(largest[ref], d.quantity);
                }
            }
        }
        broke_off = broke_off || s.failed();
        for (auto& [ref, list] : execs) {
            auto& o = orders[ref];
            double qty = 0, value = 0;
            for (auto& [id, x] : list) {
                if (corrected.contains(id)) continue;
                if (auto c = commissions[ref].find(id); c != commissions[ref].end()) {
                    x.commission = c->second;
                    o.commission += c->second;
                    o.has_commission = true;
                }
                qty += x.qty;
                value += x.qty * x.price;
                o.executions.push_back(x);
            }
            o.filled = qty;
            o.avg_fill = qty > 0 ? value / qty : 0;
        }
        for (auto& [ref, o] : orders) {
            if (o.executions.isEmpty()) o.filled = o.status_filled;
            apply_fills(o, std::max(o.max_quantity, largest[ref]));
        }
    }
    QVector<JournalOrder> out;
    for (const auto& ref : order) out.push_back(orders[ref]);
    if (failed) *failed = broke_off;
    return out;
}

// One failure may pass (memory, a disk that answered late): trading stops only on a read that fails again.
template <class Read>
QVector<JournalOrder> twice(bool* failed, Read read) {
    bool broke_off = false;
    auto out = read(&broke_off);
    if (broke_off) out = read(&broke_off);
    if (failed) *failed = broke_off;
    return out;
}

}  // namespace

QString startup_read_sql() {
    // ?1 = since. Kept: an order with no state or a state that is not final, or placed since then. "Final" is the last
    // state-bearing event's state, found with one pass over the index that holds those events alone (order_event_state).
    // This is a second copy of the replay's rule (order_state.hpp), so it may keep an order that turns out final and must
    // never skip one the replay calls unfinished: a Rejected that an error report said first, on an order with a fill (an
    // execution, or a status's filled quantity), counts as working, also under a later Replaced. The replay decides, so
    // every such order is read. (An event with no ref, which the app never writes, would empty the NOT IN for every order.)
    // Only the ops are chosen here: the events are then read for the orders this kept (PERF-04).
    return op_read_sql("order_ref NOT IN (SELECT e.order_ref FROM order_event e "
                       "WHERE e.id IN (SELECT MAX(id) FROM order_event WHERE state IS NOT NULL GROUP BY order_ref) "
                       "AND e.state IN ('filled', 'cancelled', 'rejected', 'replaced') AND e.order_ref IS NOT NULL "
                       "AND NOT (e.state IN ('rejected', 'replaced') AND EXISTS "
                       "(SELECT 1 FROM order_event x WHERE x.order_ref = e.order_ref AND (x.source = 'execution' OR x.filled > 0)))) "
                       "OR order_ref IN (SELECT order_ref FROM order_op WHERE created_at >= ?1)");
}

QString one_order_read_sql() { return op_read_sql("order_ref = ?1"); }

QVector<JournalOrder> OrderJournal::load(Millis since, bool* failed) {
    flush();
    std::lock_guard lock(user_.mutex());
    auto& db = user_.db();
    return twice(failed, [&](bool* broke_off) {
        if (since <= 0)  // every app order's events (an outside order has no op)
            return replay(db, db.prepare(op_read_sql("1")), "order_ref IN (SELECT order_ref FROM order_op)",
                          [](store::Stmt&, const QVector<QString>&) {}, broke_off);
        auto ops = db.prepare(startup_read_sql());
        ops.bind(1, since);
        return replay(db, std::move(ops), "order_ref IN (SELECT value FROM json_each(?1))", [](store::Stmt& s, const QVector<QString>& kept) {
            QJsonArray refs;
            for (const auto& ref : kept) refs.append(ref);
            s.bind(1, QString::fromUtf8(QJsonDocument(refs).toJson(QJsonDocument::Compact)));
        }, broke_off);
    });
}

std::optional<JournalOrder> OrderJournal::load_order(const QString& order_ref, bool* failed) {
    flush();
    std::lock_guard lock(user_.mutex());
    auto& db = user_.db();
    bool broke_off = false;
    const auto found = twice(&broke_off, [&](bool* broke) {
        auto ops = db.prepare(one_order_read_sql());
        ops.bind(1, order_ref);
        return replay(db, std::move(ops), "order_ref = ?1", [&](store::Stmt& s, const QVector<QString>&) { s.bind(1, order_ref); }, broke);
    });
    if (failed) *failed = broke_off;
    if (broke_off || found.isEmpty()) return std::nullopt;
    return found.front();
}

std::optional<OrderJournal::Current> OrderJournal::current(const QString& order_ref) {
    // The same replay as load(), for this order alone: the state is the fold of its events, not the last status reported.
    const auto found = load_order(order_ref);
    if (!found) return std::nullopt;
    const JournalOrder& j = *found;
    Current c;
    c.state = j.state ? market::order_state_key(*j.state) : QString();
    c.broker_status = j.broker_status;
    c.filled = j.filled;
    c.avg_fill = j.filled > 0 ? j.avg_fill : kNaN;  // no fill, no average
    return c;
}

QString broker_of_outside_ref(const QString& order_ref) {
    if (!order_ref.startsWith("ext:")) return {};
    const int end = order_ref.indexOf(':', 4);
    return end > 4 ? order_ref.mid(4, end - 4) : QString();
}

QString fill_read_sql() {
    // The order's first op that isn't a cancel, in the order it was written (rowid, not the clock, which can step back), gives
    // the broker, the paper flag and the multiplier: a cancel's request is not the order's. A replacement's first op is the
    // replace (an amend), which carries the complete request. The id range is a rowid range scan, in id order with no
    // sort: the unary + keeps the planner off the (source, exec_id) index, which would read every fill and sort it for each
    // chunk. The op lookup uses the order_op_ref index. The plan is recorded in decision 0015 and checked by a test.
    return "SELECT e.id, e.source, e.order_ref, e.exec_id, e.qty, e.price, e.commission, e.at, e.account, e.perm_ref, "
           "e.broker_order_id, e.corrects, json_extract(e.raw_json, '$.symbol'), json_extract(e.raw_json, '$.side'), "
           "json_extract(e.raw_json, '$.cum_qty'), o.broker, o.paper, json_extract(o.payload_json, '$.request.instrument.multiplier'), "
           // The recorded underlying (0016): only values of the written types (a number, a text, an integer).
           "CASE WHEN json_type(e.raw_json, '$.underlying.px') IN ('real', 'integer') THEN json_extract(e.raw_json, '$.underlying.px') END, "
           "CASE WHEN json_type(e.raw_json, '$.underlying.basis') = 'text' THEN json_extract(e.raw_json, '$.underlying.basis') END, "
           "CASE WHEN json_type(e.raw_json, '$.underlying.at') = 'integer' THEN json_extract(e.raw_json, '$.underlying.at') END "
           "FROM order_event e LEFT JOIN order_op o ON o.rowid = (SELECT p.rowid FROM order_op p WHERE p.order_ref = e.order_ref "
           "AND p.kind <> 'cancel' ORDER BY p.rowid LIMIT 1) "
           "WHERE e.id > ?1 AND +e.source IN ('execution', 'commission') ORDER BY e.id LIMIT ?2";
}

QVector<FillRow> OrderJournal::read_fills(qint64 after_id, int limit) {
    QVector<FillRow> out;
    if (limit <= 0) return out;
    flush();  // the store rule (RUNTIME_MODEL.md §3): flush first, then the lock, never the other way round
    std::lock_guard lock(user_.mutex());
    auto s = user_.db().prepare(fill_read_sql());
    s.bind(1, after_id).bind(2, limit);
    while (s.step()) {
        FillRow r;
        r.id = s.i64(0);
        r.source = s.text(1);
        r.order_ref = s.text(2);
        r.exec_id = s.text(3);
        if (r.source == "execution") {
            r.qty = s.f64(4);
            r.price = s.f64(5);
        } else if (!s.is_null(6)) {
            r.commission = s.f64(6);
        }
        r.time = s.i64(7);
        r.account = s.text(8);
        if (!s.is_null(9)) r.perm_ref = s.text(9);
        if (!s.is_null(10)) r.broker_order_id = s.text(10);
        if (!s.is_null(11)) r.corrects = s.text(11);
        if (!s.is_null(12)) r.symbol = s.text(12);
        r.side = s.text(13) == "SELL" ? market::Side::Sell : market::Side::Buy;
        if (!s.is_null(14) && s.f64(14) > 0) r.cum_qty = s.f64(14);
        if (!s.is_null(15)) {
            r.broker = s.text(15);
            r.paper = paper_from_name(s.text(16));
            if (!s.is_null(17) && std::isfinite(s.f64(17)) && s.f64(17) > 0) r.multiplier = s.f64(17);
        } else {
            r.broker = broker_of_outside_ref(r.order_ref);
        }
        // The recorded underlying (0016): all three as C1 writes them (a finite positive price, "mid" or "last", a time),
        // else none of them.
        if (r.source == "execution" && !s.is_null(18) && std::isfinite(s.f64(18)) && s.f64(18) > 0 && !s.is_null(19) &&
            !s.is_null(20) && s.i64(20) > 0) {
            const QString basis = s.text(19);
            if (basis == "mid" || basis == "last") {
                r.underlying_px = s.f64(18);
                r.underlying_basis = basis;
                r.underlying_at = s.i64(20);
            }
        }
        out.push_back(std::move(r));
    }
    return out;
}

int OrderJournal::op_count(const QString& order_ref) {
    flush();
    std::lock_guard lock(user_.mutex());
    auto s = order_ref.isEmpty() ? user_.db().prepare("SELECT count(*) FROM order_op")
                                 : user_.db().prepare("SELECT count(*) FROM order_op WHERE order_ref = ?1");
    if (!order_ref.isEmpty()) s.bind(1, order_ref);
    return s.step() ? int(s.i64(0)) : 0;
}

void OrderJournal::flush() { user_.writer().flush(); }

}  // namespace swa::orders
