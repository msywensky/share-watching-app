// SPDX-License-Identifier: Apache-2.0
// swa_ui: placing a bracket on the chart (docs/bracket-orders-plan.md B6, decision 0018). The pure part (the ATR on the
// chart's bars, the starting target and stop, the entry type from where the price is, the draft's lines) and the draft
// ticket that floats over the chart. Sending goes through OrderService::confirm_bracket and submit_bracket, with one
// confirmation for the three legs; the ticket never writes order state.
#pragma once

#include <QFrame>
#include <QHash>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QVector>

#include <functional>
#include <optional>

#include "base/types.hpp"
#include "chart/chart_types.hpp"
#include "market/broker.hpp"
#include "trading/order_service.hpp"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QVBoxLayout;

namespace swa::store {
class UserStore;
}

namespace swa::ui {

struct AppContext;
class OrderFormCore;
class BracketConfirmDialog;

// Settings → Trading (decision 0018, "Starting target and stop"): the stop starts `stop_atr` × ATR(14) from the entry,
// the target `target_atr` × ATR; a stop-limit's limit starts `stop_limit_ticks` ticks past its stop (0: at it). The
// plan's keys and defaults (docs/bracket-orders-plan.md, "Store changes").
inline constexpr const char* kBracketStopAtrKey = "bracket_stop_atr";
inline constexpr const char* kBracketTargetAtrKey = "bracket_target_atr";
inline constexpr const char* kBracketStopLimitTicksKey = "bracket_stop_limit_ticks";
struct BracketDefaults {
    double stop_atr{1.0};
    double target_atr{2.0};
    int stop_limit_ticks{10};
    static BracketDefaults load(store::UserStore* u);  // out-of-range values fall back to the defaults
};
inline constexpr int kBracketAtrLength = 14;

// ATR(length) of the chart's bars through the framework's own ta::atr (the function the indicators use), at the newest
// bar. Placeholders are skipped; none with fewer than length + 1 real bars.
std::optional<double> chart_atr(const QVector<BarRec>& bars, int length, const QString& tzdata_dir);

// The entry type at a price (the plan's "Placing"): below the market a buy is a limit and a sell a stop; above it the
// reverse. At the market (or with no market): a limit.
market::OrderType bracket_entry_type(market::Side side, double price, double market);
// The market an entry is judged against: the side it would trade (a buy's ask, a sell's bid), else the last; else
// `fallback` (the chart's last real close).
double bracket_market(const std::optional<market::MarketQuote>& q, market::Side side, double fallback);
struct BracketPlan;
// A market entry, or a limit at or through `market`: it trades at once.
bool entry_marketable(const BracketPlan& p, double market);

// The nearest price on the ladder; with an empty ladder, on 0.01 (0.0001 under 1).
double snap_price(double v, const market::TickLadder& ladder);

// The draft ticket's values: what the lines draw and what the confirmation is made from.
struct BracketPlan {
    market::Side side{market::Side::Buy};
    double quantity{0};
    market::OrderType entry_type{market::OrderType::Limit};  // Limit, Stop or Market
    double entry{kNaN};      // the entry's price (a limit's limit, a stop's stop); NaN for a market entry
    double reference{kNaN};  // the market when the draft started: a market entry's level for the lines and the risk
    double target{kNaN};
    market::OrderType stop_type{market::OrderType::Stop};  // Stop or StopLimit
    double stop{kNaN};
    double stop_limit{kNaN};  // StopLimit only

    double entry_level() const { return entry_type == market::OrderType::Market ? reference : entry; }
    // Per share, from the entry level: the loss at the stop and the gain at the target (positive when on the right side).
    double risk() const;
    double reward() const;
};

// The target and stop at the ATR multiples from the entry level, on the right sides for the plan's side, and the
// stop-limit's limit; no ATR: 1 % of the price stands in for it.
void place_exits(BracketPlan& p, std::optional<double> atr, const BracketDefaults& d, const market::TickLadder& ladder);
// A stop-limit's limit `ticks` past its stop, in the exit's direction (a sell's below, a buy's above).
double stop_limit_price(market::Side exit_side, double stop, int ticks, const market::TickLadder& ladder);

// The service's draft for the plan: entry Day, the exits built from it by BracketDraft::legs().
orders::BracketDraft bracket_draft(const BracketPlan& p, const QString& broker, const QString& account, const Instrument& in,
                                   const std::optional<market::BrokerContract>& contract);

// The draft's three dashed lines, with their P&L and R (refs kDraftEntryRef, kDraftTargetRef, kDraftStopRef).
inline constexpr const char* kDraftEntryRef = "draft:entry";
inline constexpr const char* kDraftTargetRef = "draft:tp";
inline constexpr const char* kDraftStopRef = "draft:sl";
QVector<chart::OrderLine> bracket_draft_lines(const BracketPlan& p, int decimals, const QString& currency);

// The draft ticket (the plan's "The draft ticket"): account, Buy/Sell, quantity, entry type and price, target, stop
// type and price (and a stop-limit's limit), TIF Day, and the risk, reward and ratio. Typing moves the lines; a dragged
// line sets its price here. Review 3 orders… confirms, shows one dialog for the three legs, and sends exactly what was
// confirmed.
class BracketTicket : public QFrame {
    Q_OBJECT
public:
    BracketTicket(AppContext& ctx, const QString& broker, const QString& account, const Instrument& in, QWidget* parent = nullptr);
    ~BracketTicket() override;

