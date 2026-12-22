// SPDX-License-Identifier: Apache-2.0
// swa_ui: the Quick Trade panel, docked on the right of the Option Chain window (docs/quick-trade-plan.md, decision 0017).
// A click on a call or a put in the chain loads that contract: a Bid cell following the bid, an Ask cell the ask, any
// other cell of that side the mid. The form is bound to the contract, not the row, and follows only that contract's own
// quote, through its own hold. It checks nothing itself: every order rule is OrderService's, reached through the
// OrderFormCore it shares with the Order Ticket.
//
// TP / SL (docs/quick-trade-tpsl-plan.md QB3, decision 0020): a switch turns the buy into a bracket, with a take profit and
// a stop loss whose levels are either the option's own price (Option price) or the underlying's (Stock price, B10's exits,
// held at IB). The panel builds one BracketDraft at the press and sends what the bracket's confirmation bound.
#pragma once

#include <QDate>
#include <QFrame>
#include <QHash>
#include <QJsonObject>
#include <QPointer>
#include <QSet>
#include <QTimer>

#include <cmath>

#include "ui/option_bracket_draft.hpp"
#include "ui/order_form.hpp"

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QToolButton;
class QVBoxLayout;

namespace swa::store {
class UserStore;
}

namespace swa::ui {

class LadderSpinBox;
class BracketConfirmDialog;

// Settings → Trading, "Quick Trade TP / SL" (the plan's part 5): where a new bracket's levels start, in whole percent of the
// entry price, and the stop's type. A missing, unreadable or out-of-range value falls back to its default.
inline constexpr const char* kQuickTradeTpPctKey = "quick_trade_tp_pct";        // 1 to 500, default 50: above the entry
inline constexpr const char* kQuickTradeSlPctKey = "quick_trade_sl_pct";        // 1 to 95, default 25: below it (stored positive)
inline constexpr const char* kQuickTradeStopTypeKey = "quick_trade_stop_type";  // "stop" (default) or "stop_limit"
struct QuickTradeTpslDefaults {
    int tp_pct{50};
    int sl_pct{25};
    market::OrderType stop_type{market::OrderType::Stop};
    // The chart ticket's saved bracket settings the panel's drafts use too (decision 0018): a stop-limit's ticks, and
    // Stock price's trigger method and regular hours.
    int stop_limit_ticks{10};
    market::TriggerMethod trigger_method{market::TriggerMethod::Last};
    bool trigger_rth{true};
    // Read at a new contract and again at each press, never on a refresh (each read is a query on the user store).
    static QuickTradeTpslDefaults load(store::UserStore* u);
    bool operator==(const QuickTradeTpslDefaults&) const = default;
    // The stop types offered: the ones QB1's paper spike is to confirm IB holds on an option (a saved type not among them falls
    // back to Stop).
    static QVector<market::OrderType> stop_types();
    static QString stop_type_key(market::OrderType t);  // "stop", "stop_limit"
};

// What the two levels are (the dropdown beside the switch): the option's own premium, or the underlying's price.
enum class TpslBasis { Premium, Stock };

class QuickTradePanel : public QFrame {
    Q_OBJECT
public:
    explicit QuickTradePanel(AppContext& ctx, QWidget* parent = nullptr);
    ~QuickTradePanel() override;

    // A click in the chain: loads `in` (a call or a put) following `mode`. A different contract resets the quantity to 1,
    // the order type to Limit, the price mode and the acknowledged warnings; the same contract again only changes the mode.
    void load(const Instrument& in, Follow mode);
    // Empties the form (the chain's underlying changed, D2).
    void clear(const QString& why = {});
    bool loaded() const { return form_->instrument().valid(); }
    const Instrument& instrument() const { return form_->instrument(); }
    // The expiry the chain shows. The loaded contract's own expiry is always shown, and highlighted when they differ.
    void set_chain_expiry(const QDate& d);

