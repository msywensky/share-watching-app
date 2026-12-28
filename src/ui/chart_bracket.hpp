// SPDX-License-Identifier: Apache-2.0
// swa_ui: placing a bracket on the chart (docs/bracket-orders-plan.md B6, decision 0018). The pure part (the ATR on the
// chart's bars, the starting target and stop, the entry type from where the price is, the draft's lines) and the draft
// ticket that floats over the chart. Sending goes through OrderService::confirm_bracket and submit_bracket, with one
// confirmation for the three legs; the ticket never writes order state.
#pragma once

#include <QDate>
#include <QFrame>
#include <QHash>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QString>
#include <QVector>

#include <functional>
#include <memory>
#include <optional>

#include "base/types.hpp"
#include "chart/chart_types.hpp"
#include "market/broker.hpp"
#include "store/setting_keys.hpp"
#include "trading/order_service.hpp"
#include "ui/option_bracket_draft.hpp"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QGridLayout;
class QLabel;
class QPushButton;
class QSpinBox;
class QVBoxLayout;

namespace swa::store {
class UserStore;
}
namespace swa::options {
class OptionChainService;
}

namespace swa::ui {

struct AppContext;
class OrderFormCore;
class BracketConfirmDialog;

// Settings → Trading (decision 0018, "Starting target and stop"): the stop starts `stop_atr` × ATR(14) from the entry,
// the target `target_atr` × ATR; a stop-limit's limit starts `stop_limit_ticks` ticks past its stop (0: at it). The
// plan's keys and defaults (docs/bracket-orders-plan.md, "Store changes").
// B10: what an option bracket's exits watch (the last trade or the midpoint) and whether only in regular hours. The ticket
// starts each bracket from these; the bracket's own choice is bound by its confirmation.
struct BracketDefaults {
    double stop_atr{store::keys::bracket_stop_atr.def};
    double target_atr{store::keys::bracket_target_atr.def};
    int stop_limit_ticks{store::keys::bracket_stop_limit_ticks.def};
    market::TriggerMethod trigger_method{market::TriggerMethod::Last};
    bool trigger_rth{store::keys::bracket_trigger_rth.def};
    static BracketDefaults load(store::UserStore* u);  // out-of-range values fall back to the defaults
    void save(store::UserStore& u) const;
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

    // B10: an option bracket (decision 0018). The lines are the underlying's prices: the entry is drawn at the underlying
    // now (`reference`), the target and the stop are the levels the exits wait for, on the trigger grid. The side is the
    // chart's direction: a buy bracket buys a call, a sell bracket a put; the option itself is always bought, at
    // `option_limit` or at the market.
    bool option{false};
    Instrument contract;  // the option; invalid until one is chosen
    double multiplier{100};
    market::OrderType option_entry_type{market::OrderType::Limit};  // Limit or Market
    double option_limit{kNaN};  // a limit entry's limit (it follows the mid until typed; kept while Market is chosen)
    double option_ask{kNaN};    // the option's ask now: ≈ what a market entry pays
    // What the entry is reckoned to pay per contract unit: the limit, or ≈ the ask for a market entry.
    double option_entry_price() const { return option_entry_type == market::OrderType::Market ? option_ask : option_limit; }
    market::OrderType exit_type{market::OrderType::Market};  // Market or Limit
    double target_exit_limit{kNaN}, stop_exit_limit{kNaN};   // Limit exits: their limits on the option
    market::TriggerMethod method{market::TriggerMethod::Last};
    bool regular_hours_only{true};
    // ≈ the option's price with the underlying at each level (option_estimate); NaN when unknown.
    double target_estimate{kNaN}, stop_estimate{kNaN};