    // A new draft: side, entry type and price (NaN for market), the market now, the chart's ATR and the defaults.
    void start(market::Side side, market::OrderType entry_type, double entry, double market, std::optional<double> atr,
               const BracketDefaults& d);
    const BracketPlan& plan() const { return plan_; }
    QString account_key() const { return broker_ + "/" + account_; }
    const Instrument& instrument() const { return in_; }
    orders::BracketDraft draft() const;
    // A dragged line (B6): its price, snapped to the tick. Moving the entry moves the exits with it (the risk stays).
    void set_line_price(const QString& ref, double price);
    // The market for the entry type: bracket_market over the order service's quote, else the form's; `chart_price` without one.
    std::function<double()> chart_price;
    double market() const;                 // for the plan's side
    double market_for(market::Side side) const;

    // Review 3 orders…: confirm_bracket, the dialog, then submit_bracket with that confirmation (its own checks run again
    // there; the ticket's account and symbol are fixed). Not re-entrant; nothing in the ticket changes while it is open.
    void review();
    bool sending() const { return dialog_ != nullptr; }
    // Closes an open confirmation: nothing is transmitted.
    void abandon(const QString& why);
    // Runs before the confirmation dialog is shown (tests reach the dialog through it).
    std::function<void(BracketConfirmDialog*)> on_confirm_dialog;

    // Tests.
    QPushButton* review_button() const { return review_; }
    QPushButton* discard_button() const { return discard_; }
    QLabel* status() const { return status_; }
    QLabel* summary() const { return risk_; }
    QDoubleSpinBox* entry_box() const { return entry_; }
    QDoubleSpinBox* target_box() const { return target_; }
    QDoubleSpinBox* stop_box() const { return stop_; }
    QSpinBox* quantity_box() const { return qty_; }
    QComboBox* entry_type_box() const { return entry_type_; }
    QComboBox* stop_type_box() const { return stop_type_; }
    QPushButton* sell_button() const { return sell_; }
    QPushButton* buy_button() const { return buy_; }
    const QVector<orders::Issue>& issues() const { return issues_; }

Q_SIGNALS:
    void changed();                   // the plan changed: the window draws the lines again
    void discarded();                 // Discard or Esc
    void sent(QString bracket_id);    // the three were handed to the router
    void message(QString text);       // what happened, for the chart's status line

protected:
    void keyPressEvent(QKeyEvent* e) override;

private:
    void build_ui();
    void load_boxes();     // the plan into the boxes (without their signals)
    void read_boxes();     // the boxes into the plan
    void entry_moved(double before);
    void flip_side(market::Side side);
    void revalidate();
    void refresh_summary();
    void snap_all();
    void quote_moved();
    const market::TickLadder& ladder() const;
    AppContext& ctx_;
    orders::OrderService* svc_;
    OrderFormCore* core_;
    QString broker_, account_;
    Instrument in_;
    BracketPlan plan_;
    BracketDefaults defaults_;
    std::optional<double> atr_;
    QSet<QString> acks_;
    QVector<orders::Issue> issues_;
    bool loading_{false};
    bool type_chosen_{false};  // the entry's type was picked in the box: prices no longer change it
    QLabel* account_label_{nullptr};
    QPushButton* buy_{nullptr};
    QPushButton* sell_{nullptr};
    QSpinBox* qty_{nullptr};
    QComboBox* entry_type_{nullptr};
    QDoubleSpinBox* entry_{nullptr};
    QDoubleSpinBox* target_{nullptr};
    QLabel* target_delta_{nullptr};
    QComboBox* stop_type_{nullptr};
    QDoubleSpinBox* stop_{nullptr};
    QLabel* stop_delta_{nullptr};
    QDoubleSpinBox* stop_limit_{nullptr};
    QLabel* stop_limit_label_{nullptr};
    QLabel* risk_{nullptr};
    QLabel* status_{nullptr};
    QVBoxLayout* acks_layout_{nullptr};
    QHash<QString, QCheckBox*> ack_boxes_;  // by warning code
    QPushButton* discard_{nullptr};
    QPushButton* review_{nullptr};
    QPointer<BracketConfirmDialog> dialog_;
    QString abandoned_;
};

}  // namespace swa::ui
