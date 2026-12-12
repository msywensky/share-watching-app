// SPDX-License-Identifier: Apache-2.0
// swa_ui: the Order Ticket, its confirmation dialog and the tick-ladder spin box (docs/ib-alpaca-trading-plan.md,
// Phase 8 item 5). The ticket is a floating, non-modal window (one at a time; a new entry point reuses it). It checks
// nothing itself: every field change runs orders::OrderService::validate() and the ticket lists what comes back
// (refusals, warnings with an acknowledge box, notices, passes). Submit opens the confirmation dialog, bound to the
// exact order and expiring after 30 s; OrderService re-checks everything when Place order is pressed.
#pragma once

#include <QDialog>
#include <QDoubleSpinBox>
#include <QHash>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QWidget>

#include <optional>

#include "history/history.hpp"
#include "hub/hub.hpp"
#include "market/broker.hpp"
#include "trading/order_service.hpp"
#include "ui/app_context.hpp"

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QVBoxLayout;

namespace swa::ui {

// Whether trading entry points are shown: an order service with at least one broker's router.
bool trading_available(const AppContext& ctx);
QString paper_text(market::PaperFlag p);  // "PAPER", "LIVE", "UNKNOWN"

// A limit-price box whose arrows follow the contract's tick ladder, across tier boundaries.
class LadderSpinBox : public QDoubleSpinBox {
    Q_OBJECT
public:
    explicit LadderSpinBox(QWidget* parent = nullptr);
    void set_ladder(const market::TickLadder& l);
    const market::TickLadder& ladder() const { return ladder_; }
    void stepBy(int steps) override;

protected:
    StepEnabled stepEnabled() const override;

private:
    market::TickLadder ladder_;
};

// The separate confirmation: account and LIVE/PAPER at the top, the order, a countdown to the expiry and a
// "Place order" button coloured by side. Accepted only while the confirmation has not expired.
class OrderConfirmDialog : public QDialog {
    Q_OBJECT
public:
    // `broker_name` is shown with the masked account under the LIVE/PAPER badge.
    OrderConfirmDialog(const orders::Confirmation& c, const QString& summary, const QString& broker_name, std::function<Millis()> now,
                       QWidget* parent = nullptr);
    QPushButton* place_button() const { return place_; }
    QLabel* countdown() const { return countdown_; }
    bool expired() const;

private:
    void tick();
    orders::Confirmation c_;
    std::function<Millis()> now_;
    QPushButton* place_{nullptr};
    QLabel* countdown_{nullptr};
    QTimer timer_;
};

class OrderTicket : public QWidget {
    Q_OBJECT
public:
    explicit OrderTicket(AppContext& ctx, QWidget* parent = nullptr);
    ~OrderTicket() override;
    // A new order; reuses the window if it is open.
    void open(const TicketRequest& r);
    // An amend of a working app-owned order: quantity (new total) and limit price only.
    void open_amend(const QString& order_ref);

    // Tests.
    const Instrument& instrument() const { return in_; }
    bool amending() const { return !target_ref_.isEmpty(); }
    bool account_lost() const { return account_lost_; }
    bool contract_resolved() const { return contract_.has_value(); }
    QComboBox* account_box() const { return account_; }
    QComboBox* side_box() const { return side_; }
    QComboBox* type_box() const { return type_; }
    QComboBox* tif_box() const { return tif_; }
    QDoubleSpinBox* quantity_box() const { return qty_; }
    LadderSpinBox* limit_box() const { return limit_; }
    QPushButton* bid_button() const { return bid_btn_; }
    QPushButton* mid_button() const { return mid_btn_; }
    QPushButton* ask_button() const { return ask_btn_; }
    QPushButton* preview_button() const { return preview_btn_; }
    QPushButton* submit_button() const { return submit_; }
    QLabel* quote_label() const { return quote_; }
    QLabel* position_label() const { return position_; }
    QLabel* status_label() const { return status_; }
    QLabel* preview_label() const { return preview_; }
    QLabel* contract_label() const { return contract_lbl_; }
    const QVector<orders::Issue>& issues() const { return issues_; }
    QCheckBox* ack_box(const QString& code) const { return ack_boxes_.value(code); }
    orders::Draft draft() const;
    void revalidate();
    // Runs before the confirmation dialog is shown (tests reach the dialog through it).
    std::function<void(OrderConfirmDialog*)> on_confirm_dialog;
    QString last_order_ref() const { return last_ref_; }

Q_SIGNALS:
    void submitted(const QString& order_ref);

protected:
    void hideEvent(QHideEvent* e) override;
    void showEvent(QShowEvent* e) override;

private:
    void rebuild_accounts(const QString& broker, const QString& account, bool keep_choice);
    void account_changed();
    void resolve_contract();
    void apply_capabilities();
    void watch_quote();
    void refresh_quote();
    void refresh_position();
    void set_price(int which);  // 0 bid, 1 mid, 2 ask
    void update_submit_colour();
    void on_preview();
    void on_submit();
    QString order_summary(const orders::Draft& d) const;
    QString selected_broker() const;
    QString selected_account() const;
    market::IOrderRouter* router() const;

    AppContext& ctx_;
    orders::OrderService* svc_;
    Instrument in_;
    QString target_ref_;  // amend
    std::optional<market::BrokerContract> contract_;
    QString contract_broker_;
    quint64 resolve_seq_{0};
    bool loading_{false};
    bool account_lost_{false};  // the chosen account left the list: nothing is chosen until the owner picks one
    QSet<QString> acks_;
    QVector<orders::Issue> issues_;
    QHash<QString, QCheckBox*> ack_boxes_;
    QHash<QString, QWidget*> issue_widgets_;  // "<level>:<code>" -> its label or checkbox, kept across revalidations
    hub::Subscription quote_sub_, feed_sub_;
    history::QuoteWatch quote_hold_;  // the stock's price, while the ticket is shown (none for an option: its ticks come from the hub)
    QTimer age_timer_;
    QString last_ref_;

    QLabel* contract_lbl_{nullptr};
    QLabel* quote_{nullptr};
    QComboBox* account_{nullptr};
    QComboBox* side_{nullptr};
    QLabel* position_{nullptr};
    QDoubleSpinBox* qty_{nullptr};
    QComboBox* type_{nullptr};
    QComboBox* tif_{nullptr};
    LadderSpinBox* limit_{nullptr};
    QPushButton* bid_btn_{nullptr};
    QPushButton* mid_btn_{nullptr};
    QPushButton* ask_btn_{nullptr};
    QWidget* issues_box_{nullptr};
    QVBoxLayout* issues_layout_{nullptr};
    QPushButton* preview_btn_{nullptr};
    QLabel* preview_{nullptr};
    QPushButton* submit_{nullptr};
    QLabel* status_{nullptr};
};

}  // namespace swa::ui
