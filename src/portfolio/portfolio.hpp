// SPDX-License-Identifier: Apache-2.0
// swa_portfolio: the broker portfolio (docs/ib-alpaca-trading-plan.md, Phase 7).
//
// BrokerPortfolioService merges the accounts of every broker that provides one (IB now; Alpaca later). It sees only
// the neutral types (market::Position, AccountSummary, Execution, BrokerStatus) and never branches on the broker id.
// It uses each broker's values as reported: no local cost basis, no FX. Every amount keeps its currency; an "All" view
// over accounts in different currencies shows "mixed currencies" instead of a total.
//
// Live marks between the broker's updates (IB values positions about every 3 minutes): while a Positions table is
// shown (hold_live: the Portfolio panel, or the Orders window's Positions tab), each stock or option position registers
// Portfolio demand and is marked from the live stream:
// - basis: the mid when both sides are fresh, else the last trade if fresh, else no mark;
// - fresh: from the stream (not a snapshot), within the freshness limit (default 15 s), and not from a delayed feed
//   (FeedStatusTopic "delayed": delayed quotes arrive on time but are 15-20 minutes old);
// - signed: value = qty x mark x multiplier, unrealised = (mark - avg cost) x qty x multiplier (shorts negative);
// - a mark is used only while it is newer than the broker's own values, which replace it when they arrive;
// - the summary's unrealised total follows the marks too: the broker's total, plus each marked position's change from
//   the broker's own unrealised for it (a position the broker gave no unrealised for leaves the total as reported). Only
//   where the account's total is no newer than the position's values: IB's account P&L is pushed about every second and
//   already moves with the market, so it is shown as IB reports it.
//
// GUI thread only.
#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVector>

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>

#include "history/history.hpp"
#include "hub/hub.hpp"
#include "market/broker.hpp"

namespace swa::market {
class InstrumentMaster;
}

namespace swa::portfolio {

// The Portfolio panel's text while no broker account is connected.
// `hints`: each broker entry's connect_hint (how to connect it), one line each.
QString no_broker_text(const QStringList& hints = {});

inline constexpr int kDefaultFreshnessMs = 15000;

struct LiveMark {
    double price{kNaN};
    QString basis;  // "mid" | "last"
    Millis time{0}; // of the newest input used
};

// What a live mark is made from. Times are when each value was observed; *_stream: it came from the stream.
struct MarkInputs {
    double bid{kNaN}, ask{kNaN}, last{kNaN};
    Millis quote_time{0}, last_time{0};
    bool quote_stream{false}, last_stream{false};
    bool delayed{false};
};
std::optional<LiveMark> mark_from(const MarkInputs& in, Millis now, int freshness_ms);

struct AccountInfo {
    QString broker, account;
    hub::BrokerPaper paper{hub::BrokerPaper::Unknown};
    QString key() const { return broker + "/" + account; }
};

struct PositionRow {
    QString broker;
    market::Position pos;
    std::optional<Instrument> instrument;  // stocks and options the master resolves; empty for other kinds
    std::optional<LiveMark> mark;          // the current live mark, if any
    bool delayed{false};                   // its feed is delayed: never marked

    // The mark when it is newer than the broker's values.
    bool live() const { return mark && mark->time > pos.time; }
    std::optional<double> last() const;
    std::optional<double> market_value() const;
    std::optional<double> unrealised() const;
    std::optional<double> unrealised_pct() const;  // of the cost (|avg cost x qty x multiplier|)
    double cost() const;
};

// The summary of the selected view: one account's values, or the sum over all accounts when they share a currency.
struct SummaryView {
    QString currency;
    bool mixed_currencies{false};
    std::optional<double> net_liquidation, cash, buying_power, maintenance_margin, day_pnl, unrealised, realised;
};

class BrokerPortfolioService : public QObject {
    Q_OBJECT
public:
    BrokerPortfolioService(hub::DataHub& hub, market::InstrumentMaster& master, QObject* parent = nullptr);
    ~BrokerPortfolioService() override;

    // A broker's account source: subscribes to its topics and starts it.
    void add_account(market::IBrokerAccount* account);
    bool has_broker() const { return !brokers_.isEmpty(); }
    // How to connect each broker that can provide accounts (BrokerEntry::connect_hint), for the empty panel.
    void set_connect_hints(QStringList hints) { hints_ = std::move(hints); }
    const QStringList& connect_hints() const { return hints_; }
    bool connected() const;  // any broker connected with at least one account

