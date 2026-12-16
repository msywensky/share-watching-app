// SPDX-License-Identifier: Apache-2.0
// swa_ui: the Quick Trade panel, docked on the right of the Option Chain window (docs/quick-trade-plan.md, decision 0017).
// A click on a call or a put in the chain loads that contract: a Bid cell following the bid, an Ask cell the ask, any
// other cell of that side the mid. The form is bound to the contract, not the row, and follows only that contract's own
// quote, through its own hold. It checks nothing itself: every order rule is OrderService's, reached through the
// OrderFormCore it shares with the Order Ticket.
#pragma once

#include <QDate>
#include <QFrame>
#include <QHash>
#include <QSet>
#include <QTimer>

#include "ui/order_form.hpp"

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QToolButton;
class QVBoxLayout;

namespace swa::ui {

class LadderSpinBox;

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

Q_SIGNALS:
    void loaded_changed(swa::InstrumentId id);  // 0 when cleared; the chain marks the loaded contract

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
    // Commits text typed in the quantity and price boxes; false if the box couldn't take it as typed (nothing is sent).
    bool commit_typed();
    // While a confirmation is open: closes it if the panel's account or contract is no longer the one confirmed.
    void abandon_if_changed(const QString& why);
    bool is_limit() const;
    bool have_account() const;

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
    QSet<QString> acks_buy_, acks_sell_;
    QSet<QString>& acks(market::Side s) { return s == market::Side::Sell ? acks_sell_ : acks_buy_; }
    const QSet<QString>& acks(market::Side s) const { return s == market::Side::Sell ? acks_sell_ : acks_buy_; }
    void clear_acks() {
        acks_buy_.clear();
        acks_sell_.clear();
    }
    static QString ack_key(market::Side s, const QString& code) { return (s == market::Side::Sell ? "sell:" : "buy:") + code; }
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
};

}  // namespace swa::ui
