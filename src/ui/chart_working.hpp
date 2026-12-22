// SPDX-License-Identifier: Apache-2.0
// swa_ui: working orders on the chart (docs/bracket-orders-plan.md B7, decision 0018). The pure parts (a dragged line's new
// prices, the prompt's question, the close warning's brackets) and two small widgets over the chart: the prompt that asks
// before a dragged line modifies its order, and the bracket's card (Cancel exits, Flatten). Neither widget writes order
// state: the window sends every change through OrderService (amend_draft, confirm and submit; cancel).
#pragma once

#include <QFrame>
#include <QHash>
#include <QSet>
#include <QString>
#include <QVector>

#include <deque>
#include <functional>
#include <optional>

#include "base/types.hpp"
#include "market/broker.hpp"
#include "trading/order_service.hpp"

class QCheckBox;
class QLabel;
class QPushButton;
class QVBoxLayout;

namespace swa::store {
class UserStore;
}
namespace swa::market {
class MarketCalendar;
}

namespace swa::ui {

// Settings → Trading (decision 0018, "Dragging a working line"): ask before a dragged line modifies its order (default on).
// Off: releasing the line sends the modify. The plan's key (docs/bracket-orders-plan.md, "Store changes").
inline constexpr const char* kChartOrderDragConfirmKey = "chart_order_drag_confirm";
bool drag_confirm(store::UserStore* u);

// ---------------------------------------------------------------- a dragged line
// The prices an order has with its line at `line_price`, on its contract's tick ladder: a limit's limit, a stop's stop, a
// stop-limit's stop with its limit moved the same distance (the gap between them stays). NaN where the type has none.
// An order that waits for another contract's price (an option bracket's exit, B10) is drawn at that level: its line moves the
// level, on the trigger grid (market::snap_trigger), and keeps the order's own prices.
struct LineMove {
    double stop{kNaN};
    double limit{kNaN};
    double line{kNaN};     // where the line is: the trigger's level, else the stop for a stop type, else the limit
    double trigger{kNaN};  // the trigger's new level (B10)
};
LineMove line_move(const market::OrderRequest& r, double line_price);
// The order's line price now: the level its trigger waits for (B10), else a stop's stop, else its limit.
double line_price(const market::OrderRequest& r);
// The chart an order's line is drawn on: the symbol its trigger watches (B10), else its own.
QString line_symbol(const market::OrderRequest& r);
// How long a move may wait in the prompt, like any order's confirmation (Phase 8: 30 s, and bound to the connection).
inline constexpr Millis kMovePromptMs = 30000;
// What the prompt asks: "Move the stop to 583.00?", "Move the target to 585.50?", "Move the entry to 583.20?", "Move the buy
// limit to 9.80?"; a stop-limit adds its limit ("Move the stop to 582.50 (limit 582.40)?"); an option's exit its level ("Move
// the target to SPY ≥ 586.00?", B10).
QString move_question(const market::OrderRequest& r, const LineMove& m, int decimals);

// ---------------------------------------------------------------- the close warning (D6)
// The regular session's end around `now` for an instrument, and its clock time as the exchange reads it ("16:00 ET").
struct SessionEnd {
    Millis at{0};
    QString text;
};
using SessionClose = std::function<std::optional<SessionEnd>(const Instrument&, Millis now)>;
// From the calendar (its early closes included): the regular session containing `now`; none outside one, for a synthetic
// instrument, or where the hours aren't known. A stock with no exchange is read as "US".
SessionClose calendar_close(const market::MarketCalendar* cal);
// The date at `now` as the instrument's exchange reads it (an option's "USOPT": New York), from the calendar's zone; the
// PC's own date without a calendar. QB3: whether an option expires today.
QDate exchange_date(const market::MarketCalendar* cal, const Instrument& in, Millis now);
// A time as the exchange's clock reads it ("15:41 ET"), from the calendar's zone for `exchange` (a stock's: "US"); the PC's
// own clock, unlabelled, without a calendar.
using TimeText = std::function<QString(Millis)>;
TimeText exchange_time(const market::MarketCalendar* cal, const QString& exchange = "US");

inline constexpr int kExitsWarningMinutes = 15;
struct ExpiringBracket {
    QString bracket_id, broker, account, symbol;
    Millis close{0};
    QString text;  // "SPY exits expire at 16:00 ET. The position stays open."
};
// Every bracket of the app's whose entry has filled something and that has a Day exit still open, from kExitsWarningMinutes
// before its session's close until the close. Nothing is sent; the chart and the Orders dock show the text.
QVector<ExpiringBracket> expiring_brackets(const std::deque<orders::TrackedOrder>& all, Millis now, const SessionClose& close);

// ---------------------------------------------------------------- a bracket's position
// What a bracket has bought (or sold) and closed, over each role's whole replace chain.
struct BracketPosition {
    market::Side side{market::Side::Buy};  // the entry's
    double entry_filled{0};
    double entry_cost{0};   // filled × average fill
    double exits_filled{0};
    Millis last_fill{0};    // the entry's newest fill
    QString symbol;         // the entry's: an option's display name ("SPY 19 Dec 26 585 C", B10)
    bool option{false};     // an option bracket (B10): its quantities are contracts
    double held() const { return std::max(0.0, entry_filled - exits_filled); }
    // "100 shares", "1 share", "2 contracts" (B10).
    QString held_text() const {
        const double h = held();
        return QString::number(h) + (option ? (h == 1 ? " contract" : " contracts") : (h == 1 ? " share" : " shares"));
    }
    double average() const { return entry_filled > 1e-9 ? entry_cost / entry_filled : kNaN; }
};
BracketPosition bracket_position(const orders::OrderService& svc, const QString& bracket_id);

// ---------------------------------------------------------------- the prompt
// "Move the stop to 583.00?  [Undo] [Send modify]" under the moved line's tag (the mockup's step 4). Warnings from the
// service get an "I understand" box each; Send modify stays off until every one is ticked. Notices are listed. Enter does
// nothing (Send modify is never the default); Esc is Undo.
class OrderMovePrompt : public QFrame {
    Q_OBJECT
public:
    explicit OrderMovePrompt(QWidget* parent = nullptr);
    // The account the modify goes to, as the order ticket names it, with its PAPER or LIVE badge; Send modify is coloured
    // the same.
    void set_account(const QString& name, market::PaperFlag paper);
    void set_question(const QString& text);
    // The service's issues for the move (no refusals: a refused move never gets a prompt). Ticked boxes stay ticked while
    // their warning does.
    void set_issues(const QVector<orders::Issue>& issues);
    // Whether `issues` are the ones shown (warnings and notices, by code and text): Send modify sends only what was read.
    bool shows(const QVector<orders::Issue>& issues) const;
    QSet<QString> acks() const;
    bool ready() const;  // every warning acknowledged
    QPushButton* send_button() const { return send_; }
    QPushButton* undo_button() const { return undo_; }
    QLabel* question() const { return question_; }
    QLabel* account() const { return account_; }

Q_SIGNALS:
    void send();
    void undo();

protected:
    void keyPressEvent(QKeyEvent* e) override;

private:
    void update_send();
    QLabel* account_{nullptr};
    QLabel* question_{nullptr};
    QStringList shown_;  // the issues shown, as level|code|text
    QVBoxLayout* issues_{nullptr};
    QHash<QString, QCheckBox*> boxes_;  // by warning code
    QVector<QLabel*> notes_;
    QPushButton* undo_{nullptr};
    QPushButton* send_{nullptr};
};

// ---------------------------------------------------------------- the bracket's card
// "Bracket · SPY  ENTRY FILLED / Bought 100 @ 583.48 · 15:41 / Target 585.50 · working / Stop 582.50 → 583.00 · not sent"
// with Cancel exits and Flatten N (D5), at the chart's top left. Opened by a click on a bracket line's tag; it closes with
// its × or once nothing of the bracket is open and nothing is held.
class BracketCard : public QFrame {
    Q_OBJECT
public:
    explicit BracketCard(QWidget* parent = nullptr);
    void set_bracket(const QString& id) { bracket_id_ = id; }
    const QString& bracket_id() const { return bracket_id_; }
    // The card from the service's orders. `moving`: a leg's ref and the line price it was dragged to, not sent. `notice`: the
    // close warning, if any. `flattening`: Flatten is waiting for the broker. False when there is nothing left to show.
    bool refresh(const orders::OrderService& svc, int decimals, const QString& moving_ref, double moving_to, const QString& notice,
                 bool flattening);
    QPushButton* cancel_exits_button() const { return cancel_exits_; }
    QPushButton* flatten_button() const { return flatten_; }
    QPushButton* close_button() const { return close_; }
    QString text() const;  // the rows, for tests
    TimeText time_text;    // the fill time as the card writes it (the window gives the exchange's clock)

Q_SIGNALS:
    void cancel_exits();
    void flatten();
    void closed();

private:
    QString bracket_id_;
    QLabel* title_{nullptr};
    QLabel* badge_{nullptr};
    QLabel* rows_{nullptr};
    QLabel* note_{nullptr};
    QPushButton* cancel_exits_{nullptr};
    QPushButton* flatten_{nullptr};
    QPushButton* close_{nullptr};
};

}  // namespace swa::ui
