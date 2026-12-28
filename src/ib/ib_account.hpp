// SPDX-License-Identifier: Apache-2.0
// swa_ib: the broker portfolio from IB (docs/ib-alpaca-trading-plan.md, Phase 7).
//
// Sources, chosen to respect IB's subscription limits:
// - managedAccounts (IbClient) for the accounts; never added by hand.
// - reqPositions: positions and average cost in every account (the "All" view).
// - reqAccountUpdates for ONE account at a time (the one the user looks at): updatePortfolio gives market price,
//   value and P&L per position, and the account values.
// - ONE reqAccountSummary subscription with the tags below (IB allows 2 across all clients).
// - reqPnL per account (day P&L); reqPnLSingle per position, at most kMaxPnlSingle.
// - reqExecutions on connect, then execDetails and commissionReport live. A position whose quantity changes with no
//   live execution report within kExecRecheckMs (an order entered in TWS, without the Master API client ID) makes it
//   ask for the executions again.
//
// Everything is converted here into the neutral types: IB's option average cost (per contract) is divided by the
// multiplier, symbols become the app's own (BRK B -> BRK.B, padded OCC -> compact OCC), and other kinds of position
// are published with IB's values only. Paper or live comes from IbClient (BrokerStatusTopic).
//
// Threads: IB's messages arrive on the connection thread and update the state under a mutex; positions and account
// summaries are published from the GUI thread, coalesced over kPublishMs; executions are published as they come.
#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QTimer>

#include <atomic>
#include <map>
#include <deque>
#include <mutex>
#include <optional>

#include "ib/ib_client.hpp"
#include "market/broker.hpp"

namespace swa::ib {

class IbAccount final : public QObject, public market::IBrokerAccount {
    Q_OBJECT
public:
    static constexpr int kMaxPnlSingle = 50;
    static constexpr int kExecRecheckMs = 3000;
    static constexpr int kPublishMs = 100;
    // IB usually reports an execution before the position it changes (the other way round: kEarlyPositionMs). A
    // published PositionList is "as of" just before the oldest live execution whose position message (same account and
    // contract) hasn't arrived yet, and as of its publish time when none is waiting: all on the local clock, never IB's
    // execution clock. OrderService keeps a closing fill in its netting until a list as of a later time arrives. A fill
    // whose position message never comes (it should always) stops dating the list after this long.
    static constexpr int kExecHoldCapMs = 15000;
    // It still takes its position message off for this long: a late one is that fill's, not the next one's. Not so when a
    // position change like the fill's came up to kExecRecheckMs before it (its message had probably passed): such a hold
    // would never be taken off, and would take the next fills' messages instead.
    static constexpr int kLateHoldMs = 60000;
    // The two race, and the position can come first: a change no waiting fill explains is remembered this long, and a live
    // execution that arrives meanwhile is already in the list, so it isn't held (held, it would count twice, and a close
    // of what is left would look like more than is held). Short on purpose: the change may be an order's from outside the
    // app, and taking it for this fill leaves the fill out of the list until its own position message. The log says how
    // far ahead the position came, also when that was too long to be used.
    static constexpr int kEarlyPositionMs = 250;
    static constexpr const char* kSummaryTags = "NetLiquidation,TotalCashValue,BuyingPower,MaintMarginReq";

    // Registers its handlers on `client`: construct it before client.start().
    IbAccount(IbClient& client, hub::DataHub& hub, QObject* parent = nullptr);
    ~IbAccount() override;

    QString broker_id() const override;
    void start() override;  // GUI thread
    void stop() override;   // GUI thread
    void set_detail_account(const QString& account) override;

    // Conversions (public for tests).
    struct Symbol {
        QString symbol;
        std::optional<InstrumentKind> kind;
        QString description;
        double multiplier{1};
    };
    static Symbol symbol_of(const ibproto::Contract& c);
    static market::Position position_from(const ibproto::Contract& c, const QString& account, double qty, double ib_avg_cost);
    // `own_client_id`: this app's IB client id; another client's order ids get the "c<client>:<id>" form (ib::order_id_text).
    static std::optional<market::Execution> execution_from(const ibproto::Execution& e, int own_client_id);
    // An exec id up to and including its last period: IB's correction of an execution keeps it and raises the rest.
    static QString exec_prefix(const QString& exec_id);
    // IB's execution time: "yyyyMMdd  HH:mm:ss", optionally followed by a time zone, or epoch seconds. A time without
    // a zone is TWS's local time, taken as this computer's.
    static Millis execution_time(const QString& s);

