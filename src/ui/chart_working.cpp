// SPDX-License-Identifier: Apache-2.0
#include "ui/chart_working.hpp"

#include <QCheckBox>
#include <QDateTime>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPushButton>
#include <QRegularExpression>
#include <QTimeZone>
#include <QVBoxLayout>

#include <cmath>
#include <map>

#include "market/market.hpp"
#include "store/stores.hpp"
#include "ui/chart_bracket.hpp"
#include "ui/chart_orders.hpp"
#include "ui/order_form.hpp"
#include "ui/order_ticket.hpp"  // completes the form's confirm dialog type

namespace swa::ui {

using market::BracketRole;
using market::OrderState;
using market::OrderType;
using orders::TrackedOrder;

bool drag_confirm(store::UserStore* u) {
    if (!u) return true;
    const QVariant v = u->setting(kChartOrderDragConfirmKey, true);
    // Anything but a clear "off" asks: a damaged value never makes a drag send unasked.
    const QString s = v.toString().trimmed().toLower();
    return !(s == "false" || s == "0" || s == "off" || s == "no");
}

// ---------------------------------------------------------------- a dragged line
double line_price(const market::OrderRequest& r) {
    if (drawn_at_trigger(r)) return r.trigger->price;
    return market::has_stop(r.type) ? r.stop_price : r.limit_price;
}

QString line_symbol(const market::OrderRequest& r) { return drawn_at_trigger(r) ? r.trigger->symbol : r.instrument.symbol(); }

LineMove line_move(const market::OrderRequest& r, double price) {
    LineMove m;
    if (drawn_at_trigger(r)) {
        // B10: the level moves on the trigger grid; the order's own prices stay.
        const double at = market::snap_trigger(price);
        if (!std::isfinite(at) || !(at > 0)) return m;
        m.line = m.trigger = at;
        m.limit = r.limit_price;
        m.stop = r.stop_price;
        return m;
    }
    const auto& ladder = r.contract.ladder;
    const double at = snap_price(price, ladder);
    if (!std::isfinite(at) || !(at > 0)) return m;
    m.line = at;
    switch (r.type) {
        case OrderType::Limit: m.limit = at; break;
        case OrderType::Stop: m.stop = at; break;
        case OrderType::StopLimit:
            m.stop = at;
            // The limit keeps its distance from the stop; it never crosses zero.
            if (std::isfinite(r.limit_price) && std::isfinite(r.stop_price)) {
                const double l = snap_price(r.limit_price + (at - r.stop_price), ladder);
                m.limit = l > 0 ? l : kNaN;
            }
            break;
        case OrderType::Market: m.line = kNaN; break;
    }
    return m;
}

namespace {
QString role_noun(const market::OrderRequest& r) {
    switch (r.bracket_role) {
        case BracketRole::Entry: return "entry";
        case BracketRole::TakeProfit: return "target";
        case BracketRole::StopLoss: return "stop";
        default: break;
    }
    return QString(r.side == market::Side::Buy ? "buy " : "sell ") + (r.type == OrderType::Limit ? "limit" : market::has_stop(r.type) ? "stop" : "order");
}
QString price_text(double v, int decimals) { return QString::number(v, 'f', decimals); }
}  // namespace

QString move_question(const market::OrderRequest& r, const LineMove& m, int decimals) {
    if (r.trigger) {
        market::PriceTrigger t = *r.trigger;
        t.price = m.line;
        return "Move the " + role_noun(r) + " to <b>" + market::trigger_text(t, decimals).toHtmlEscaped() + "</b>?";
    }
    QString q = "Move the " + role_noun(r) + " to <b>" + price_text(m.line, decimals) + "</b>";
    if (r.type == OrderType::StopLimit && std::isfinite(m.limit)) q += " (limit " + price_text(m.limit, decimals) + ")";
    return q + "?";
}

// ---------------------------------------------------------------- the close warning (D6)
namespace {
QString zone_label(const QString& zone) { return zone == "America/New_York" ? QString("ET") : zone; }
}  // namespace

TimeText exchange_time(const market::MarketCalendar* cal, const QString& exchange) {
    return [cal, exchange](Millis t) -> QString {
        if (cal) {
            const auto c = cal->open_calendar(exchange.isEmpty() ? QString("US") : exchange, SessionMode::Regular);
            if (c.valid() && c.zone())
                return QDateTime::fromMSecsSinceEpoch(c.zone()->utc_to_local(t), QTimeZone::UTC).toString("HH:mm") + " " +
                       zone_label(QString::fromStdString(c.zone()->name()));
        }
        return QDateTime::fromMSecsSinceEpoch(t).toString("HH:mm");
    };
}

SessionClose calendar_close(const market::MarketCalendar* cal) {
    return [cal](const Instrument& in, Millis now) -> std::optional<SessionEnd> {
        if (!cal || in.synthetic) return std::nullopt;
        const QString exchange = in.exchange.isEmpty() ? QString("US") : in.exchange;
        const auto c = cal->open_calendar(exchange, SessionMode::Regular);
        if (!c.valid()) return std::nullopt;
        const auto s = c.instance_at(now);
        if (!s) return std::nullopt;
        SessionEnd e;
        e.at = s->end;
        const Millis local = c.zone() ? c.zone()->utc_to_local(s->end) : s->end;
        const QString zone = c.zone() ? QString::fromStdString(c.zone()->name()) : QString("UTC");
        e.text = QDateTime::fromMSecsSinceEpoch(local, QTimeZone::UTC).toString("HH:mm") + " " + zone_label(zone);
        return e;
    };
}

QDate exchange_date(const market::MarketCalendar* cal, const Instrument& in, Millis now) {
    if (cal) {
        const auto c = cal->open_calendar(in.exchange.isEmpty() ? QString("US") : in.exchange, SessionMode::Regular);
        if (c.valid() && c.zone()) return QDateTime::fromMSecsSinceEpoch(c.zone()->utc_to_local(now), QTimeZone::UTC).date();
    }
    return QDateTime::fromMSecsSinceEpoch(now).date();
}

QVector<ExpiringBracket> expiring_brackets(const std::deque<TrackedOrder>& all, Millis now, const SessionClose& close) {
    QVector<ExpiringBracket> out;
    if (!close) return out;
    // Per bracket: the entry's fills over its chain, and one open Day exit.
    struct Seen {
        double entry_filled{0};
        const TrackedOrder* exit{nullptr};
    };
    std::map<QString, Seen> brackets;
    for (const auto& o : all) {
        const auto& r = o.request;
        if (r.bracket_id.isEmpty() || !o.app_owned) continue;
        auto& b = brackets[r.bracket_id];
        if (r.bracket_role == BracketRole::Entry) b.entry_filled += o.filled();
        else if (market::is_exit(r.bracket_role) && order_open(o) && r.tif == market::Tif::Day && !b.exit) b.exit = &o;
    }
    for (const auto& [id, b] : brackets) {
        if (!(b.entry_filled > 1e-9) || !b.exit) continue;
        const auto end = close(b.exit->request.instrument, now);
        if (!end || now >= end->at || now < end->at - Millis(kExitsWarningMinutes) * 60000) continue;
        ExpiringBracket e;
        e.bracket_id = id;
        e.broker = b.exit->broker;
        e.account = b.exit->account;
        const auto& xi = b.exit->request.instrument;
        e.symbol = xi.is_option() ? xi.display_name() : xi.symbol();  // B10: an option bracket's by its contract
        e.close = end->at;
        e.text = QString("%1 exits expire at %2. The position stays open.").arg(e.symbol, end->text);
        out.push_back(e);
    }
    return out;
}

// ---------------------------------------------------------------- a bracket's position
BracketPosition bracket_position(const orders::OrderService& svc, const QString& bracket_id) {
    BracketPosition p;
    for (const auto& ref : svc.bracket_orders(bracket_id)) {
        const auto* o = svc.order(ref);
        if (!o) continue;
        const double f = o->filled();
        if (o->request.bracket_role == BracketRole::Entry) {
            p.side = o->request.side;
            p.option = o->request.instrument.is_option();
            p.symbol = p.option ? o->request.instrument.display_name() : o->request.instrument.symbol();
            if (f > 1e-9) {
                p.entry_filled += f;
                p.entry_cost += f * o->avg_fill();
                for (const auto& [id, x] : o->executions) p.last_fill = std::max(p.last_fill, x.time);
            }
        } else if (market::is_exit(o->request.bracket_role)) {
            p.exits_filled += f;
            if (p.symbol.isEmpty())
                p.symbol = o->request.instrument.is_option() ? o->request.instrument.display_name() : o->request.instrument.symbol();
        }
    }
    return p;
}

// ---------------------------------------------------------------- the prompt
OrderMovePrompt::OrderMovePrompt(QWidget* parent) : QFrame(parent) {
    setObjectName("order_move_prompt");
    setFrameShape(QFrame::StyledPanel);
    setAutoFillBackground(true);
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(10, 6, 8, 6);
    v->setSpacing(4);
    account_ = new QLabel(this);
    account_->setObjectName("order_move_account");
    account_->setTextFormat(Qt::RichText);
    account_->hide();
    v->addWidget(account_);
    auto* row = new QHBoxLayout();
    question_ = new QLabel(this);
    question_->setObjectName("order_move_question");
    question_->setTextFormat(Qt::RichText);
    row->addWidget(question_, 1);
    undo_ = new QPushButton("Undo", this);
    undo_->setObjectName("order_move_undo");
    send_ = new QPushButton("Send modify", this);
    send_->setObjectName("order_move_send");
    for (auto* b : {undo_, send_}) {
        b->setAutoDefault(false);
        b->setDefault(false);
        b->setFocusPolicy(Qt::NoFocus);
        row->addWidget(b);
    }
    send_->setStyleSheet(QString("QPushButton { background: %1; color: white; font-weight: bold; padding: 2px 10px; }"
                                 "QPushButton:disabled { background: palette(mid); color: palette(window); }")
                             .arg(kPaperColour));
    v->addLayout(row);
    issues_ = new QVBoxLayout();
    issues_->setSpacing(2);
    v->addLayout(issues_);
    connect(undo_, &QPushButton::clicked, this, &OrderMovePrompt::undo);
    connect(send_, &QPushButton::clicked, this, [this] {
        if (ready()) Q_EMIT send();
    });
    setFocusPolicy(Qt::StrongFocus);
}

void OrderMovePrompt::set_account(const QString& name, market::PaperFlag paper) {
    const bool live = paper == market::PaperFlag::Live;
    account_->setText(QString("<span style='background:%1;color:white;'>&nbsp;%2&nbsp;</span> %3")
                          .arg(live ? kLiveColour : kPaperColour, live ? "LIVE" : paper == market::PaperFlag::Paper ? "PAPER" : "?",
                               name.toHtmlEscaped()));
    account_->setVisible(!name.isEmpty());
    send_->setStyleSheet(QString("QPushButton { background: %1; color: white; font-weight: bold; padding: 2px 10px; }"
                                 "QPushButton:disabled { background: palette(mid); color: palette(window); }")
                             .arg(live ? kLiveColour : kPaperColour));
    adjustSize();
}

void OrderMovePrompt::set_question(const QString& text) {
    question_->setText(text);
    adjustSize();
}

namespace {
QStringList issue_keys(const QVector<orders::Issue>& issues) {
    QStringList out;
    for (const auto& i : issues)
        if (i.level != orders::Issue::Refusal) out << QString("%1|%2|%3").arg(int(i.level)).arg(i.code, i.text);
    out.sort();
    return out;
}
}  // namespace

bool OrderMovePrompt::shows(const QVector<orders::Issue>& issues) const { return issue_keys(issues) == shown_; }

void OrderMovePrompt::set_issues(const QVector<orders::Issue>& issues) {
    shown_ = issue_keys(issues);
    QSet<QString> warnings;
    for (const auto& i : issues)
        if (i.level == orders::Issue::Warning) warnings.insert(i.code);
    // A box whose warning went away goes; one that stays keeps its tick.
    for (auto it = boxes_.begin(); it != boxes_.end();) {
        if (!warnings.contains(it.key())) {
            it.value()->deleteLater();
            it = boxes_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto* n : notes_) n->deleteLater();
    notes_.clear();
    for (const auto& i : issues) {
        if (i.level == orders::Issue::Warning) {
            if (auto* b = boxes_.value(i.code)) {
                b->setText("I understand: " + i.text);
                continue;
            }
            auto* b = new QCheckBox("I understand: " + i.text, this);
            b->setObjectName("order_move_ack_" + i.code);
            b->setFocusPolicy(Qt::NoFocus);
            connect(b, &QCheckBox::toggled, this, &OrderMovePrompt::update_send);
            boxes_.insert(i.code, b);
            issues_->addWidget(b);
        } else if (i.level == orders::Issue::Notice) {
            auto* n = new QLabel(i.text, this);
            n->setWordWrap(true);
            n->setStyleSheet("color: palette(mid);");
            notes_.push_back(n);
            issues_->addWidget(n);
        }
    }
    update_send();
    adjustSize();
}

QSet<QString> OrderMovePrompt::acks() const {
    QSet<QString> out;
    for (auto it = boxes_.cbegin(); it != boxes_.cend(); ++it)
        if (it.value()->isChecked()) out.insert(it.key());
    return out;
}

bool OrderMovePrompt::ready() const {
    for (auto* b : boxes_)
        if (!b->isChecked()) return false;
    return true;
}

void OrderMovePrompt::update_send() { send_->setEnabled(ready()); }

void OrderMovePrompt::keyPressEvent(QKeyEvent* e) {
    if (e->key() == Qt::Key_Escape) {
        Q_EMIT undo();
        return;
    }
    if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) return;  // never sends
    QFrame::keyPressEvent(e);
}

// ---------------------------------------------------------------- the bracket's card
BracketCard::BracketCard(QWidget* parent) : QFrame(parent) {
    setObjectName("bracket_card");
    setFrameShape(QFrame::StyledPanel);
    setAutoFillBackground(true);
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(10, 8, 10, 8);
    v->setSpacing(4);
    auto* head = new QHBoxLayout();
    title_ = new QLabel(this);
    title_->setObjectName("bracket_card_title");
    badge_ = new QLabel(this);
    badge_->setObjectName("bracket_card_badge");
    close_ = new QPushButton(QString::fromUtf8("×"), this);
    close_->setObjectName("bracket_card_close");
    close_->setFlat(true);
    close_->setFixedWidth(22);
    close_->setFocusPolicy(Qt::NoFocus);
    head->addWidget(title_, 1);
    head->addWidget(badge_);
    head->addWidget(close_);
    v->addLayout(head);
    rows_ = new QLabel(this);
    rows_->setObjectName("bracket_card_rows");
    rows_->setTextFormat(Qt::RichText);
    v->addWidget(rows_);
    note_ = new QLabel(this);
    note_->setObjectName("bracket_card_note");
    note_->setWordWrap(true);
    note_->setStyleSheet("color: #f5a524;");
    v->addWidget(note_);
    auto* buttons = new QHBoxLayout();
    cancel_exits_ = new QPushButton("Cancel exits", this);
    cancel_exits_->setObjectName("bracket_card_cancel_exits");
    flatten_ = new QPushButton("Flatten", this);
    flatten_->setObjectName("bracket_card_flatten");
    flatten_->setStyleSheet(QString("QPushButton:enabled { color: %1; }").arg(kLiveColour));
    for (auto* b : {cancel_exits_, flatten_}) {
        b->setAutoDefault(false);
        b->setFocusPolicy(Qt::NoFocus);
        buttons->addWidget(b);
    }
    v->addLayout(buttons);
    connect(cancel_exits_, &QPushButton::clicked, this, &BracketCard::cancel_exits);
    connect(flatten_, &QPushButton::clicked, this, &BracketCard::flatten);
    connect(close_, &QPushButton::clicked, this, &BracketCard::closed);
    setMinimumWidth(270);
}

namespace {
QString qty_text(double q) { return QString::number(q, 'f', std::abs(q - std::round(q)) < 1e-9 ? 0 : 2); }

// A leg's state as the card says it: held, working, filled, cancelled, …
QString leg_state(const orders::OrderService& svc, const TrackedOrder& o) {
    if (svc.held(o)) return "held";
    return market::order_state_name(o.state).toLower();
}
}  // namespace

bool BracketCard::refresh(const orders::OrderService& svc, int decimals, const QString& moving_ref, double moving_to, const QString& notice,
                          bool flattening) {
    const auto* e = svc.bracket_leg(bracket_id_, BracketRole::Entry);
    const auto* tp = svc.bracket_leg(bracket_id_, BracketRole::TakeProfit);
    const auto* sl = svc.bracket_leg(bracket_id_, BracketRole::StopLoss);
    if (!e) return false;
    const auto pos = bracket_position(svc, bracket_id_);
    const QStringList refs = svc.bracket_orders(bracket_id_);
    const bool any_open = std::any_of(refs.cbegin(), refs.cend(), [&](const QString& ref) {
        const auto* o = svc.order(ref);
        return o && order_open(*o);
    });
    if (!any_open && !(pos.held() > 1e-9) && !flattening) return false;
    title_->setText(QString("<b>%1 · ").arg(pos.option ? "Option bracket" : "Bracket") + pos.symbol.toHtmlEscaped() + "</b>");
    const bool bought = pos.entry_filled > 1e-9;
    const bool entry_open = order_open(*e);
    QString badge = flattening              ? "FLATTENING"
                    : !bought               ? "ENTRY WORKING"
                    : entry_open            ? "PARTLY FILLED"
                    : any_open              ? "ENTRY FILLED"
                                            : "EXITS DONE";
    badge_->setText(badge);
    badge_->setStyleSheet("font-size: 10px; font-weight: bold; padding: 1px 5px; border: 1px solid #f5a524; color: #f5a524;");
    QStringList rows;
    auto row = [&](const QString& k, const QString& v) {
        rows << QString("<tr><td style='color: palette(mid); padding-right: 12px;'>%1</td><td>%2</td></tr>").arg(k, v);
    };
    const bool buy = pos.side == market::Side::Buy;
    if (bought) {
        QString at = qty_text(pos.entry_filled) + " @ " + price_text(pos.average(), decimals);
        if (pos.last_fill > 0)
            at += QString::fromUtf8(" · ") + (time_text ? time_text(pos.last_fill) : QDateTime::fromMSecsSinceEpoch(pos.last_fill).toString("HH:mm"));
        row(buy ? "Bought" : "Sold", at);
    }
    if (entry_open) {
        QString t = price_text(line_price(e->request), decimals) + QString::fromUtf8(" · ") + leg_state(svc, *e);
        if (std::isnan(line_price(e->request))) t = "market · " + leg_state(svc, *e);
        if (bought) t = qty_text(e->remaining()) + " more at " + t;
        row("Entry", t);
    }
    auto exit_row = [&](const QString& k, const TrackedOrder* o) {
        if (!o) return;
        // B10: an option's exit by the level it waits for ("SPY ≥ 585.50") and the order it becomes.
        const auto& tr = o->request.trigger;
        const QString becomes = QString::fromUtf8("→ ") + market::order_type_code(o->request.type) +
                                (market::has_limit(o->request.type) ? " " + price_text(o->request.limit_price, 2) : QString());
        // A condition the app can't name any more (changed in TWS to another contract) is said as such, never as a level.
        QString t = drawn_at_trigger(o->request) ? market::trigger_text(*tr, decimals).toHtmlEscaped() + " " + becomes
                    : tr                         ? "a condition set in TWS " + becomes
                                                 : price_text(line_price(o->request), decimals);
        if (o->order_ref == moving_ref && std::isfinite(moving_to))
            t += QString::fromUtf8(" → ") + price_text(moving_to, decimals) + QString::fromUtf8(" · not sent");
        else
            t += QString::fromUtf8(" · ") + leg_state(svc, *o);
        row(k, t);
    };
    exit_row("Target", tp);
    exit_row("Stop", sl);
    rows_->setText("<table cellspacing='0' cellpadding='0'>" + rows.join("") + "</table>");
    QStringList notes;
    if (const QString f = svc.bracket_flag(bracket_id_); !f.isEmpty()) notes << f;
    if (!notice.isEmpty()) notes << notice;
    note_->setText(notes.join("\n"));
    note_->setVisible(!notes.isEmpty());
    // Cancel exits: once the entry is done (filled, or ended after filling some), while an exit can be cancelled. Not while
    // the entry still works: what it buys later would have no exit (Flatten cancels it too).
    const bool exit_cancellable = (tp && order_open(*tp) && tp->cancellable()) || (sl && order_open(*sl) && sl->cancellable());
    // An Unknown entry, resolved or not, may still fill too (B8).
    const bool entry_may = may_fill(*e);
    cancel_exits_->setEnabled(bought && !entry_may && exit_cancellable && !flattening);
    cancel_exits_->setToolTip(!bought      ? "After the entry fills"
                              : entry_open ? "The entry is still working: what it buys later would have no exit. Flatten cancels the "
                                             "entry too."
                              : entry_may  ? "The entry is Unknown and may still fill: what it buys would have no exit. Check it in "
                                             "the Orders panel first."
                                           : "Cancel both exits. The position stays open with no exit.");
    // Flatten what the bracket holds (D5): its exits (and an entry still working) are cancelled first.
    flatten_->setText("Flatten " + qty_text(pos.held()));
    flatten_->setEnabled(pos.held() > 1e-9 && !flattening);
    flatten_->setToolTip("Cancel the bracket's orders, wait until the broker reports them done, then review an order that closes "
                         "what the bracket holds. Nothing is sold until you place it.");
    adjustSize();
    return true;
}

QString BracketCard::text() const {
    QString t = rows_->text();
    t.replace(QRegularExpression("<[^>]*>"), " ");
    return (title_->text() + " " + badge_->text() + " " + t + " " + note_->text()).simplified().remove("<b>").remove("</b>");
}

}  // namespace swa::ui