    double entry_level() const { return option || entry_type == market::OrderType::Market ? reference : entry; }
    // Per share, from the entry level: the loss at the stop and the gain at the target (positive when on the right side).
    // An option bracket's are per contract unit, from option_entry_price() to the estimates.
    double risk() const;
    double reward() const;
};

// ---- B10: the "≈" option prices: option_iv and option_estimate (ui/option_bracket_draft.hpp, shared with Quick Trade).
// The expiry an option bracket starts on: the first listed after `today` (a Day bracket on an option expiring today would
// lose its exits at the close with the option itself); else the first listed; invalid when none.
QDate default_bracket_expiry(const QVector<QDate>& expiries, const QDate& today);
// An expiry in a ticket's list, short: "20 Jan 27 · 30d" (the chain window's label names the weekday too).
QString expiry_label(const QDate& expiry, const QDate& today);
// The stock's price that strikes and levels are judged against: the last trade, else the mid, else `fallback`.
double stock_price_now(const std::optional<market::MarketQuote>& q, double fallback);

// The target and stop at the ATR multiples from the entry level, on the right sides for the plan's side, and the
// stop-limit's limit; no ATR: 1 % of the price stands in for it.
void place_exits(BracketPlan& p, std::optional<double> atr, const BracketDefaults& d, const market::TickLadder& ladder);
// A stop-limit's limit `ticks` past its stop, in the exit's direction (a sell's below, a buy's above).
double stop_limit_price(market::Side exit_side, double stop, int ticks, const market::TickLadder& ladder);

// B10: whether an option bracket on `in`'s chart can be offered for `broker`: its router holds conditions on another
// contract's price (conditional_exits) and takes options, `in` is a stock or an ETF, and an option chain is there to pick
// from. `why` says what is missing.
bool option_brackets_offered(const AppContext& ctx, const QString& broker, const Instrument& in, QString* why = nullptr);

// The service's draft for the plan: entry Day, the exits built from it by BracketDraft::legs(). `in` and `contract` are the
// chart's instrument and its broker contract. An option plan (B10) buys `p.contract` (`option_contract`, its broker
// contract) to open, and its exits watch `in` by `contract`'s broker identity.
orders::BracketDraft bracket_draft(const BracketPlan& p, const QString& broker, const QString& account, const Instrument& in,
                                   const std::optional<market::BrokerContract>& contract,
                                   const std::optional<market::BrokerContract>& option_contract = std::nullopt);

// The draft's three dashed lines (refs kDraftEntryRef, kDraftTargetRef, kDraftStopRef). Each names its order and its P&L
// and R; the chart draws a draft as its line alone, with its price on the axis, and the ticket shows the rest.
inline constexpr const char* kDraftEntryRef = "draft:entry";
inline constexpr const char* kDraftTargetRef = "draft:tp";
inline constexpr const char* kDraftStopRef = "draft:sl";
// An option plan's lines (B10) are the underlying's (`symbol`): the entry at the underlying now, without a grip (its price is
// the option's), and the exits at their levels, with the "≈" option price and P&L.
QVector<chart::OrderLine> bracket_draft_lines(const BracketPlan& p, int decimals, const QString& currency, const QString& symbol = {});

// The draft ticket (the plan's "The draft ticket"): account, Buy/Sell, quantity, entry type and price, target, stop
// type and price (and a stop-limit's limit), TIF Day, and the risk, reward and ratio. Typing moves the lines; a dragged
// line sets its price here. Review 3 orders… confirms, shows one dialog for the three legs, and sends exactly what was
// confirmed.
class BracketTicket : public QFrame {
    Q_OBJECT
public:
    BracketTicket(AppContext& ctx, const QString& broker, const QString& account, const Instrument& in, QWidget* parent = nullptr);
    ~BracketTicket() override;
    static constexpr int kTop = 30;  // where the chart puts it, from its top

