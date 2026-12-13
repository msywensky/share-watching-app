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

namespace swa::orders {

QString op_kind_name(market::OrderOp::Kind k);
QString paper_name(market::PaperFlag p);
market::PaperFlag paper_from_name(const QString& s);

// The order as JSON (the op payload) and back. The instrument keeps what the ticket needs to show it again.
QJsonObject request_to_json(const market::OrderRequest& r);
market::OrderRequest request_from_json(const QJsonObject& o);
// The hash that binds a confirmation: kind, the complete request and the order it changes.
QByteArray payload_hash(market::OrderOp::Kind kind, const market::OrderRequest& r, const QString& broker_order_id);

// How an order's state moves when a state event arrives: the one rule OrderService applies live and OrderJournal::load
// applies when it replays the events, so a restart derives the state the running app had.
//  - A final state stays: a late status after Filled is kept in the log and changes nothing.
//  - Except a Rejected that only came from an error report (source "error"): the broker's own evidence that the order
//    is working or filled (any event that isn't an error), or cancelled (IB's 202, which arrives as an error), outranks
//    it. Any other error can be about something else.
//  - Inactive-style statuses arrive as Unknown, which is not final, so working evidence after them applies freely.
struct StateFold {
    market::OrderState state;
    bool from_error;  // the state is a Rejected that came only from an error
};
StateFold fold_state(market::OrderState cur, bool cur_from_error, market::OrderState event, const QString& source);
// Working, PartiallyFilled or Filled: states that say the order exists at the broker.
bool is_working_evidence(market::OrderState s);
// Whether an event outranks a Rejected that only an error report said: IB's 202 (Cancelled) does, and so does broker
// evidence that the order exists (a working or filled state; pass event_is_error false for an execution). Other errors don't.
bool outranks_error_rejection(market::OrderState event, bool event_is_error);

// One order as the journal knows it, for start-up.
struct JournalOrder {
    QString order_ref, replaces_ref;
    QString broker, account;
    market::PaperFlag paper{market::PaperFlag::Unknown};
    market::OrderRequest request;          // the last place or amend that was recorded
    double max_quantity{0};                // the largest quantity any recorded place or amend asked for
    std::optional<market::OrderState> state;  // the state the events fold to (fold_state)
    bool state_from_error{false};          // that state is a Rejected that only an error report said
    QString broker_status, message;
    double filled{0}, avg_fill{0};
    double commission{0};
    bool has_commission{false};
    QString broker_order_id, perm_ref;
    QString client_id;                     // the API client its first op recorded (IB's client id); empty where none
    QString last_op_kind;
    // The op its events are written under from now on: its own last op, or a later replace of it (recorded under the
    // replacement's ref).
    QString last_op_id;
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
    // Broker statuses (and local events: timeouts, refusals, manual resolutions). `op_id`: the last op the app recorded for
    // the order when the event arrived (order_event.op_id); empty for an order from outside the app.
    void append_update(const QString& order_ref, const market::OrderUpdate& u, const QString& op_id = {});
    // Executions merge idempotently by exec id; a commission arriving later is its own event. `op_id` as for append_update.
    void append_execution(const QString& order_ref, const market::Execution& x, const QString& op_id = {});
    void record_preview(const market::OrderRequest& r, const market::OrderPreview& p, Millis now);

    // The orders to read: every order that is not yet final, and every order placed since `since`. A final order placed
    // before `since` stays in the journal; load(0) reads every order. With `order_ref`, only that order.
    QVector<JournalOrder> load(Millis since = 0, const QString& order_ref = {});
    // One order's state as the journal's events fold to it: the same replay load() does, so it is what the running app
    // holds. (order_current keeps the last reported status, which is not the order's state; see RUNTIME_MODEL.md 4.4(b).)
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

}  // namespace swa::orders