    // Tests.
    OrderFormCore* form() const { return form_; }
    Follow follow_mode() const { return mode_; }  // the drop-down's item
    bool following() const { return following_; }
    bool price_live() const;  // following, and the followed price passes follow_problem (or not following)
    bool expiry_highlighted() const { return expiry_highlight_; }
    bool live_edge() const { return live_; }  // LIVE: the red top edge
    QComboBox* account_box() const { return account_; }
    QLabel* badge_label() const { return badge_; }
    QLabel* contract_label() const { return contract_; }
    QLabel* expiry_label() const { return expiry_; }
    QLabel* quote_label() const { return quote_; }
    QSpinBox* quantity_box() const { return qty_; }
    LadderSpinBox* price_box() const { return price_; }
    QComboBox* price_mode_box() const { return mode_box_; }
    QPushButton* limit_button() const { return limit_btn_; }
    QPushButton* market_button() const { return market_btn_; }
    QLabel* cost_caption() const { return cost_cap_; }
    QLabel* cost_label() const { return cost_; }
    QLabel* held_label() const { return held_; }
    QPushButton* buy_button() const { return buy_; }
    QPushButton* sell_button() const { return sell_; }
    QLabel* status_label() const { return status_; }
    QString status_text() const { return status_plain_; }
    QString selected_broker() const;
    QString selected_account() const;
    // The order a button would send now: this side, the form's account, contract, quantity, type and price.
    orders::Draft draft(market::Side side) const;
    // Whether the button for `side` would send now, and if not, why (empty when there is nothing worth saying).
    bool can_send(market::Side side, QString* why = nullptr) const;
    // The sell rule (docs/quick-trade-plan.md, "The sell rule"): empty when `qty` contracts may be sold now, else why not.
    // Only a long position, only whole contracts, and only what isn't already in sell orders, against a position list that
    // is complete for the broker's current connection. `quiet`: nothing held, nothing worth a status line.
    QString sell_problem(double qty, bool* quiet = nullptr) const;
    const QVector<orders::Issue>& issues(market::Side side) const { return side == market::Side::Sell ? sell_issues_ : buy_issues_; }
    // The acknowledge box for a warning on one side's draft (a warning is acknowledged for that side only).
    QCheckBox* ack_box(market::Side side, const QString& code) const { return ack_boxes_.value(ack_key(side, code)); }
    QString last_order_ref() const { return last_ref_; }
    // Runs before the confirmation dialog is shown (tests reach the dialog through it).
    std::function<void(OrderConfirmDialog*)> on_confirm_dialog;

