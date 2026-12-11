// SPDX-License-Identifier: Apache-2.0
// swa_trading: the order journal (docs/ib-alpaca-trading-plan.md, Phase 8 item 2). Append-only tables in user2.db:
// every place, amend or cancel is committed to order_op BEFORE it is dispatched (fail closed); broker statuses,
// executions and commissions are appended to order_event; order_current derives the state. Nothing in it knows a
// broker: ids are strings, corrections arrive as Execution::corrects.
#pragma once

#include <QJsonObject>
#include <QString>
#include <QVector>

#include <functional>
#include <optional>

#include "market/broker.hpp"

namespace swa::store {
class UserStore;
}

namespace swa::trading {

QString op_kind_name(market::OrderOp::Kind k);
QString order_state_key(market::OrderState s);  // stable names stored in the journal ("working", "filled", ...)
std::optional<market::OrderState> order_state_from_key(const QString& key);
QString paper_name(market::PaperFlag p);
market::PaperFlag paper_from_name(const QString& s);

// The order as JSON (the op payload) and back. The instrument keeps what the ticket needs to show it again.
QJsonObject request_to_json(const market::OrderRequest& r);
market::OrderRequest request_from_json(const QJsonObject& o);
// The hash that binds a confirmation: kind, the complete request and the order it changes.
QByteArray payload_hash(market::OrderOp::Kind kind, const market::OrderRequest& r, const QString& broker_order_id);

// One order as the journal knows it, for start-up.
struct JournalOrder {
    QString order_ref, replaces_ref;
    QString broker, account;
    market::PaperFlag paper{market::PaperFlag::Unknown};
    market::OrderRequest request;          // the last place or amend that was recorded
    std::optional<market::OrderState> state;  // the last state any event recorded
    QString broker_status, message;
    double filled{0}, avg_fill{0};
    double commission{0};
    bool has_commission{false};
    QString broker_order_id, perm_ref;
    QString last_op_kind;
    bool last_op_dispatched{false};        // false: the process may have died before or during the transmit
    Millis created_at{0}, updated_at{0};
    QVector<market::Execution> executions;  // nothing a correction replaced
};

class OrderJournal {
public:
    explicit OrderJournal(store::UserStore& user);

    // Intent before transmit: commits the op and waits for the commit. False: nothing may be sent.
    bool record_op(const market::OrderOp& op, Millis now, const QJsonObject& acks = {});
    // After the transmit (the socket write): the op is no longer "maybe sent".
    void mark_dispatched(const QString& op_id, Millis at, const QString& broker_order_id);
    // Broker statuses (and local events: timeouts, refusals, manual resolutions).
    void append_update(const QString& order_ref, const market::OrderUpdate& u);
    // Executions merge idempotently by exec id; a commission arriving later is its own event.
    void append_execution(const QString& order_ref, const market::Execution& x);
    void record_preview(const market::OrderRequest& r, const market::OrderPreview& p, Millis now);

    QVector<JournalOrder> load();
    // order_current's view of one order (tests and the Orders dock's journal check).
    struct Current {
        QString state, broker_status;
        double filled{0};
        double avg_fill{kNaN};
    };
    std::optional<Current> current(const QString& order_ref);
    int op_count(const QString& order_ref = {});
    void flush();

    // Tests: fail the next intent commit (as a full disk would).
    void fail_next_commit() { fail_next_ = true; }

private:
    store::UserStore& user_;
    bool fail_next_{false};
};

}  // namespace swa::trading
