// SPDX-License-Identifier: Apache-2.0
// swa_trading: the order journal (docs/ib-alpaca-trading-plan.md, Phase 8 item 2). Append-only tables in user2.db:
// every place, amend or cancel is committed to order_op BEFORE it is dispatched (fail closed); broker statuses,
// executions and commissions are appended to order_event, and an order's state is their replay (load). Nothing in it knows a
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
class Db;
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
    // The broker's last description of the order (type, prices, quantity), from its status events' raw_json; none when no
    // event carried one. Restore compares its type with the request's to find an order changed outside the app.
    std::optional<market::OrderDetails> reported;
};

// One execution or commission row of the journal, as the trade history reads it (docs/trade-history-plan.md, H1). A read
// copy, never written back; nothing on the order path reads it. Rows of app orders and of orders from outside the app alike.
struct FillRow {
    qint64 id{0};                      // order_event.id: rows come oldest first, and the reader's watermark is the last id
    QString source;                    // "execution" or "commission"
    QString order_ref, exec_id;        // a commission row names the execution it belongs to by exec_id
    double qty{0}, price{0};           // executions
    std::optional<double> commission;  // commission rows
    Millis time{0};                    // order_event.at, UTC
    QString account, perm_ref, broker_order_id;
    QString corrects;                  // the exec id this execution replaces; empty for none
    QString symbol;                    // executions only: the app's symbol (raw_json); empty on a commission row
    market::Side side{market::Side::Buy};  // executions only (raw_json); a commission row has none
    std::optional<double> cum_qty;     // the order's cumulative quantity after this execution, where reported
    // From the order's first op that isn't a cancel; for an order from outside the app (no op) the broker comes from its "ext:<broker>:<id>"
    // ref and the paper flag stays Unknown. Empty broker: neither (the reader skips the row).
    QString broker;
    market::PaperFlag paper{market::PaperFlag::Unknown};
    double multiplier{0};              // the op's request.instrument.multiplier; 0 = none recorded
    // The underlying's price recorded with a live option fill (raw_json.underlying, written from 0016's C1): its price, its
    // basis ("mid" or "last") and the quote's time (UTC ms). Empty for a fill recorded without one.
    std::optional<double> underlying_px;
    QString underlying_basis;
    Millis underlying_at{0};
};

// The underlying's price at a live option fill (decision 0016, C1), written with the execution as raw_json.underlying =
// {px, basis, at}: a positive price, "mid" or "last", and the quote's time (UTC ms). Display only: nothing on the order
// path reads it.
struct UnderlyingMark {
    double px{0};
    QString basis;  // "mid" or "last"
    Millis at{0};
};

// The broker an outside order's ref names ("ext:ib:123" -> "ib"); empty for any other ref.
QString broker_of_outside_ref(const QString& order_ref);
// The statement OrderJournal::read_fills runs (?1 = the watermark, ?2 = the chunk size); public for the query-plan test.
QString fill_read_sql();
// The statements load(since) (?1 = since) and load_order (?1 = the ref) choose their orders with; public for the same test.
QString startup_read_sql();
QString one_order_read_sql();

class OrderJournal {
public:
    explicit OrderJournal(store::UserStore& user);

    // Intent before transmit: commits the op and waits for the commit. False: nothing may be sent.
    bool record_op(const market::OrderOp& op, Millis now, const QJsonObject& acks = {});
    // Several ops in one transaction, all or none (a bracket's three legs, B2). False: none was recorded.
    bool record_ops(const QVector<market::OrderOp>& ops, Millis now, const QJsonObject& acks = {});
    // After the transmit (the socket write): the op is no longer "maybe sent".
    void mark_dispatched(const QString& op_id, Millis at, const QString& broker_order_id);
    // Broker statuses (and local events: timeouts, refusals, manual resolutions). `op_id`: the last op the app recorded for
    // the order when the event arrived (order_event.op_id); empty for an order from outside the app.
    void append_update(const QString& order_ref, const market::OrderUpdate& u, const QString& op_id = {});
    // Executions merge idempotently by exec id; a commission arriving later is its own event. `op_id` as for append_update.
    // `underlying`: the underlying's price at a live option fill (0016), written with the execution's first row only.
    void append_execution(const QString& order_ref, const market::Execution& x, const QString& op_id = {},
                          const std::optional<UnderlyingMark>& underlying = std::nullopt);

    // The orders to read: every order that is not yet final, and every order placed since `since`. A final order placed
    // before `since` stays in the journal; load(0) reads every order. A read that breaks off is
    // tried once more. `failed`, when given, is set to whether that one did too (a damaged file): orders or events may then be missing from what is returned, so nothing may be sent on it.
    QVector<JournalOrder> load(Millis since = 0, bool* failed = nullptr);
    // One order, by the same replay, through the ref indexes: its cost doesn't grow with the journal. None: no op names it.
    // (A replaced order's last_op_id is its own last op here; load(), which reads the replacement too, gives that one.)
    // `failed` as for load(): none is returned then, which doesn't mean the journal has no such order.
    std::optional<JournalOrder> load_order(const QString& order_ref, bool* failed = nullptr);
    // One order's state as the journal's events fold to it: the same replay load() does, so it is what the running app
    // holds.
    // For tests and diagnosis only (0021 D10): the app reads order state from OrderService.
    struct Current {
        QString state, broker_status;
        double filled{0};
        double avg_fill{kNaN};
    };
    std::optional<Current> current(const QString& order_ref);
    // How many ops are recorded, for one order or in all. For tests and diagnosis only (0021 D10).
    int op_count(const QString& order_ref = {});
    // The trade history's read (docs/trade-history-plan.md, "Read path"): the execution and commission rows with an id
    // above `after_id`, oldest first, at most `limit` of them, every year and every broker, outside orders included. Read
    // only: no write path changes. Flushes the writer first, then holds the store lock for this one chunk, so a caller
    // reads a large journal in several calls and an order's journal commit (record_op) waits for one chunk at most.
    QVector<FillRow> read_fills(qint64 after_id, int limit);
    void flush();

    // Tests: fail the next intent commit (as a full disk would).
    void fail_next_commit() { fail_next_ = true; }

private:
    static bool insert_op(store::Db& db, const market::OrderOp& op, Millis now, const QJsonObject& acks);
    store::UserStore& user_;
    bool fail_next_{false};
};

}  // namespace swa::orders