    // ---- TP / SL
    // On: the switch is on and the account's broker offers a basis for it (option_bracket_modes). The owner's choice (the
    // switch and the basis) is kept across contracts and accounts and saved with the window; what is offered decides what
    // shows (a basis not offered falls back to the other, else off).
    bool tpsl_on() const;
    bool tpsl_wanted() const { return tpsl_wanted_; }
    TpslBasis tpsl_basis() const { return basis_; }
    bool basis_offered(TpslBasis b, QString* why = nullptr) const;
    void set_tpsl(bool on);  // as the switch
    // As the dropdown: the levels are converted through the option's estimate (T2). False, with the basis and both levels
    // kept and the status line saying why, when either can't be.
    bool choose_basis(TpslBasis b);
    QJsonObject tpsl_state() const;
    void restore_tpsl(const QJsonObject& o);
    // The bracket BUY + TP/SL would send now (the entry as draft(Buy) builds it, the exits from the two rows).
    orders::BracketDraft bracket_draft() const;
    // The two rows' levels as shown (NaN: none), and whether each still follows the entry (not typed or stepped).
    double tp_level() const;
    double sl_level() const;
    bool tp_following() const { return !tp_.typed; }
    bool sl_following() const { return !sl_.typed; }
    // Why the levels can't be had now (no estimate for Stock price, no entry price), or empty.
    QString levels_problem() const;
    // The status line's risk and reward ("Risk $210 · Reward $420", "≈ …" from an estimate or a market entry), or empty.
    QString risk_reward_text() const;
    bool row_at_fault(bool take_profit) const;  // the box the first refusal is about turns red
    const Instrument& underlying() const { return underlying_; }
    OrderFormCore* underlying_form() const { return und_form_; }
    QCheckBox* tpsl_switch() const { return tpsl_switch_; }
    QComboBox* basis_box() const { return basis_box_; }
    LadderSpinBox* tp_box() const { return tp_box_; }
    LadderSpinBox* sl_box() const { return sl_box_; }
    QLabel* tp_note() const { return tp_note_; }
    QLabel* sl_note() const { return sl_note_; }
    QLabel* tp_symbol() const { return tp_sym_; }
    QLabel* sl_symbol() const { return sl_sym_; }
    // Runs before the bracket's confirmation dialog is shown.
    std::function<void(BracketConfirmDialog*)> on_bracket_dialog;
    // The time the bracket's confirmation reads today's close and the option's expiry against (tests); the wall clock.
    std::function<Millis()> clock;

Q_SIGNALS:
    void loaded_changed(swa::InstrumentId id);  // 0 when cleared; the chain marks the loaded contract
    void tpsl_changed();                        // the switch or the basis: the window saves them

protected:
    void showEvent(QShowEvent* e) override;
    void hideEvent(QHideEvent* e) override;
    void paintEvent(QPaintEvent* e) override;
    void changeEvent(QEvent* e) override;
    bool eventFilter(QObject* o, QEvent* e) override;  // the wheel changes a field only while it has focus
    bool event(QEvent* e) override;                    // a row's content changed: fit_width

private:
    enum class Kind { None, Ok, Warn, Err, Info };
    void build_ui();
    void apply_style();
    // The quantity and price boxes hold a price of 999.99, or the price shown if it is longer; the panel is as wide as its
    // widest row (the price row, unless some text needs more), so no text is cut off.
    void fit_width();
    void rebuild_accounts(bool keep_choice);
    void account_changed();
    void choose_mode(int index);  // the drop-down: another item follows it, the followed item again turns following off
    void release_follow();
    void follow_price();
    void refresh_mode_texts();
    void refresh();  // everything shown from the state: quote, cost, held, badge, buttons, status
    void refresh_quote();
    void refresh_cost();
    void refresh_held();
    void refresh_badge();
    void refresh_expiry();
    void update_buttons();
    void update_status();
    void field_changed();
    void revalidate();  // the buy and sell drafts through OrderService::validate, and the acknowledge boxes
    void send(market::Side side);
    void send_bracket();
    // Commits text typed in the quantity, price and level boxes; false if a box couldn't take it as typed (nothing is sent).
    bool commit_typed();
    // While a confirmation is open: closes it if the panel's account or contract is no longer the one confirmed.
    void abandon_if_changed(const QString& why);
    bool sending() const;               // a single order's or a bracket's confirmation is open
    void abandon_sending(const QString& why);
    bool is_limit() const;
    bool have_account() const;
    // ---- TP / SL
    struct Row {
        double value{kNaN};  // a typed level; NaN while the row follows
        bool typed{false};
        bool operator==(const Row& o) const {
            return typed == o.typed && (value == o.value || (!std::isfinite(value) && !std::isfinite(o.value)));
        }
    };
    // What the conversion and the estimates are made from: the underlying's mid, the option's mid and the IV from them.
    // The estimate's inputs, from live quotes only (the price-following rule): a stale, delayed or snapshot quote gives
    // none, and says why in und_issue / mid_issue.
    struct Snapshot {
        double und{kNaN}, mid{kNaN}, iv{kNaN}, years{kNaN}, rate{0};
        QString und_issue, mid_issue;
        bool ok() const { return std::isfinite(iv); }
    };
    Snapshot snapshot() const;
    QString snapshot_problem(const Snapshot& s) const;
    double entry_ref() const;                 // the entry's price: the limit, or the ask for a market entry
    const market::TickLadder& option_ladder() const;
    double premium_on_ladder(double v) const;  // snapped to the option's ticks, never below one tick
    double follow_value(bool take_profit, const Snapshot& s) const;  // a following row's level in the current basis
    double row_value(bool take_profit, const Snapshot& s) const;
    void reset_rows();      // both rows follow again (a new contract or account)
    void sync_basis();      // the basis shown follows what the account's broker offers
    void refresh_tpsl();    // the switch, the dropdown, the rows, their boxes and notes
    void row_edited(bool take_profit);
    void start_underlying_lookup();
    void retry_underlying_lookup();  // forgets a failed lookup, so the next refresh asks again
    void sync_underlying_quote();    // the underlying's bid and ask asked for while TP / SL is on and the panel shown
    void tpsl_fault_style();
    QString broker_name() const;  // the account's broker as Settings → Brokers names it
    // The bracket's confirmation shows beyond its legs: the cost, the loss at the stop, the gain at the target, the cautions.

