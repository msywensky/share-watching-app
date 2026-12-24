// SPDX-License-Identifier: Apache-2.0
// swa_ui: what every order form shares (docs/quick-trade-plan.md, Q0): the Order Ticket and the option chain's Quick
// Trade panel are two faces over one OrderFormCore. It holds no widgets. It owns the instrument, its broker contract (the
// lookup and its tick ladder), the hold on the instrument's quote, the rule for picking an account, the followed price,
// and the one sending sequence: validate -> confirm -> the confirmation dialog -> submit. The sequence takes the draft
// once, when the form's button is pressed, and submits the Confirmation it got for it: never a draft rebuilt after the
// dialog, whatever the form shows by then.
#pragma once

#include <QColor>
#include <QObject>
#include <QPalette>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QVector>

#include <functional>
#include <optional>

#include "base/format.hpp"
#include "history/history.hpp"
#include "hub/hub.hpp"
#include "market/broker.hpp"
#include "trading/order_service.hpp"
#include "ui/app_context.hpp"

class QWidget;

namespace swa::ui {

class OrderConfirmDialog;

// ---- colours both forms use (their text: base/format.hpp)
// PAPER (blue) and LIVE (red) are the same in both themes; they are the documented exceptions to "colours come from the theme".
inline constexpr const char* kLiveColour = "#c5221f";
inline constexpr const char* kPaperColour = "#1a73e8";
// The semantic colours, chosen per theme (dark or light by the palette's window colour).
struct OrderTones {
    QColor buy, sell, warn, ok, orange;
    bool dark{true};
};
OrderTones order_tones(const QPalette& p);
QColor mix_colour(const QColor& a, const QColor& b, qreal t);  // `a` towards `b` by `t` (0..1)
// A filled action button in colour `c` (Buy green, Sell red), its disabled look muted from the palette.
QString action_button_style(const QColor& c, const QPalette& pal);

// ---- what became of an order a form sent
// The sentence a form shows when the broker rejected one of `refs` (the entry first), or reported a problem with one it
// hasn't settled (Unknown); empty otherwise. An order the router refused before it was written is not the broker's
// rejection: dispatch_failed says that one.
QString sent_problem(const orders::OrderService& svc, const QStringList& refs);

// ---- the followed price
enum class Follow : int { None = -1, Bid = 0, Mid = 1, Ask = 2 };
// How a mid between two ticks is put on the ladder. Passive: down for a buy, up for a sell (the ticket, which knows the
// side first). Nearest: the nearest tick, a tie rounding down, for either side (Quick Trade, whose side is the button).
enum class MidRounding { Passive, Nearest };
// The price a followed side gives, on the ladder; NaN when the quote has no usable price for it.
double followed_price(const market::MarketQuote& q, Follow which, market::Side side, const market::TickLadder& ladder,
                      MidRounding rounding);
// Why a followed price is not live, or empty when it is: Bid needs a bid, Ask an ask, Mid both; each positive, the quote
// not crossed, and each side quoted within `fresh_ms` of `now`. A form that follows refuses to send while this says
// anything (docs/quick-trade-plan.md, "What a loaded contract follows").
QString follow_problem(const std::optional<market::MarketQuote>& q, Follow which, Millis now, Millis fresh_ms);

// When a confirmation dialog's countdown ends, on the wall clock: the time the service has left for the confirmation
// (`expires_at` is on the service's clock), so the dialog never outlasts it (decision 0021, D3).
Millis confirm_deadline(const orders::OrderService& svc, Millis expires_at);

// ---- the account choice
// The accounts a form lists and which one it picks (`keep_choice`: a rebuild after the accounts changed; false: a (re)open).
// A reopen picks the requested account; if none was requested, the first enabled one; if one was requested and isn't listed,
// none. A rebuild that no longer lists the chosen account (it left the login, the broker reconnected) picks none: falling
// back to another could move a draft to another broker or from paper to live. Once lost it stays lost until an explicit
// choice. `modifying`: the order's own account is always listed, even when it isn't on a login now.
struct AccountList {
    struct Item {
        QString text, key, tooltip;
    };
    QVector<Item> items;
    int pick{-1};
    bool lost{false};  // the requested or chosen account isn't listed: nothing is chosen
};
AccountList list_accounts(const AppContext& ctx, const QString& broker, const QString& account, bool keep_choice, bool lost_before,
                          bool modifying);

class OrderFormCore : public QObject {
    Q_OBJECT
public:
    explicit OrderFormCore(AppContext& ctx, QObject* parent = nullptr);
    ~OrderFormCore() override;
    orders::OrderService* service() const { return svc_; }