    // A new draft: side, entry type and price (NaN for market), the market now, the chart's ATR and the defaults.
    void start(market::Side side, market::OrderType entry_type, double entry, double market, std::optional<double> atr,
               const BracketDefaults& d);
    const BracketPlan& plan() const { return plan_; }
    // B10: an option bracket on this chart's stock. Offered where the account's broker holds conditions on another contract's
    // price (BrokerCapabilities::conditional_exits) and takes options, and an option chain is there to pick from.
    bool options_offered(QString* why = nullptr) const;
    // Shares or options: the lines become the underlying's levels, and the ticket picks a contract (expiry and strike from
    // the option chain, the nearest strike first; a call for a buy, a put for a sell).
    void set_option_mode(bool on);
    bool option_mode() const { return plan_.option; }
    QString account_key() const { return broker_ + "/" + account_; }
    const Instrument& instrument() const { return in_; }
    orders::BracketDraft draft() const;
    // A dragged line (B6): its price, snapped to the tick. Moving the entry moves the exits with it (the risk stays).
    void set_line_price(const QString& ref, double price);
    // The market for the entry type: bracket_market over the order service's quote, else the form's; `chart_price` without one.
    std::function<double()> chart_price;
    std::function<Millis()> clock;  // the chart window's; the wall clock when unset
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
    QLabel* quantity_unit() const { return qty_unit_; }  // "shares" or "contracts", beside the box
    QComboBox* entry_type_box() const { return entry_type_; }
    QComboBox* stop_type_box() const { return stop_type_; }
    // The plan's side. In option mode they read Call and Put: either buys its option, a call for a rise, a put for a fall.
    QPushButton* sell_button() const { return sell_; }
    QPushButton* buy_button() const { return buy_; }
    const QVector<orders::Issue>& issues() const { return issues_; }
    // B10's option mode.
    QPushButton* shares_button() const { return shares_; }
    QPushButton* options_button() const { return options_; }
    QComboBox* expiry_box() const { return expiry_; }
    static constexpr int kStrikesEachSide = 5;  // owner request 2026-12-28
    QComboBox* strike_box() const { return strike_; }
    QComboBox* option_entry_type_box() const { return option_entry_type_; }
    QDoubleSpinBox* option_limit_box() const { return option_limit_; }
    QComboBox* method_box() const { return method_; }
    QCheckBox* rth_box() const { return rth_; }
    QComboBox* exit_type_box() const { return exit_type_; }
    QDoubleSpinBox* target_limit_box() const { return target_exit_limit_; }
    QDoubleSpinBox* stop_exit_limit_box() const { return stop_exit_limit_; }
    QLabel* held_note() const { return held_note_; }
    QLabel* estimate_note() const { return estimate_note_; }
    // Re-reads the option's quote and the estimates (tests; quotes call it too).
    void option_quote_moved();
    double implied_vol() const { return iv_; }

Q_SIGNALS:
    void changed();                   // the plan changed: the window draws the lines again
    void discarded();                 // Discard or Esc
    void sent(QString bracket_id);    // the three were handed to the router
    void message(QString text);       // what happened, for the chart's status line
    void resized();                   // the frame took another size: what stands below it moves

protected:
    bool eventFilter(QObject* o, QEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;

private:
    void build_ui();
    // The frame as tall as its rows and texts need, up to the chart's height (then what is above the buttons scrolls). It only
    // grows until `fresh` (other rows), so a text that changes with the quotes doesn't move the buttons to and fro.
    void fit(bool fresh);
    void load_boxes();     // the plan into the boxes (without their signals)
    void read_boxes();     // the boxes into the plan
    void entry_moved(double before);
    void flip_side(market::Side side);
    void revalidate();
    void refresh_summary();
    void snap_all();
    void quote_moved();
    const market::TickLadder& ladder() const;
    // B10's option mode.
    const market::TickLadder& option_ladder() const;
    double underlying_now() const;          // the stock's price the levels are judged against: the last, else the mid
    void load_expiries();                   // the chain's expiries into the box, the default chosen
    // The strikes the box lists: kStrikesEachSide below the underlying now and as many at or above it, and the chosen one
    // wherever it is, so the contract never changes because the price moved.
    QVector<double> listed_strikes() const;
    void load_strikes();                    // the box's strikes for the expiry: the chosen one kept, else the nearest
    void follow_strikes();                  // each second: the list again once the underlying has passed a strike
    void choose_contract();                 // the call or put at the chosen strike and expiry, for the plan's side
    OptionEstimateInputs estimate_inputs() const;  // the "≈" prices' inputs now, by the forms' rule: live quotes only (D2)
    void refresh_estimates();               // the "≈" prices, the exits' limits that follow them, the note
    void show_estimate_note(const OptionEstimateInputs& s);
    void estimate_tick();                   // each second: a quote grows old with no tick to say so
    void place_option_exits();              // the levels from the ATR around the underlying now
    void show_mode();                       // shares' or options' rows
    // A tick (the underlying's or the option's): the estimates' labels, and only the boxes whose price follows the quote (the
    // option's limit at the mid, or the ask for a market entry; a limit exit at its estimate), never one being typed in
    // (load_boxes would reset its text).
    void load_quote_boxes();
    AppContext& ctx_;
    orders::OrderService* svc_;
    OrderFormCore* core_;
    OrderFormCore* option_core_;  // the option's contract and quote (B10)
    std::unique_ptr<options::OptionChainService> chain_;
    double iv_{kNaN};
    bool option_limit_chosen_{false};  // typed by hand: the mid no longer moves it
    bool target_limit_chosen_{false};  // typed by hand: the target's estimate no longer moves its limit
    bool stop_limit_chosen_{false};    // the same for the stop's
    bool commit_typed();  // false: some text isn't a value the box takes
    double target_limit_at_{kNaN}, stop_limit_at_{kNaN};  // the level each following limit was estimated at
    QTimer estimate_timer_;
    bool chain_stale_{false};          // the chain changed while the confirmation was open: loaded again after it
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
    QLabel* qty_unit_{nullptr};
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
    // B10's option mode: the rows that change with it.
    QWidget* mode_row_{nullptr};
    QPushButton* shares_{nullptr};
    QPushButton* options_{nullptr};
    QLabel* contract_label_{nullptr};
    QWidget* contract_row_{nullptr};
    QComboBox* expiry_{nullptr};
    QComboBox* strike_{nullptr};
    QLabel* right_{nullptr};
    QLabel* entry_label_{nullptr};
    QComboBox* option_entry_type_{nullptr};  // Limit or Market
    QDoubleSpinBox* option_limit_{nullptr};
    QLabel* option_quote_{nullptr};
    QLabel* target_label_{nullptr};
    QLabel* stop_label_{nullptr};
    QLabel* stop_type_label_{nullptr};
    QLabel* method_label_{nullptr};
    QWidget* watch_row_{nullptr};
    QComboBox* method_{nullptr};
    QCheckBox* rth_{nullptr};
    QLabel* exit_type_label_{nullptr};
    QComboBox* exit_type_{nullptr};
    QLabel* target_exit_label_{nullptr};
    QDoubleSpinBox* target_exit_limit_{nullptr};
    QLabel* stop_exit_label_{nullptr};
    QDoubleSpinBox* stop_exit_limit_{nullptr};
    QLabel* tif_label_{nullptr};
    QLabel* tif_value_{nullptr};
    QLabel* held_note_{nullptr};
    QLabel* estimate_note_{nullptr};
    QWidget* body_{nullptr};     // everything above the buttons, in a scroll area
    QWidget* buttons_{nullptr};  // Discard and Review: always in view
    QGridLayout* rows_{nullptr};
    QSize body_size_;            // what the body took last (fit)
};

}  // namespace swa::ui
