// SPDX-License-Identifier: Apache-2.0
// swa_ui: the Order Ticket, its confirmation dialog and the tick-ladder spin box (docs/ib-alpaca-trading-plan.md,
// Phase 8 item 5; the look is decision 0014). The ticket is a floating, non-modal window (one at a time; a new entry
// point reuses it). It checks nothing itself: every field change runs orders::OrderService::validate() and the ticket
// shows what comes back in one status line (a warning with its acknowledge box, else the trading state) and in the
// action button's tooltip (refusals while it is disabled, notices while it is enabled). The action button opens the
// confirmation dialog, bound to the exact order and expiring after 30 s; OrderService re-checks everything when
// Place order is pressed.
#pragma once

#include <QDialog>
#include <QDoubleSpinBox>
#include <QHash>
#include <QLabel>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QWidget>

#include <functional>
#include <optional>

#include "history/history.hpp"
#include "hub/hub.hpp"
#include "market/broker.hpp"
#include "trading/order_service.hpp"
#include "ui/app_context.hpp"
#include "ui/order_form.hpp"

class QAbstractButton;
class QCheckBox;
class QComboBox;
class QFrame;
class QHBoxLayout;
class QPushButton;
class QToolButton;
class QVBoxLayout;

namespace swa::ui {

class OptionPicker;

// Whether trading entry points are shown: an order service with at least one broker's router.
bool trading_available(const AppContext& ctx);
QString paper_text(market::PaperFlag p);  // "PAPER", "LIVE", "UNKNOWN"

// The quantity buttons' values (Settings → Trading): four positive whole numbers, comma- or space-separated.
// Empty result: not valid. Defaults are the strings the settings fall back to.
QVector<int> parse_qty_buttons(const QString& text);
QVector<int> qty_buttons_for(AppContext& ctx, bool option);  // the stored values, or the defaults when missing or invalid

// The header's contract name: never cut with "…". It is shown at the large font if it fits one line, else the font
// shrinks (not below the widget's base font), else the name wraps onto more lines.
class FitLabel : public QLabel {
public:
    using QLabel::QLabel;
    void set_fit_fonts(const QFont& largest, const QFont& smallest);
    QFont fitted_font(int width) const;  // the font the text is drawn in at this width
    int line_count(int width) const;     // lines drawn at this width
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int w) const override;

protected:
    void paintEvent(QPaintEvent*) override;

private:
    QFont max_font_, min_font_;
};

// A limit-price box whose arrows follow the contract's tick ladder, across tier boundaries.
class LadderSpinBox : public QDoubleSpinBox {
    Q_OBJECT
public:
    explicit LadderSpinBox(QWidget* parent = nullptr);
    void set_ladder(const market::TickLadder& l);
    const market::TickLadder& ladder() const { return ladder_; }
    void stepBy(int steps) override;
    // The box keeps decimals() at 4 for a sub-cent tier so any tick can be typed, but shows the precision of the tier at
    // this price, adding digits only when the value needs them (10.035 shows "10.035"): the text never hides the value.
    QString textFromValue(double v) const override;
    // No value yet (the minimum) shows nothing: not 0.00, and not a special text such as a dash, beside which nothing
    // typed is a number, so a click into the box couldn't type a level (Quick Trade's TP and SL rows). An empty box is typed
    // into, never stepped: a step from nothing would be a price of one tick.
    void set_blank_at_minimum(bool on);
    Q_SIGNAL void user_edited();  // typed into or stepped (arrows, keys, wheel), even if the value didn't change
    bool can_step(int dir) const { return stepEnabled() & (dir > 0 ? StepUpEnabled : StepDownEnabled); }  // for the ticket's arrows
    // The box's width to show `text` whole, without scrolling it, in its font and style (frame and any arrows included).
    int width_for(const QString& text) const;

protected:
    StepEnabled stepEnabled() const override;

private:
    // The price the box shows: text still being typed counts, though value() has it only once the box is left (keyboard
    // tracking is off) and the arrow buttons beside the box take no focus. Steps start here, never from an older price.
    double shown_value() const;

    market::TickLadder ladder_;
    bool blank_at_minimum_{false};
};