    // ---- the instrument and its broker contract
    void set_instrument(const Instrument& in) { in_ = in; }
    const Instrument& instrument() const { return in_; }
    // Looks the instrument up at `broker`'s router (an answer for an older lookup is dropped). Emits contract_status_changed
    // when the lookup starts or can't, and contract_resolved when the answer arrives (possibly before this returns).
    void resolve_contract(const QString& broker);
    void set_contract(const market::BrokerContract& c, const QString& broker);  // a Modify ticket: the order's own
    void reset_contract();
    const std::optional<market::BrokerContract>& contract() const { return contract_; }
    const QString& contract_broker() const { return contract_broker_; }
    bool finding() const { return finding_; }
    const QString& contract_message() const { return contract_msg_; }  // why it can't be traded here, or empty
    void clear_contract_message() {
        contract_msg_.clear();
        finding_ = false;
    }
    // The contract's multiplier, else the option's, else 1.
    double multiplier() const;

    // ---- the quote: QuoteService's hold on the instrument and the form's own demand (TicketDemand), while the form shows it
    void watch_quote();
    void release_quote();
    std::optional<market::MarketQuote> quote() const;

    // ---- sending
    enum class Outcome {
        NotReady,   // confirm() refused it: `issues` say why; no dialog was shown
        Cancelled,  // the owner closed the dialog
        Expired,    // the dialog's confirmation ran out
        Abandoned,  // the form closed the dialog (its account or contract changed): `message`
        Refused,    // after the dialog: the form's last check or submit() refused it; `message`
        Sent,       // handed to the router: `order_ref`
    };
    struct SendResult {
        Outcome outcome{Outcome::NotReady};
        QString message;
        QString order_ref;
        QVector<orders::Issue> issues;
        orders::Draft draft;  // what was confirmed (and, if sent, what was sent)
    };
    // The one sequence. `d` is taken as it is now. `ready`, if set, runs on the Confirmation confirm() returned, before the
    // dialog: a non-empty answer refuses the order (NotReady, with that as `message`). `last_check`, if set, runs after the
    // dialog is accepted and immediately before submit(): a non-empty answer refuses it (Refused). The dialog is modal; a
    // form whose state changes under it calls abandon(). Not re-entrant: false while a dialog is open.
    SendResult send(const orders::Draft& d, const QSet<QString>& acks, QWidget* dialog_parent,
                    const std::function<QString(const orders::Confirmation&)>& ready = {},
                    const std::function<QString()>& last_check = {});
    bool sending() const { return dialog_ != nullptr; }
    // Closes the open confirmation dialog: nothing is transmitted, and send() returns Abandoned with `why`.
    void abandon(const QString& why);
    // The first refusal, or the first warning not acknowledged, as "Not ready to send: …".
    static QString not_ready_text(const QVector<orders::Issue>& issues, const QSet<QString>& acks);
    // Runs before the confirmation dialog is shown (tests reach the dialog through it).
    std::function<void(OrderConfirmDialog*)> on_confirm_dialog;

Q_SIGNALS:
    void contract_resolved();
    void contract_status_changed();
    void quote_changed();  // a new snapshot or feed status for the instrument (throttled to 4 a second)

private:
    AppContext& ctx_;
    orders::OrderService* svc_;
    Instrument in_;
    std::optional<market::BrokerContract> contract_;
    QString contract_broker_;
    quint64 resolve_seq_{0};
    bool finding_{false};
    QString contract_msg_;
    hub::Subscription quote_sub_, feed_sub_;
    history::QuoteWatch quote_hold_;
    QPointer<OrderConfirmDialog> dialog_;
    QString abandoned_;
};

}  // namespace swa::ui