    AppContext& ctx_;
    orders::OrderService* svc_;
    OrderFormCore* form_;
    Follow mode_{Follow::Ask};
    bool following_{false};
    bool setting_price_{false};  // the price box is being set by the followed price, not by the owner
    bool loading_{false};
    bool account_lost_{false};
    bool live_{false};
    bool expiry_highlight_{false};
    QDate chain_expiry_;
    // Warnings acknowledged for this contract and account, per side: a tick for the buy never passes the sell (Q3 review).
    // With TP / SL on, the buy is the bracket: its warnings are acknowledged apart, so a tick for the plain buy never passes
    // the bracket. A change of account, contract or basis clears them.
    QSet<QString> acks_buy_, acks_sell_, acks_bracket_;
    QSet<QString>& acks(market::Side s) { return s == market::Side::Sell ? acks_sell_ : tpsl_on() ? acks_bracket_ : acks_buy_; }
    const QSet<QString>& acks(market::Side s) const { return s == market::Side::Sell ? acks_sell_ : tpsl_on() ? acks_bracket_ : acks_buy_; }
    void clear_acks() {
        acks_buy_.clear();
        acks_sell_.clear();
        acks_bracket_.clear();
    }
    QString ack_key(market::Side s, const QString& code) const {
        return (s == market::Side::Sell ? "sell:" : tpsl_on() ? "bracket:" : "buy:") + code;
    }
    // The broker's position list: SELL and the held line follow it at once, not on the next second.
    hub::Subscription positions_sub_;
    QString positions_broker_;
    void watch_positions();
    QVector<orders::Issue> buy_issues_, sell_issues_;
    QHash<QString, QCheckBox*> ack_boxes_;  // ack_key(side, code) -> its acknowledge box
    QString last_ref_;
    QString sending_key_;  // while a confirmation is open: the account and contract it is for
    QString transient_;
    Kind transient_kind_{Kind::None};
    QString status_plain_;
    QTimer age_timer_;  // quotes age: the live-price rule is checked every second
    QString applied_style_, status_style_;
    bool styling_{false};

    QLabel* title_{nullptr};
    QLabel* badge_{nullptr};
    QComboBox* account_{nullptr};
    QLabel* contract_{nullptr};
    QLabel* expiry_{nullptr};
    QLabel* quote_{nullptr};
    QToolButton* qty_down_{nullptr};
    QSpinBox* qty_{nullptr};
    QToolButton* qty_up_{nullptr};
    QToolButton* price_down_{nullptr};
    LadderSpinBox* price_{nullptr};
    QToolButton* price_up_{nullptr};
    QComboBox* mode_box_{nullptr};
    QPushButton* limit_btn_{nullptr};
    QPushButton* market_btn_{nullptr};
    QLabel* cost_cap_{nullptr};
    QLabel* cost_{nullptr};
    QLabel* held_{nullptr};
    QPushButton* buy_{nullptr};
    QPushButton* sell_{nullptr};
    QFrame* status_frame_{nullptr};
    QLabel* status_{nullptr};
    QVBoxLayout* ack_layout_{nullptr};  // under the status line

    // ---- TP / SL
    bool tpsl_wanted_{false};
    TpslBasis basis_wanted_{TpslBasis::Premium};
    TpslBasis basis_{TpslBasis::Premium};  // the basis shown: the wanted one when offered
    Row tp_, sl_;
    // The round trip (T2): the levels before the last conversion, what it gave, and the snapshot it used. Switching back
    // with the rows as the conversion left them and the same snapshot restores them exactly.
    struct Kept {
        bool valid{false};
        TpslBasis basis{TpslBasis::Premium};
        Row tp, sl, tp_after, sl_after;
        double und{kNaN}, mid{kNaN};
    } kept_;
    bool setting_levels_{false};
    QuickTradeTpslDefaults tpsl_defaults_;
    Instrument underlying_;
    OrderFormCore* und_form_{nullptr};  // the underlying's contract at the broker (Stock price's conditions name it)
    QPointer<BracketConfirmDialog> bracket_dialog_;
    QString bracket_abandoned_;
    QStringList last_bracket_refs_;
    QCheckBox* tpsl_switch_{nullptr};
    QComboBox* basis_box_{nullptr};
    QLabel* tp_cap_{nullptr};
    QLabel* sl_cap_{nullptr};
    QLabel* tp_sym_{nullptr};
    QLabel* sl_sym_{nullptr};
    QToolButton* tp_down_{nullptr};
    QToolButton* tp_up_{nullptr};
    QToolButton* sl_down_{nullptr};
    QToolButton* sl_up_{nullptr};
    LadderSpinBox* tp_box_{nullptr};
    LadderSpinBox* sl_box_{nullptr};
    QLabel* tp_note_{nullptr};
    QLabel* sl_note_{nullptr};
    QList<QWidget*> row_widgets_;  // the TP and SL rows' widgets, hidden while TP / SL is off
    QString und_lookup_key_;       // the broker and underlying the underlying's contract was asked for
    quint64 und_lookup_gen_{0};    // the broker's connection when it was asked (a failed lookup is asked again on a new one)
    InstrumentId und_quote_id_{0};  // the underlying whose bid and ask und_form_ asks for, or 0 (sync_underlying_quote)
    QString convert_fail_;         // why the last basis change couldn't convert (the status line, until its cause clears)
    bool convert_fail_quote_{false};  // ... and whether that cause was the estimate's quotes
    bool buy_bracket_shown_{false};   // BUY read "BUY + TP/SL" (a click sends what the button said, or nothing)
};

}  // namespace swa::ui