// The wheel changes `w` only while it has focus, so a scroll over a form never changes what it would send.
void wheel_only_with_focus(QWidget* w);

// What the confirmation shows beyond the order itself (the ticket fills it in).
struct ConfirmDetails {
    QString broker_name;  // shown with the masked account in the header strip
    QString notional;     // "$606.20", or empty
    QString quote_now;    // "bid 303.05 · ask 303.15 (2 s)", or empty
    // The confirm-time notices the owner wants to see before placing (decision 0014): a limit far through the market and
    // a wide option spread. Shown as amber lines; they never block.
    QStringList cautions;
};

// The separate confirmation: a header strip (PAPER blue / LIVE red) with the masked account and broker, the order as
// a big BUY/SELL line, key-value rows, a countdown to the expiry, Cancel (the default, so Enter never places an
// order) and an action button coloured by side. Accepted only while the confirmation has not expired.
class OrderConfirmDialog : public QDialog {
    Q_OBJECT
public:
    OrderConfirmDialog(const orders::Confirmation& c, const ConfirmDetails& details, std::function<Millis()> now,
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

// What a bracket's confirmation shows beyond its legs (the draft ticket fills it in).
struct BracketConfirmDetails {
    QString broker_name;
    QString cost;       // at the entry: "$1,000.00", or empty
    QString max_loss;   // at the stop: "-$30.00"
    QString gain;       // at the target: "+$50.00"
    QString quote_now;  // as a single order's
    QStringList cautions;
    // An option bracket's (QB3, decision 0020 T6): today's regular close as the exchange reads it ("13:00 ET", an early close
    // included), empty when the calendar can't say; and whether the option expires today. The close caution is made from
    // them, never from a fixed 16:00.
    QString session_close;
    bool expires_today{false};
};

// A bracket's confirmation (B6): the header strip, one row per leg (# · Leg · Side · Qty · Type and price · TIF · When),
// what the legs do together, the cost, the loss at the stop and the gain at the target, the cautions, the countdown,
// Back (the default) and Place 3 orders. One decision for the three; accepted only before it expires. An option bracket's
// (B10's exits on the underlying, QB2's on the option's own price) says "Loss if filled at stop", since its stop can fill
// worse or not at all, and when its exits end.
class BracketConfirmDialog : public QDialog {
    Q_OBJECT
public:
    BracketConfirmDialog(const orders::BracketConfirmation& c, const BracketConfirmDetails& details, std::function<Millis()> now,
                         QWidget* parent = nullptr);
    QPushButton* place_button() const { return place_; }
    QLabel* countdown() const { return countdown_; }
    bool expired() const;
    // Each leg's row as shown, cells joined by " | " (tests).
    QStringList rows() const { return rows_; }

private:
    void tick();
    orders::BracketConfirmation c_;
    std::function<Millis()> now_;
    QPushButton* place_{nullptr};
    QLabel* countdown_{nullptr};
    QStringList rows_;
    QTimer timer_;
};

// Whether the ticket's Modify takes this order: every type it offers, but not a bracket's stop (a bracket's stops are moved
// on the chart, bracket plan B7).
inline bool ticket_modifies(const orders::TrackedOrder& o) {
    return !market::has_stop(o.request.type) || o.request.bracket_id.isEmpty();
}

class OrderTicket : public QWidget {
    Q_OBJECT
public:
    explicit OrderTicket(AppContext& ctx, QWidget* parent = nullptr);
    ~OrderTicket() override;
    // A new order; reuses the window if it is open.
    void open(const TicketRequest& r);
    // An amend of a working app-owned order: its quantity (the new total) and its type's prices only. Does nothing for an
    // order ticket_modifies refuses.
    void open_amend(const QString& order_ref);

    // The quantity buttons follow Settings → Trading (called by the main window after Settings is saved).
    void reload_settings();

    // Tests.
    const Instrument& instrument() const { return core_->instrument(); }
    OrderFormCore* form() const { return core_; }
    bool amending() const { return !target_ref_.isEmpty(); }
    bool account_lost() const { return account_lost_; }
    bool contract_resolved() const { return core_->contract().has_value(); }
    QComboBox* account_box() const { return account_; }
    QPushButton* buy_button() const { return buy_; }
    QPushButton* sell_button() const { return sell_; }
    market::Side side() const;
    QComboBox* type_box() const { return type_; }
    QComboBox* tif_box() const { return tif_; }
    QDoubleSpinBox* quantity_box() const { return qty_; }
    const QVector<QPushButton*>& qty_buttons() const { return qty_buttons_; }
    LadderSpinBox* limit_box() const { return limit_; }
    LadderSpinBox* stop_box() const { return stop_; }
    QWidget* stop_field() const { return stop_frame_; }  // the framed field: shown for the stop types only
    QWidget* limit_field() const { return limit_frame_; }  // the framed field: limit box, Bid/Mid/Ask and the arrows
    QPushButton* bid_button() const { return bid_btn_; }
    QPushButton* mid_button() const { return mid_btn_; }
    QPushButton* ask_button() const { return ask_btn_; }
    QPushButton* preview_button() const { return preview_btn_; }
    QPushButton* submit_button() const { return submit_; }
    QLabel* badge_label() const { return badge_; }
    QLabel* quote_label() const { return quote_; }  // the source line: provider · snapshot · DELAYED
    QLabel* price_label() const { return price_; }
    QLabel* age_label() const { return age_; }
    QLabel* bid_value() const { return bid_val_; }
    QLabel* mid_value() const { return mid_val_; }
    QLabel* ask_value() const { return ask_val_; }
    QPushButton* position_button() const { return position_; }  // the pill: a click fills Quantity
    QLabel* notional_label() const { return notional_; }
    QLabel* max_notional_label() const { return max_notional_lbl_; }
    QLabel* status_label() const { return status_; }
    QColor border_colour() const { return border_; }
    QString status_text() const { return status_plain_; }  // what the status line says, without markup
    QLabel* preview_label() const { return preview_; }
    QLabel* contract_label() const { return contract_lbl_; }
    OptionPicker* picker() const { return picker_; }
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
    void paintEvent(QPaintEvent* e) override;
    void changeEvent(QEvent* e) override;

private:
    enum class Kind { None, Ok, Warn, Err, Info };  // the status line's colouring
    void build_ui();
    void apply_style();  // the stylesheet and fonts, from the palette and the widget font (theme and font changes)
    void rebuild_accounts(const QString& broker, const QString& account, bool keep_choice);
    void account_changed();
    void field_changed();  // a field the owner changed: clears what the last send said, then revalidates
    void clear_preview();  // the figures were for another draft
    void resolve_contract();
    void show_picker(bool on);       // the expiry, call/put and strike lists: a new option order only
    void contract_picked();          // another contract, or none yet: nothing of the old one's order is kept but its size
    void fill_first_price();         // a picked contract's limit: the ask (a sell's bid), from its first quote now
    void grow_with(const std::function<void()>& change);  // the window takes the height of rows shown, and gives it back
    void apply_capabilities();
    void watch_quote();
    void refresh_quote();
    void refresh_position();
    double position_quantity() const;  // what a click on the position pill fills in; 0 when it fills nothing
    void refresh_notional();
    void refresh_qty_buttons();
    void refresh_badge();
    market::OrderType type() const;  // the working order's own when modifying, else the chosen one
    void show_type_fields();         // which price fields the type uses
    void type_changed();             // a new order's type: puts the limit box on that type's own limit
    void set_limit(double v);        // by the ticket itself, not by the owner; nothing (0) for no price
    void follow_stop();              // a new stop-limit's limit, the saved ticks past its stop, until the owner sets it
    void follow_order();             // Modify: a price or quantity changed elsewhere is taken, unless the owner changed it here
    void limit_by_hand();            // the owner set the limit: it follows nothing any more
    void toggle_follow(int which);  // 0 bid, 1 mid, 2 ask: on, the limit price follows that side of the quote
    void release_follow();          // all of Bid/Mid/Ask off
    void follow_price();            // puts the limit at the followed price, if one is on and the order is a limit order
    void set_price(int which);      // 0 bid, 1 mid, 2 ask
    void set_side(market::Side s);
    void set_transient(const QString& text, Kind kind);  // an outcome of an action; stays until the next field change
    void update_status();
    void update_submit();
    void update_enabled_arrows();
    void on_preview();
    void on_submit();
    // The account the ticket acts for: the working order's own when modifying (never what the combo shows), else the chosen one.
    QString selected_broker() const;
    QString selected_account() const;
    bool have_account() const;
    market::IOrderRouter* router() const;

    const Instrument& in() const { return core_->instrument(); }

    AppContext& ctx_;
    orders::OrderService* svc_;
    // The instrument, its contract and the lookup, the quote hold, and the sending sequence (shared with Quick Trade).
    OrderFormCore* core_;
    QString target_ref_;  // amend
    quint64 preview_seq_{0};  // a preview answer for an older draft is dropped
    bool loading_{false};
    bool following_{false};  // the limit box is being set by the ticket (a followed price or stop), not by the owner
    // The limit box holds a stop-limit's limit. It is another price than a limit order's, which waits in own_limit_ and comes
    // back with its type: a sell stop-limit's limit, kept for a Limit order, would sell at once.
    bool limit_is_stops_{false};
    double own_limit_{0};
    bool limit_follows_stop_{false};
    bool first_price_{false};  // a picked contract's limit still waits for its first quote
    Millis picked_quote_{0};   // that contract's quote time when it was picked: one kept from an earlier look, or 0
    // The working order's values the Modify ticket last saw: a box still at its value here was not changed by the owner.
    double seen_qty_{0}, seen_limit_{0}, seen_stop_{0};
    bool account_lost_{false};  // the chosen account left the list: nothing is chosen until the owner picks one
    QSet<QString> acks_;
    QVector<orders::Issue> issues_;
    QHash<QString, QCheckBox*> ack_boxes_;  // warning code -> its acknowledge box, kept across revalidations
    QTimer age_timer_;
    QString last_ref_;
    QString sent_said_;  // what the broker said against it (sent_problem), as shown: each is said once
    void follow_sent();
    // The status line's sources, highest priority first: an outcome (sent, refused, ...), the contract lookup, then what
    // validate() returned (a warning, else the trading state).
    QString transient_;
    Kind transient_kind_{Kind::None};
    QString status_plain_;
    QColor border_;  // the window border: PAPER blue, LIVE red, neutral without an account

    QLabel* contract_lbl_{nullptr};
    OptionPicker* picker_{nullptr};
    QLabel* badge_{nullptr};
    QLabel* quote_{nullptr};
    QLabel* price_{nullptr};
    QLabel* age_{nullptr};
    QLabel* bid_val_{nullptr};
    QLabel* mid_val_{nullptr};
    QLabel* ask_val_{nullptr};
    QLabel* qty_caption_{nullptr};
    QComboBox* account_{nullptr};
    QPushButton* buy_{nullptr};
    QPushButton* sell_{nullptr};
    QPushButton* position_{nullptr};
    QDoubleSpinBox* qty_{nullptr};
    QVector<QPushButton*> qty_buttons_;
    QComboBox* type_{nullptr};
    QComboBox* tif_{nullptr};
    LadderSpinBox* limit_{nullptr};
    LadderSpinBox* stop_{nullptr};
    QLabel* stop_caption_{nullptr};
    QWidget* stop_frame_{nullptr};
    QWidget* limit_frame_{nullptr};
    QPushButton* bid_btn_{nullptr};
    QPushButton* mid_btn_{nullptr};
    QPushButton* ask_btn_{nullptr};
    QLabel* notional_{nullptr};
    QLabel* max_notional_lbl_{nullptr};
    QLabel* preview_{nullptr};
    QFrame* status_frame_{nullptr};
    QLabel* status_{nullptr};
    QHBoxLayout* ack_layout_{nullptr};
    QPushButton* preview_btn_{nullptr};
    QPushButton* submit_{nullptr};
    QToolButton* qty_up_{nullptr};
    QToolButton* qty_down_{nullptr};
    QToolButton* limit_up_{nullptr};
    QToolButton* limit_down_{nullptr};
    QToolButton* stop_up_{nullptr};
    QToolButton* stop_down_{nullptr};
    QString applied_style_, status_style_;
    bool styling_{false};
};

}  // namespace swa::ui