    // Tests: other times than kEarlyPositionMs, kExecHoldCapMs and kLateHoldMs, so none waits 15 s or depends on a fast
    // machine.
    void set_fill_times(int early_position_ms, int exec_hold_cap_ms, int late_hold_ms = kLateHoldMs) {
        early_position_ms_ = early_position_ms;
        exec_hold_cap_ms_ = exec_hold_cap_ms;
        late_hold_ms_ = late_hold_ms;
    }

    // Tests and the status of the account requests.
    int execution_requests() const { return exec_requests_; }
    int pnl_single_subscriptions() const;
    QString detail_account() const;

private:
    struct Entry {
        market::Position pos;
        qint64 con_id{0};
        double reported{0};  // the quantity of the last position message: updatePortfolio can show a position before it
        int pnl_req{0};  // reqPnLSingle id; 0 = none (over the cap)
    };
    using Key = std::pair<QString, qint64>;  // account, contract id

    void subscribe_all(ibproto::Connection& c);   // connection thread
    static void send_cancels(ibproto::Connection& c, int summary_req, const QList<int>& pnl, const QList<int>& singles,
                             const QString& detail);  // connection thread
    void clear_state();
    void schedule_publish();
    void publish_now();  // GUI thread
    void recheck_executions(qint64 con_id, Millis changed_at);  // GUI thread

    void on_position(const ibproto::Position& p);
    void on_position_end();
    void on_portfolio(const ibproto::PortfolioItem& p);
    void on_account_value(const QString& account, const QString& key, const QString& value, const QString& currency);
    void on_pnl(const ibproto::Pnl& p);
    void on_pnl_single(const ibproto::PnlSingle& p);
    void on_execution(const ibproto::Execution& e);
    void on_commission(const ibproto::CommissionReport& c);

    IbClient& client_;
    hub::DataHub& hub_;
    QTimer publish_timer_;  // GUI thread
    std::atomic<bool> publish_pending_{false};
    std::atomic<int> exec_requests_{0};

    mutable std::mutex m_;
    bool active_{false};
    quint64 subscribed_conn_{0};  // IbClient::connections() when the subscriptions were last made; 0 = none
    QString wanted_detail_, subscribed_detail_;
    bool loaded_{false};  // positionEnd seen since the last (re)subscription
    quint64 positions_generation_{0};  // the connection generation the held positions were requested under (with m_)
    std::map<Key, Entry> positions_;
    QHash<QString, market::AccountSummary> summaries_;  // by account
    int summary_req_{0};
    QHash<int, QString> pnl_reqs_;   // reqPnL id -> account
    QHash<int, Key> pnl_single_;     // reqPnLSingle id -> position
    QHash<QString, market::Execution> execs_;     // by exec id
    QHash<QString, double> early_commissions_;    // commission reports ahead of their execution
    QHash<QString, QString> exec_latest_;         // exec_prefix -> the latest exec id with it (corrections)
    QHash<qint64, Millis> live_exec_at_;          // contract id -> last live execution report
    // Live executions whose effect on the position IB hasn't reported yet, per position, oldest first: when each
    // arrived (local clock) and the signed quantity (buy +, sell -) not yet reflected. Each position message takes off the
    // change in the position, oldest fill first; the list is as of before the oldest one still left.
    struct HeldExec {
        Millis received{0};
        double qty{0};
        bool passed{false};  // its position message probably came before it: not kept past the cap
    };
    void drop_expired(std::deque<HeldExec>& q, Millis now) const;  // the holds that take no position message any more
    // Takes up to `qty` (signed) off the entries of its sign, oldest first; returns what was taken.
    static double take(std::deque<HeldExec>& q, double qty);
    std::map<Key, std::deque<HeldExec>> held_execs_;
    // The other order: position changes (since positionEnd) that no held execution explained, per position, oldest first:
    // when each arrived and the signed quantity not yet matched to an execution. Used for kEarlyPositionMs.
    std::map<Key, std::deque<HeldExec>> early_changes_;
    std::atomic<int> early_position_ms_{kEarlyPositionMs}, exec_hold_cap_ms_{kExecHoldCapMs},
        late_hold_ms_{kLateHoldMs};
    void resync_positions();                      // TWS regained its link (1101/1102): the positions are asked for again
};

}  // namespace swa::ib