    QVector<AccountInfo> accounts() const;
    // "" = All, else AccountInfo::key(). Tells the account's broker which account to stream details for.
    void set_selected(const QString& key);
    QString selected() const { return selected_; }
    bool all_view() const { return selected_.isEmpty(); }

    // Every position of every broker, in a stable order (broker, account, symbol); the view filters them.
    const std::vector<PositionRow>& rows() const { return rows_; }
    bool in_view(const PositionRow& r) const { return in_account(r, selected_); }
    // A row of the account `key` ("" = every account): for a table with its own account choice (the Orders window).
    static bool in_account(const PositionRow& r, const QString& key) { return key.isEmpty() || r.broker + "/" + r.pos.account == key; }
    SummaryView summary() const;
    std::optional<market::AccountSummary> account_summary(const QString& broker, const QString& account) const;
    // Executions in the selected view, newest first.
    QVector<market::Execution> executions() const { return executions_in(selected_); }
    // Executions of the account `key` ("" = every account), newest first.
    QVector<market::Execution> executions_in(const QString& key) const;
    // Where a broker's executions come from: the order service, which holds every execution once per order. The
    // portfolio keeps no copy of its own.
    void set_executions_source(std::function<QVector<market::Execution>(const QString& broker)> executions_of) {
        executions_source_ = std::move(executions_of);
    }

    // While true, positions hold Portfolio demand and get live marks.
    void set_live(bool on);
    bool live() const { return live_; }
    // Each widget that shows positions holds the marks while it is shown (the Portfolio panel, the Orders window's
    // Positions tab): live while any holds them. A holder is only compared, never dereferenced.
    void hold_live(const void* holder, bool on);
    void set_freshness_ms(int ms) { freshness_ms_ = ms > 0 ? ms : kDefaultFreshnessMs; }
    // The prices come from QuoteService: each feed holds its instrument, stock or option (null: none).
    void set_quotes(history::QuoteService* quotes) { quotes_ = quotes; }
    int freshness_ms() const { return freshness_ms_; }
    void refresh_marks();  // re-evaluates every mark against the clock (once a second while live)
    void set_clock(std::function<Millis()> now) { now_ = std::move(now); }  // tests

Q_SIGNALS:
    void accounts_changed();
    void positions_changed();         // rows() changed structurally (rebuild)
    void row_changed(int index);      // one row's values or mark changed
    void summary_changed();
    void executions_changed();

private:
    QStringList hints_;
    // What the portfolio holds per broker is only what it needs to subscribe: positions, summaries and executions are read
    // from the hub's last values and the order service (see the accessors).
    struct Broker {
        market::IBrokerAccount* account{nullptr};
        QString id;
        hub::BrokerStatus status;
        hub::Subscription status_sub, positions_sub;
        std::map<QString, hub::Subscription> summary_subs;
    };
    struct Feed {  // live inputs per instrument, while live
        hub::Subscription demand, feed_status;
        history::QuoteWatch hold;  // the instrument's price (a stock or an option) while the feed runs
        // Prices come from QuoteService's snapshot (inputs_of); only the delayed flag from the feed status is kept here.
        MarkInputs in;
    };

    Broker* broker(const QString& id);
    void on_status(const QString& id, const hub::BrokerStatus& s);
    void on_positions(const QString& id);
    QVector<market::Position> positions_of(const QString& id) const;  // the broker's last published positions
    void rebuild_rows();
    void update_feeds();
    void on_inputs(InstrumentId id);
    MarkInputs inputs_of(const Feed& f, InstrumentId id) const;
    std::optional<Instrument> resolve(const market::Position& p);

    hub::DataHub& hub_;
    market::InstrumentMaster& master_;
    QVector<std::shared_ptr<Broker>> brokers_;
    std::vector<PositionRow> rows_;
    QString selected_;
    bool live_{false};
    QSet<const void*> live_holders_;
    int freshness_ms_{kDefaultFreshnessMs};
    std::function<Millis()> now_;
    std::map<InstrumentId, Feed> feeds_;
    history::QuoteService* quotes_{nullptr};
    std::function<QVector<market::Execution>(const QString&)> executions_source_;
    QTimer tick_;
};

}  // namespace swa::portfolio
