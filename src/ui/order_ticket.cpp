// SPDX-License-Identifier: Apache-2.0
#include "ui/order_ticket.hpp"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPaintEvent>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QStyle>
#include <QStyleOptionSpinBox>
#include <QToolButton>
#include <QtMath>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "base/base.hpp"
#include "market/registry.hpp"
#include "store/setting_keys.hpp"
#include "store/stores.hpp"
#include "ui/chart_bracket.hpp"
#include "ui/option_picker.hpp"
#include "ui/ui_font.hpp"

namespace swa::ui {

using market::OrderType;
using market::Side;
using orders::Issue;

namespace {




QString tif_text(market::Tif t) {
    switch (t) {
    case market::Tif::Day: return "DAY";
    }
    return "?";
}


// `a` towards `b` by `t` (0..1).
QColor mix(const QColor& a, const QColor& b, qreal t) { return mix_colour(a, b, t); }

// The semantic colours, chosen per theme. Everything else in the ticket comes from palette roles.
using Tones = OrderTones;
Tones tones_for(const QPalette& p) { return order_tones(p); }

// A label that elides its text with "…" instead of widening the window (option names, the preview line).
class ElidedLabel : public QLabel {
public:
    using QLabel::QLabel;
    QSize minimumSizeHint() const override { return {0, QLabel::minimumSizeHint().height()}; }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setPen(palette().color(foregroundRole()));
        p.setFont(font());
        const QRect r = contentsRect();
        p.drawText(r, int(alignment()), fontMetrics().elidedText(text(), Qt::ElideRight, r.width()));
    }
};

QFont with_tabular_figures(QFont f) {
    f.setFeature("tnum", 1);
    return f;
}

QFont scaled(const QFont& base, qreal factor, bool bold) {
    QFont f = base;
    if (base.pointSizeF() > 0) f.setPointSizeF(base.pointSizeF() * factor);
    f.setBold(bold);
    return f;
}

}  // namespace

bool trading_available(const AppContext& ctx) { return ctx.orders && ctx.orders->has_router() && ctx.open_ticket; }

QString paper_text(market::PaperFlag p) {
    switch (p) {
    case market::PaperFlag::Paper: return "PAPER";
    case market::PaperFlag::Live: return "LIVE";
    default: return "UNKNOWN";
    }
}

QVector<int> parse_qty_buttons(const QString& text) {
    QVector<int> out;
    for (const auto& part : text.split(QRegularExpression("[,;\\s]+"), Qt::SkipEmptyParts)) {
        bool ok = false;
        const qint64 v = part.toLongLong(&ok);
        if (!ok || v < 1 || v > 10000000) return {};
        out.push_back(int(v));
    }
    return out.size() == 4 ? out : QVector<int>{};
}

QVector<int> qty_buttons_for(AppContext& ctx, bool option) {
    const auto& key = option ? store::keys::trading_qty_buttons_options : store::keys::trading_qty_buttons_shares;
    auto v = parse_qty_buttons(store::get_setting(ctx.user, key));
    return v.isEmpty() ? parse_qty_buttons(key.def) : v;
}

// ================================================================ LadderSpinBox
LadderSpinBox::LadderSpinBox(QWidget* parent) : QDoubleSpinBox(parent) {
    setRange(0, 1e7);
    setDecimals(2);
    setSingleStep(0.01);
    setKeyboardTracking(false);
    connect(lineEdit(), &QLineEdit::textEdited, this, &LadderSpinBox::user_edited);
    // Qt keeps the last value while the box is empty: with every key taken, deleting "9.50" would leave a 9 nobody sees.
    connect(lineEdit(), &QLineEdit::textEdited, this, [this](const QString& t) {
        if (blank_at_minimum_ && keyboardTracking() && t.trimmed().isEmpty()) setValue(minimum());
    });
}

void LadderSpinBox::set_ladder(const market::TickLadder& l) {
    ladder_ = l;
    double smallest = 0.01;
    for (const auto& t : l.tiers)
        if (t.second > 0) smallest = std::min(smallest, t.second);
    const int d = smallest < 0.01 - 1e-12 ? 4 : 2;
    if (decimals() == d) return;
    // setDecimals re-sets the value and rewrites the text. More decimals keep what is being typed: "12" turned into "12.00"
    // under the cursor would make the rest of it another price.
    const bool typing = d > decimals() && lineEdit()->isModified();
    const QString text = lineEdit()->text();
    const int cursor = lineEdit()->cursorPosition();
    setDecimals(d);
    if (!typing) return;
    lineEdit()->setText(text);
    lineEdit()->setCursorPosition(cursor);
    lineEdit()->setModified(true);
}

double LadderSpinBox::shown_value() const {
    QString text = lineEdit()->text();
    int pos = 0;
    return validate(text, pos) == QValidator::Acceptable ? valueFromText(text) : value();
}

void LadderSpinBox::stepBy(int steps) {
    const double from = shown_value();  // read first: what user_edited runs may rewrite the box
    if (blank_at_minimum_ && from <= minimum()) return;
    Q_EMIT user_edited();
    if (ladder_.tiers.isEmpty()) {
        QDoubleSpinBox::stepBy(steps);
        return;
    }
    const double next = ladder_.step(from, steps);
    if (std::isfinite(next) && next >= 0) setValue(next);
}

void LadderSpinBox::set_blank_at_minimum(bool on) {
    if (on == blank_at_minimum_) return;
    blank_at_minimum_ = on;
    setSpecialValueText(specialValueText());  // the box's text again, through textFromValue (setValue only on a change)
}

QString LadderSpinBox::textFromValue(double v) const {
    if (blank_at_minimum_ && v <= minimum()) return {};
    if (ladder_.tiers.isEmpty()) return QDoubleSpinBox::textFromValue(v);
    auto scaled_is_whole = [](double x, int d) {
        const double y = x * std::pow(10.0, d);
        return std::fabs(y - std::round(y)) <= 1e-6;
    };
    int d = 0;
    if (const double inc = ladder_.increment_at(v); inc > 0)
        while (d < decimals() && !scaled_is_whole(inc, d)) ++d;
    d = std::max(d, std::min(2, decimals()));
    while (d < decimals() && !scaled_is_whole(v, d)) ++d;  // a value between ticks still shows in full
    return locale().toString(v, 'f', d);
}

int LadderSpinBox::width_for(const QString& text) const {
    ensurePolished();
    // The line edit scrolls its text once the text, its 2 px margin each side, a pixel for rounding and the cursor's
    // pixel don't fit; the box adds what its style takes around the edit field (measured, not modelled: Fusion's frame
    // round the field is wider than the frame it reserves).
    const int edit = qCeil(QFontMetricsF(font()).horizontalAdvance(text)) + 2 * 2 + 1 + style()->pixelMetric(QStyle::PM_TextCursorWidth, nullptr, this);
    QStyleOptionSpinBox opt;
    initStyleOption(&opt);
    opt.rect = QRect(0, 0, edit + 200, std::max(height(), sizeHint().height()));
    const int field = style()->subControlRect(QStyle::CC_SpinBox, &opt, QStyle::SC_SpinBoxEditField, this).width();
    return edit + (opt.rect.width() - field);
}

QAbstractSpinBox::StepEnabled LadderSpinBox::stepEnabled() const {
    const double from = shown_value();
    if (blank_at_minimum_ && from <= minimum()) return StepNone;
    StepEnabled e = StepUpEnabled;
    if (from > minimum()) e |= StepDownEnabled;
    return e;
}

namespace {
class WheelGuard : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject* o, QEvent* e) override {
        if (e->type() == QEvent::Wheel)
            if (auto* w = qobject_cast<QWidget*>(o); w && !w->hasFocus()) {
                e->ignore();
                return true;
            }
        return QObject::eventFilter(o, e);
    }
};
}  // namespace

void wheel_only_with_focus(QWidget* w) {
    if (w->focusPolicy() == Qt::WheelFocus) w->setFocusPolicy(Qt::StrongFocus);  // else the wheel gives it the focus first
    w->installEventFilter(new WheelGuard(w));
}

// ================================================================ FitLabel
void FitLabel::set_fit_fonts(const QFont& largest, const QFont& smallest) {
    max_font_ = largest;
    min_font_ = smallest;
    QLabel::setFont(largest);
    updateGeometry();
    update();
}

QFont FitLabel::fitted_font(int width) const {
    QFont f = max_font_;
    const qreal hi = max_font_.pointSizeF(), lo = min_font_.pointSizeF();
    const QString t = text();
    if (hi <= 0 || lo <= 0 || lo >= hi || t.isEmpty()) return f;
    for (qreal pt = hi; pt > lo; pt -= 0.5) {
        f.setPointSizeF(pt);
        if (QFontMetrics(f).horizontalAdvance(t) <= width) return f;
    }
    f.setPointSizeF(lo);  // the floor: past this the name wraps instead of shrinking
    return f;
}

int FitLabel::line_count(int width) const {
    const QFontMetrics fm(fitted_font(width));
    const QRect r = fm.boundingRect(QRect(0, 0, std::max(1, width), 100000), Qt::TextWordWrap, text());
    return std::max(1, int(std::lround(double(r.height()) / fm.lineSpacing())));
}

int FitLabel::heightForWidth(int w) const {
    const QFontMetrics fm(fitted_font(w));
    return fm.boundingRect(QRect(0, 0, std::max(1, w), 100000), Qt::TextWordWrap, text()).height() + 2;
}

QSize FitLabel::sizeHint() const {
    const QFontMetrics fm(max_font_);
    return {fm.horizontalAdvance(text()) + 2, fm.height() + 2};
}

QSize FitLabel::minimumSizeHint() const {
    const QFontMetrics fm(min_font_);
    int widest = 0;
    for (const auto& w : text().split(' ', Qt::SkipEmptyParts)) widest = std::max(widest, fm.horizontalAdvance(w));
    return {widest + 2, fm.height() + 2};
}

void FitLabel::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setPen(palette().color(foregroundRole()));
    p.setFont(fitted_font(width()));
    p.drawText(rect(), Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop, text());
}

// ================================================================ confirmation
namespace {

// A confirmation's text scrolls between the account strip and the countdown with the buttons, both always in view: what
// is about to be sent is never cut, whatever the font or the screen. Returns the widget the text goes in.
QWidget* confirm_body(QDialog* d, QVBoxLayout* v) {
    auto* area = new QScrollArea(d);
    area->setObjectName("confirm_scroll");
    area->setFrameShape(QFrame::NoFrame);
    area->setWidgetResizable(true);
    area->setFocusPolicy(Qt::NoFocus);  // the focus starts on Back or Cancel, as it would with no scroll area
    auto* body = new QWidget;
    area->setWidget(body);
    v->addWidget(area, 1);
    return body;
}

QWidget* confirm_footer(QDialog* d, QVBoxLayout* v) {
    auto* foot = new QWidget(d);
    foot->setObjectName("confirm_footer");
    v->addWidget(foot);
    return foot;
}

// A label kept on one line, which makes the dialog as wide as it needs, until that is wider than the screen.
constexpr const char* kWrapsLast = "wraps_last";

// Sizes the dialog to its text: `base` wide with the system's font, wider for a larger one or a long line, never larger than
// the screen (the text then wraps, and scrolls). A fixed minimum width alone cut the lines that didn't fit in it.
void fit_confirmation(QDialog* d, int base) {
    auto* area = d->findChild<QScrollArea*>("confirm_scroll");
    auto* foot = d->findChild<QWidget*>("confirm_footer");
    auto* banner = d->findChild<QLabel*>("confirm_banner");
    if (!area || !foot || !banner) return;
    QWidget* body = area->widget();
    const auto labels = d->findChildren<QLabel*>();
    for (auto* w : d->findChildren<QWidget*>()) w->ensurePolished();  // a style sheet's bold is part of the width
    const QScreen* screen = d->parentWidget() ? d->parentWidget()->screen() : d->screen();
    const QSize avail = screen ? screen->availableGeometry().size() : QSize(1280, 720);
    const QSize room(avail.width() - 16, avail.height() - 48);  // the window's frame and title bar
    const double sys = system_ui_font().pointSizeF(), pt = d->font().pointSizeF();
    if (sys > 0 && pt > sys) base = qCeil(base * pt / sys);
    auto needs = [&] {
        for (QWidget* w : {body, foot}) {  // the rows' layouts too: activate() reaches the nested ones
            w->layout()->invalidate();
            w->layout()->activate();
        }
        return std::max({banner->minimumSizeHint().width(), body->minimumSizeHint().width(), foot->minimumSizeHint().width()});
    };
    int need = needs();
    if (need > room.width()) {
        for (auto* l : labels)
            if (l->property(kWrapsLast).toBool()) l->setWordWrap(true);
        need = needs();
    }
    auto tall = [](QWidget* w, int width) { return w->hasHeightForWidth() ? w->heightForWidth(width) : w->sizeHint().height(); };
    int w = std::min(std::max(base, need), room.width());
    int around = tall(banner, w) + tall(foot, w), text = tall(body, w);
    int inner = w;  // the text's own width
    if (around + text > room.height()) {  // it scrolls: room for the bar beside the text
        const int bar = area->verticalScrollBar()->sizeHint().width();
        w = std::min(w + bar, room.width());
        inner = w - bar;
        around = tall(banner, w) + tall(foot, w);
    }
    // Never squeezed: as wide as its longest line and as tall as it wraps there, whatever the scroll area is given.
    const int body_need = body->layout()->totalMinimumSize().width();
    inner = std::max(inner, body_need);
    text = tall(body, inner);
    body->setMinimumSize(std::min(body_need, inner), text);
    area->setMinimumHeight(std::min(text, std::max(d->fontMetrics().height() * 3, room.height() - around)));
    d->setMinimumWidth(w);
    d->resize(w, std::min(around + text, room.height()));
}

}  // namespace

OrderConfirmDialog::OrderConfirmDialog(const orders::Confirmation& c, const ConfirmDetails& details, std::function<Millis()> now,
                                       QWidget* parent)
    : QDialog(parent), c_(c), now_(now ? std::move(now) : std::function<Millis()>(now_ms)) {
    const bool amend = c.draft.kind == market::OrderOp::Amend;
    setWindowTitle(amend ? "Confirm the modification" : "Confirm the order");
    setModal(true);
    const auto& r = c.draft.request;
    const bool sell = r.side == Side::Sell;
    const auto tones = tones_for(palette());
    const QColor side_colour = sell ? tones.sell : tones.buy;
    const QColor win = palette().color(QPalette::Window), text = palette().color(QPalette::WindowText);
    const QColor muted = mix(win, text, 0.62), border = mix(win, text, 0.18);
    const bool live = c.paper == market::PaperFlag::Live;
    const bool paper = c.paper == market::PaperFlag::Paper;

    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    // LIVE/PAPER first, then the account (masked) and the broker it is at: the owner sees exactly where the order goes.
    const QString at = details.broker_name.isEmpty() ? r.broker : details.broker_name;
    auto* banner = new QLabel(QString("%1 ACCOUNT  %2 · %3").arg(paper_text(c.paper), base::mask_account(c.account), at), this);
    banner->setObjectName("confirm_banner");
    banner->setAlignment(Qt::AlignCenter);
    const QColor strip = live ? QColor(kLiveColour) : paper ? QColor(kPaperColour) : mix(win, text, 0.4);
    banner->setStyleSheet(QString("background: %1; color: white; font-weight: bold; padding: 10px 16px;").arg(strip.name()));
    banner->setProperty(kWrapsLast, true);
    v->addWidget(banner);

    auto* body = confirm_body(this, v);
    auto* bv = new QVBoxLayout(body);
    bv->setContentsMargins(20, 16, 20, 10);
    bv->setSpacing(10);
    auto* head = new QLabel(QString("<b style='color:%1'>%2</b> <b>%3 %4</b>")
                                .arg(side_colour.name(), sell ? "SELL" : "BUY", fmt::quantity(r.quantity, fmt::kShareDecimals),
                                     r.instrument.display_name().toHtmlEscaped()),
                            body);
    head->setObjectName("confirm_summary");
    head->setFont(scaled(font(), 1.7, false));
    head->setTextFormat(Qt::RichText);
    head->setWordWrap(true);
    bv->addWidget(head);
    auto* rows = new QGridLayout();
    rows->setHorizontalSpacing(16);
    rows->setVerticalSpacing(6);
    int row = 0;
    auto add_row = [&](const QString& key, const QString& value) {
        if (value.isEmpty()) return;
        auto* k = new QLabel(key, body);
        k->setStyleSheet(QString("color: %1;").arg(muted.name()));
        auto* val = new QLabel(value, body);
        val->setWordWrap(true);
        val->setTextInteractionFlags(Qt::TextSelectableByMouse);
        rows->addWidget(k, row, 0, Qt::AlignTop);
        rows->addWidget(val, row, 1);
        ++row;
    };
    // Every type by its own name and prices, so a confirmation never shows a stop as a limit or market order.
    QString what;
    switch (r.type) {
    case OrderType::Limit: what = "Limit " + fmt::price(r.limit_price); break;
    case OrderType::Market: what = "Market"; break;
    case OrderType::Stop: what = "Stop " + fmt::price(r.stop_price); break;
    case OrderType::StopLimit: what = "Stop " + fmt::price(r.stop_price) + ", limit " + fmt::price(r.limit_price); break;
    }
    add_row("Order", QString("%1 · %2").arg(what, tif_text(r.tif)));
    // B10: an order that waits for another contract's price says so, at the level that is sent (the broker's, when it moved
    // one), with what it watches and when: an option exit modified from the Orders panel keeps its condition.
    if (r.trigger)
        add_row("When", QString("%1 · %2%3")
                            .arg(market::trigger_text(*r.trigger), market::trigger_method_name(r.trigger->method),
                                 r.trigger->regular_hours_only ? QString(" · regular hours only") : QString(" · outside regular hours too")));
    add_row("Est. notional", details.notional);
    add_row("Quote now", details.quote_now);
    rows->setColumnStretch(1, 1);
    bv->addLayout(rows);
    for (const auto& caution : details.cautions) {
        auto* l = new QLabel("⚠ " + caution, body);
        l->setObjectName("confirm_caution");
        l->setWordWrap(true);
        l->setStyleSheet(QString("color: %1; font-weight: bold;").arg(QColor(tones.warn).name()));
        bv->addWidget(l);
    }
    if (amend) {
        auto* note = new QLabel(r.type == OrderType::StopLimit ? "Modifies the working order: the new total quantity and prices."
                                                           : "Modifies the working order: the new total quantity and price.", body);
        note->setWordWrap(true);
        note->setStyleSheet(QString("color: %1;").arg(muted.name()));
        bv->addWidget(note);
    }
    auto* foot = confirm_footer(this, v);
    auto* fv = new QVBoxLayout(foot);
    fv->setContentsMargins(20, 0, 20, 16);
    fv->setSpacing(10);
    countdown_ = new QLabel(foot);
    countdown_->setObjectName("confirm_countdown");
    countdown_->setWordWrap(true);
    countdown_->setStyleSheet(QString("color: %1;").arg(muted.name()));
    fv->addWidget(countdown_);
    auto* row_buttons = new QHBoxLayout();
    row_buttons->setSpacing(10);
    auto* cancel = new QPushButton("Cancel", foot);
    cancel->setStyleSheet(QString("QPushButton { background: transparent; border: 1px solid %1; border-radius: 6px; padding: 8px 20px; }"
                                  "QPushButton:hover { border-color: %2; }")
                              .arg(border.name(), muted.name()));
    place_ = new QPushButton(amend ? "Modify order" : "Place order", foot);
    place_->setObjectName("confirm_place");
    place_->setStyleSheet(action_button_style(side_colour, palette()));
    place_->setAutoDefault(false);
    cancel->setDefault(true);  // Enter never places an order
    row_buttons->addStretch(1);
    row_buttons->addWidget(cancel);
    row_buttons->addWidget(place_);
    fv->addLayout(row_buttons);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(place_, &QPushButton::clicked, this, [this] {
        if (!expired()) accept();
    });
    timer_.setInterval(250);
    connect(&timer_, &QTimer::timeout, this, &OrderConfirmDialog::tick);
    timer_.start();
    tick();
    fit_confirmation(this, 400);
}

bool OrderConfirmDialog::expired() const { return now_() > c_.expires_at; }

void OrderConfirmDialog::tick() {
    const qint64 left = (c_.expires_at - now_() + 999) / 1000;
    if (expired()) {
        countdown_->setText("This confirmation expired. Nothing was transmitted: check the ticket and submit again.");
        place_->setEnabled(false);
        timer_.stop();
        fit_confirmation(this, 400);  // the text is longer
        return;
    }
    countdown_->setText(QString("Expires in %1 s").arg(left));
}

// ================================================================ bracket confirmation (B6)
BracketConfirmDialog::BracketConfirmDialog(const orders::BracketConfirmation& c, const BracketConfirmDetails& details,
                                           std::function<Millis()> now, QWidget* parent)
    : QDialog(parent), c_(c), now_(now ? std::move(now) : std::function<Millis()>(now_ms)) {
    setWindowTitle("Confirm the bracket order");
    setModal(true);
    const auto& e = c.legs[0];
    const auto tones = tones_for(palette());
    const QColor win = palette().color(QPalette::Window), text = palette().color(QPalette::WindowText);
    const QColor muted = mix(win, text, 0.62), border = mix(win, text, 0.18);
    const bool live = c.paper == market::PaperFlag::Live;
    const bool paper = c.paper == market::PaperFlag::Paper;
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    const QString at = details.broker_name.isEmpty() ? e.broker : details.broker_name;
    auto* banner = new QLabel(QString("%1 ACCOUNT  %2 · %3").arg(paper_text(c.paper), base::mask_account(c.account), at), this);
    banner->setObjectName("confirm_banner");
    banner->setAlignment(Qt::AlignCenter);
    const QColor strip = live ? QColor(kLiveColour) : paper ? QColor(kPaperColour) : mix(win, text, 0.4);
    banner->setStyleSheet(QString("background: %1; color: white; font-weight: bold; padding: 10px 16px;").arg(strip.name()));
    banner->setProperty(kWrapsLast, true);
    v->addWidget(banner);
    auto* body = confirm_body(this, v);
    auto* bv = new QVBoxLayout(body);
    bv->setContentsMargins(20, 16, 20, 10);
    bv->setSpacing(10);
    // B10: an option bracket's exits wait for the underlying's price (each carries its trigger). QB2: a premium bracket's
    // exits are on the option's own price, with no trigger.
    const auto& trig = c.legs[1].trigger;
    const bool any_option = e.instrument.is_option();
    const bool option = any_option && trig.has_value();
    const bool premium = any_option && !trig.has_value();
    auto* head = new QLabel(QString("<b>Place %1 on %2</b>").arg(any_option ? "an option bracket" : "a bracket order", e.instrument.display_name().toHtmlEscaped()),
                            body);
    head->setObjectName("confirm_summary");
    head->setFont(scaled(font(), 1.4, false));
    head->setTextFormat(Qt::RichText);
    head->setProperty(kWrapsLast, true);
    bv->addWidget(head);
    // One row per leg, every type by its own name and prices.
    auto* grid = new QGridLayout();
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(6);
    const QStringList heads{"#", "Leg", "Side", "Qty", "Type and price", "TIF", "When"};
    for (int k = 0; k < heads.size(); ++k) {
        auto* h = new QLabel(heads[k], body);
        h->setStyleSheet(QString("color: %1;").arg(muted.name()));
        grid->addWidget(h, 0, k);
    }
    auto what = [](const market::OrderRequest& r) {
        switch (r.type) {
            case OrderType::Limit: return "Limit " + fmt::price(r.limit_price);
            case OrderType::Market: return QString("Market");
            case OrderType::Stop: return "Stop " + fmt::price(r.stop_price);
            case OrderType::StopLimit: return "Stop " + fmt::price(r.stop_price) + ", limit " + fmt::price(r.limit_price);
        }
        return QString();
    };
    const char* names[3] = {"Entry", "Take profit", "Stop loss"};
    const char* when[3] = {"Sent first", "Waits for 1 · OCO with 3", "Waits for 1 · OCO with 2"};
    for (int i = 0; i < 3; ++i) {
        const auto& r = c.legs[i];
        const bool sell = r.side == Side::Sell;
        // An exit with a trigger: "When SPY ≥ 585.50 · after 1 · OCO with 3".
        const QString w = r.trigger ? QString::fromUtf8("When %1 · after 1 · OCO with %2").arg(market::trigger_text(*r.trigger), i == 1 ? "3" : "2")
                                    : QString(when[i]);
        const QStringList cells{QString::number(i + 1), names[i], sell ? "SELL" : "BUY", fmt::quantity(r.quantity, fmt::kShareDecimals), what(r),
                                tif_text(r.tif), w};
        rows_ << cells.join(" | ");
        for (int k = 0; k < cells.size(); ++k) {
            auto* l = new QLabel(cells[k], body);
            l->setObjectName(QString("bracket_leg_%1_%2").arg(i).arg(k));
            if (k == 6) l->setProperty(kWrapsLast, true);
            if (k == 2) l->setStyleSheet(QString("color: %1; font-weight: bold;").arg((sell ? tones.sell : tones.buy).name()));
            grid->addWidget(l, i + 1, k);
        }
    }
    grid->setColumnStretch(int(heads.size()) - 1, 1);  // spare room goes to When, the longest column
    bv->addLayout(grid);
    const QString how_text =
        option ? QString("Orders 2 and 3 go to %1 with order 1 and stay inactive until it fills. Then each waits at %1 for %2's %3%4 to "
                         "reach its level, and becomes a %5 order on the option. When one of them fills, %1 cancels the other. They work "
                         "with this app closed.")
                     .arg(at, trig->symbol, market::trigger_method_name(trig->method),
                          trig->regular_hours_only ? QString(" (regular hours only)") : QString(" (outside regular hours too)"),
                          c.legs[1].type == OrderType::Limit ? "limit" : "market")
        : premium
            ? QString("Orders 2 and 3 go to %1 with order 1 and stay inactive until it fills. Then the take profit waits at %1 to sell "
                      "the option at its limit, and the stop loss to sell it once the option's price falls to its stop. When one of "
                      "them fills, %1 cancels the other. They work with this app closed.")
                  .arg(at)
            : QString("Orders 2 and 3 go to the broker with order 1 and stay inactive until it fills. When one of them fills, the "
                      "broker cancels the other. After a partial fill of 1, orders 2 and 3 follow the broker.");
    auto* how = new QLabel(how_text, body);
    how->setObjectName("bracket_confirm_how");
    how->setWordWrap(true);
    how->setStyleSheet(QString("color: %1;").arg(muted.name()));
    bv->addWidget(how);
    auto* rows = new QGridLayout();
    rows->setHorizontalSpacing(16);
    rows->setVerticalSpacing(6);
    int row = 0;
    auto add_row = [&](const QString& key, const QString& value) {
        if (value.isEmpty()) return;
        auto* k = new QLabel(key, body);
        k->setStyleSheet(QString("color: %1;").arg(muted.name()));
        auto* val = new QLabel(value, body);
        val->setProperty(kWrapsLast, true);
        val->setTextInteractionFlags(Qt::TextSelectableByMouse);
        rows->addWidget(k, row, 0, Qt::AlignTop);
        rows->addWidget(val, row, 1);
        ++row;
    };
    if (option)
        add_row("Exits watch", QString("%1 %2 · %3").arg(trig->symbol, market::trigger_method_name(trig->method),
                                                          trig->regular_hours_only ? "regular hours only" : "outside regular hours too"));
    add_row("Cost at entry", details.cost);
    // An option's stop can fill below its price, or not at all (a gap, a stop-limit): the figure is what it loses if it fills
    // there, not a limit on the loss.
    add_row(any_option ? "Loss if filled at stop" : "Max loss at stop", details.max_loss);
    add_row("Gain at target", details.gain);
    add_row("Quote now", details.quote_now);
    rows->setColumnStretch(1, 1);
    bv->addLayout(rows);
    QStringList cautions = details.cautions;
    if (any_option) {
        // T6: the exits are Day orders, and a 0DTE option ends with them. The session's own close, an early close included.
        const QString at_close = details.session_close.isEmpty() ? QString() : QString(" (%1)").arg(details.session_close);
        cautions << (details.expires_today
                         ? QString("The option expires today: it and its exits end at the close%1. A position still open then is "
                                   "exercised or expires.").arg(at_close)
                         : details.session_close.isEmpty()
                             // Outside a session (before the open, after the close) the orders work in the next one.
                             ? QString("The three are Day orders: the exits end at the close of the session they work in, and a "
                                       "filled position then stays open with no exit.")
                             : QString("The three are Day orders: the exits end at today's close%1, and a filled position then "
                                       "stays open with no exit.").arg(at_close));
    }
    for (const auto& caution : cautions) {
        auto* l = new QLabel("⚠ " + caution, body);
        l->setObjectName("confirm_caution");
        l->setWordWrap(true);
        l->setStyleSheet(QString("color: %1; font-weight: bold;").arg(QColor(tones.warn).name()));
        bv->addWidget(l);
    }
    auto* foot = confirm_footer(this, v);
    auto* fv = new QVBoxLayout(foot);
    fv->setContentsMargins(20, 0, 20, 16);
    fv->setSpacing(10);
    countdown_ = new QLabel(foot);
    countdown_->setObjectName("confirm_countdown");
    countdown_->setWordWrap(true);
    countdown_->setStyleSheet(QString("color: %1;").arg(muted.name()));
    fv->addWidget(countdown_);
    auto* row_buttons = new QHBoxLayout();
    row_buttons->setSpacing(10);
    auto* back = new QPushButton("Back", foot);
    back->setStyleSheet(QString("QPushButton { background: transparent; border: 1px solid %1; border-radius: 6px; padding: 8px 20px; }"
                                "QPushButton:hover { border-color: %2; }")
                            .arg(border.name(), muted.name()));
    place_ = new QPushButton("Place 3 orders", foot);
    place_->setObjectName("confirm_place");
    place_->setStyleSheet(action_button_style(e.side == Side::Sell ? tones.sell : tones.buy, palette()));
    place_->setAutoDefault(false);
    back->setDefault(true);  // Enter never places an order
    row_buttons->addStretch(1);
    row_buttons->addWidget(back);
    row_buttons->addWidget(place_);
    fv->addLayout(row_buttons);
    connect(back, &QPushButton::clicked, this, &QDialog::reject);
    connect(place_, &QPushButton::clicked, this, [this] {
        if (!expired()) accept();
    });
    timer_.setInterval(250);
    connect(&timer_, &QTimer::timeout, this, &BracketConfirmDialog::tick);
    timer_.start();
    tick();
    fit_confirmation(this, 560);
}

bool BracketConfirmDialog::expired() const { return now_() > c_.expires_at; }

void BracketConfirmDialog::tick() {
    if (expired()) {
        countdown_->setText("This confirmation expired. Nothing was transmitted: review the bracket again.");
        place_->setEnabled(false);
        timer_.stop();
        fit_confirmation(this, 560);  // the text is longer
        return;
    }
    countdown_->setText(QString("Expires in %1 s").arg((c_.expires_at - now_() + 999) / 1000));
}

// ================================================================ ticket
OrderTicket::OrderTicket(AppContext& ctx, QWidget* parent)
    : QWidget(parent, Qt::Tool), ctx_(ctx), svc_(ctx.orders), core_(new OrderFormCore(ctx, this)) {
    setObjectName("order-ticket");
    setWindowTitle("Order ticket");
    setAttribute(Qt::WA_DeleteOnClose, false);
    build_ui();
    apply_style();
    border_ = palette().color(QPalette::Mid);
    resize(460, sizeHint().height());

    connect(account_, &QComboBox::currentIndexChanged, this, [this] {
        if (!loading_) account_changed();
    });
    connect(buy_, &QPushButton::toggled, this, [this] {  // fires once whenever the side changes (both buttons are exclusive)
        if (loading_) return;
        follow_price();  // the mid rounds towards the order's passive side
        follow_stop();   // a stop-limit's limit is on the other side of its stop
        field_changed();
    });
    connect(qty_, &QDoubleSpinBox::valueChanged, this, [this] {
        update_enabled_arrows();
        if (!loading_) field_changed();
    });
    connect(type_, &QComboBox::currentIndexChanged, this, [this] {
        if (loading_) return;  // what is loading shows the fields when the type is final
        type_changed();
        follow_price();
        field_changed();
    });
    connect(tif_, &QComboBox::currentIndexChanged, this, [this] {
        if (!loading_) field_changed();
    });
    connect(limit_, &QDoubleSpinBox::valueChanged, this, [this] {
        update_enabled_arrows();
        if (loading_) return;
        if (following_) {
            clear_preview();  // the price moved; what the last send said stays
            return;           // the caller revalidates
        }
        limit_by_hand();
        field_changed();
    });
    connect(limit_, &LadderSpinBox::user_edited, this, [this] {
        update_enabled_arrows();  // a typed price can be stepped before it is taken
        limit_by_hand();
    });
    connect(stop_, &QDoubleSpinBox::valueChanged, this, [this] {
        update_enabled_arrows();
        if (loading_ || following_) return;
        follow_stop();
        field_changed();
    });
    connect(bid_btn_, &QPushButton::clicked, this, [this] { toggle_follow(0); });
    connect(mid_btn_, &QPushButton::clicked, this, [this] { toggle_follow(1); });
    connect(ask_btn_, &QPushButton::clicked, this, [this] { toggle_follow(2); });
    connect(position_, &QPushButton::clicked, this, [this] {
        if (const double n = position_quantity(); n > 0) qty_->setValue(n);  // only sets the quantity, as the buttons do
    });
    connect(qty_up_, &QToolButton::clicked, this, [this] { qty_->stepBy(1); });
    connect(qty_down_, &QToolButton::clicked, this, [this] { qty_->stepBy(-1); });
    connect(limit_up_, &QToolButton::clicked, this, [this] {
        if (limit_->can_step(1)) limit_->stepBy(1);
    });
    connect(limit_down_, &QToolButton::clicked, this, [this] {
        if (limit_->can_step(-1)) limit_->stepBy(-1);
    });
    connect(stop_up_, &QToolButton::clicked, this, [this] {
        if (stop_->can_step(1)) stop_->stepBy(1);
    });
    connect(stop_down_, &QToolButton::clicked, this, [this] {
        if (stop_->can_step(-1)) stop_->stepBy(-1);
    });
    connect(picker_, &OptionPicker::contract_changed, this, &OrderTicket::contract_picked);
    connect(picker_, &OptionPicker::status_changed, this, [this] { update_status(); });
    connect(preview_btn_, &QPushButton::clicked, this, &OrderTicket::on_preview);
    connect(submit_, &QPushButton::clicked, this, &OrderTicket::on_submit);
    connect(status_, &QLabel::linkActivated, this, [this](const QString& page) {
        // Opening Settings runs a modal loop: do it after this signal has returned, never from inside it, so the status
        // line can be rebuilt (by the timer or a quote) while Settings is open.
        QTimer::singleShot(0, this, [this, page] {
            if (ctx_.open_settings) ctx_.open_settings(page);
        });
    });
    if (svc_) {
        connect(svc_, &orders::OrderService::accounts_changed, this, [this] {
            if (!isVisible()) return;
            if (!target_ref_.isEmpty()) {  // modifying: the order's account, whatever the list shows
                rebuild_accounts(selected_broker(), selected_account(), true);
                apply_capabilities();
                revalidate();
                return;
            }
            const QString before = account_->currentData().toString();
            rebuild_accounts(selected_broker(), selected_account(), true);
            // Never leave the selection quietly on another account: a lost account clears it (see rebuild_accounts).
            if (account_->currentData().toString() != before) account_changed();
            else revalidate();
        });
        connect(svc_, &orders::OrderService::orders_changed, this, [this] {
            if (!isVisible()) return;
            follow_order();
            revalidate();
        });
        connect(svc_, &orders::OrderService::dispatch_failed, this, [this](const QString& ref, const QString& msg) {
            if (ref == last_ref_) set_transient(msg, Kind::Err);
        });
        // The broker's own answer comes after "Order sent": a rejection is said here, not only in the Orders panel.
        connect(svc_, &orders::OrderService::order_changed, this, [this](const QString& ref) {
            if (ref == last_ref_) follow_sent();
        });
    }
    connect(core_, &OrderFormCore::contract_status_changed, this, [this] { update_status(); });
    connect(core_, &OrderFormCore::contract_resolved, this, [this] {
        following_ = true;  // a change of decimals is not the owner's edit
        limit_->set_ladder(core_->contract()->ladder);
        stop_->set_ladder(core_->contract()->ladder);
        following_ = false;
        fill_first_price();
        follow_price();  // the mid rounds to this ladder
        follow_stop();   // and the ticks past the stop are this ladder's
        revalidate();
        update_status();  // also while hidden or loading: revalidate returns early then
    });
    connect(core_, &OrderFormCore::quote_changed, this, [this] {
        refresh_quote();
        fill_first_price();
        follow_price();
        revalidate();
    });
    age_timer_.setInterval(1000);
    connect(&age_timer_, &QTimer::timeout, this, [this] {
        refresh_quote();
        fill_first_price();
        follow_price();
        revalidate();  // quotes age; the confirmation-free checks follow
    });
}

OrderTicket::~OrderTicket() {
    // The children are deleted after this body, when the members are gone. A spin box still holding typed text commits
    // it as it loses focus then, and its valueChanged would run field_changed on a half-destroyed ticket: cut every
    // child's connection to the ticket first.
    age_timer_.stop();
    for (QObject* child : findChildren<QObject*>()) QObject::disconnect(child, nullptr, this, nullptr);
}

void OrderTicket::build_ui() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 16, 16, 14);  // the 2 px window border is painted inside this margin
    root->setSpacing(10);
    auto card = [this](const char* name = "card") {
        auto* f = new QFrame(this);
        f->setObjectName(name);
        return f;
    };

    // ---- header card: symbol, badge, account and source on the left; the last price on the right
    auto* head = card();
    auto* hl = new QHBoxLayout(head);
    hl->setContentsMargins(14, 12, 14, 12);
    auto* left = new QVBoxLayout();
    left->setSpacing(6);
    auto* top = new QHBoxLayout();
    contract_lbl_ = new FitLabel(head);
    contract_lbl_->setObjectName("ticket_contract");
    contract_lbl_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);  // its text; shrinks, then wraps, never "…"
    badge_ = new QLabel(head);
    badge_->setObjectName("ticket_badge");
    badge_->setAlignment(Qt::AlignCenter);
    top->addWidget(contract_lbl_, 0);
    top->addWidget(badge_, 0);
    top->addStretch(1);
    left->addLayout(top);
    auto* acct = new QHBoxLayout();
    account_ = new QComboBox(head);
    account_->setPlaceholderText("Choose an account");  // shown when the chosen account disappeared
    account_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    quote_ = new QLabel(head);
    quote_->setObjectName("ticket_quote");
    acct->addWidget(account_, 0);
    acct->addWidget(quote_, 1);
    left->addLayout(acct);
    hl->addLayout(left, 1);
    auto* right = new QVBoxLayout();
    right->setSpacing(0);
    price_ = new QLabel("—", head);
    price_->setObjectName("ticket_price");
    price_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    age_ = new QLabel("Last", head);
    age_->setObjectName("ticket_age");
    age_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    right->addStretch(1);
    right->addWidget(price_);
    right->addWidget(age_);
    right->addStretch(1);
    hl->addLayout(right, 0);
    root->addWidget(head);

    // ---- the option's expiry, call or put, and strike (a new option order)
    picker_ = new OptionPicker(ctx_, this);
    picker_->hide();
    root->addWidget(picker_);

    // ---- quote card: BID | MID | ASK
    auto* qc = card();
    auto* ql = new QHBoxLayout(qc);
    ql->setContentsMargins(8, 10, 8, 10);
    auto column = [&](const char* caption, QLabel*& value) {
        auto* c = new QVBoxLayout();
        c->setSpacing(2);
        auto* cap = new QLabel(caption, qc);
        cap->setObjectName("cap");
        cap->setAlignment(Qt::AlignCenter);
        value = new QLabel("—", qc);
        value->setObjectName("quote_value");
        value->setAlignment(Qt::AlignCenter);
        c->addWidget(cap);
        c->addWidget(value);
        ql->addLayout(c, 1);
    };
    auto divider = [&] {
        auto* d = new QFrame(qc);
        d->setObjectName("divider");
        d->setFrameShape(QFrame::VLine);
        ql->addWidget(d);
    };
    column("BID", bid_val_);
    divider();
    column("MID", mid_val_);
    divider();
    column("ASK", ask_val_);
    root->addWidget(qc);

    // ---- side row: segmented Buy/Sell and the position pill
    auto* sr = new QHBoxLayout();
    sr->setSpacing(10);
    auto* seg = card("segment");
    auto* sl = new QHBoxLayout(seg);
    sl->setContentsMargins(4, 4, 4, 4);
    sl->setSpacing(4);
    buy_ = new QPushButton("BUY", seg);
    buy_->setObjectName("side_buy");
    sell_ = new QPushButton("SELL", seg);
    sell_->setObjectName("side_sell");
    for (auto* b : {buy_, sell_}) {
        b->setCheckable(true);
        b->setAutoDefault(false);
        b->setCursor(Qt::PointingHandCursor);
        sl->addWidget(b, 1);
    }
    auto* group = new QButtonGroup(this);
    group->setExclusive(true);
    group->addButton(buy_);
    group->addButton(sell_);
    buy_->setChecked(true);
    position_ = new QPushButton(this);
    position_->setObjectName("pill");
    position_->setAutoDefault(false);
    position_->setEnabled(false);
    sr->addWidget(seg, 1);
    sr->addWidget(position_, 0);
    root->addLayout(sr);

    // ---- two-column grid
    auto* grid = new QGridLayout();
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(4);
    auto caption = [this](const QString& t) {
        auto* l = new QLabel(t, this);
        l->setObjectName("cap");
        return l;
    };
    type_ = new QComboBox(this);
    tif_ = new QComboBox(this);
    grid->addWidget(caption("Order Type"), 0, 0);
    grid->addWidget(caption("Time in Force"), 0, 1);
    grid->addWidget(type_, 1, 0);
    grid->addWidget(tif_, 1, 1);

    // A framed numeric field: a frameless spin box and its own up/down arrows (which call stepBy).
    auto arrows = [](QWidget* frame, QToolButton*& up, QToolButton*& down) {
        auto* col = new QVBoxLayout();
        col->setSpacing(0);
        col->setContentsMargins(0, 0, 0, 0);
        up = new QToolButton(frame);
        down = new QToolButton(frame);
        up->setArrowType(Qt::UpArrow);
        down->setArrowType(Qt::DownArrow);
        for (auto* b : {up, down}) {
            b->setObjectName("arrow");
            b->setAutoRepeat(true);
            b->setFocusPolicy(Qt::NoFocus);
            b->setFixedSize(20, 13);
            col->addWidget(b);
        }
        return col;
    };
    qty_caption_ = caption("Quantity");
    auto* qf = card("field");
    auto* qfl = new QHBoxLayout(qf);
    qfl->setContentsMargins(6, 3, 6, 3);
    qfl->setSpacing(4);
    qty_ = new QDoubleSpinBox(qf);
    qty_->setDecimals(0);
    qty_->setRange(0, 1e7);
    qty_->setValue(1);
    // Taken as typed, like the prices below: a Modify ticket's action button is off until something changes, and a button
    // that is off can't take the focus that would commit the text. An emptied box is 0, not the last digit it held.
    qty_->setKeyboardTracking(true);
    if (auto* edit = qty_->findChild<QLineEdit*>()) {
        connect(edit, &QLineEdit::textEdited, this, [this, edit](const QString& t) {
            if (!t.trimmed().isEmpty()) return;
            qty_->setValue(0);
            edit->selectAll();  // the next digit replaces the 0
        });
    }
    qty_->setButtonSymbols(QAbstractSpinBox::NoButtons);
    qty_->setFrame(false);
    qfl->addWidget(qty_, 1);
    qfl->addLayout(arrows(qf, qty_up_, qty_down_));
    auto* qcol = new QVBoxLayout();
    qcol->setSpacing(4);
    qcol->addWidget(qty_caption_);
    qcol->addWidget(qf);
    qcol->addSpacing(2);
    auto* qrow = new QHBoxLayout();
    qrow->setSpacing(6);
    for (int i = 0; i < 4; ++i) {
        auto* b = new QPushButton(QString::number(i + 1), this);
        b->setObjectName("qty");
        b->setAutoDefault(false);
        b->setCursor(Qt::PointingHandCursor);
        qty_buttons_.push_back(b);
        qrow->addWidget(b, 1);
        connect(b, &QPushButton::clicked, this, [this, b] {
            bool ok = false;
            const int n = b->text().toInt(&ok);
            if (ok) qty_->setValue(n);  // only sets the quantity; validation still refuses what is over the limits
        });
    }
    qcol->addLayout(qrow);
    grid->addLayout(qcol, 2, 0, Qt::AlignTop);

    limit_ = new LadderSpinBox(this);
    limit_->setKeyboardTracking(true);  // taken as typed, as the quantity is
    limit_->set_blank_at_minimum(true);  // no price shows nothing, so an emptied box holds no price
    limit_->setButtonSymbols(QAbstractSpinBox::NoButtons);
    limit_->setFrame(false);
    bid_btn_ = new QPushButton("Bid", this);
    bid_btn_->setObjectName("px_bid");
    mid_btn_ = new QPushButton("Mid", this);
    mid_btn_->setObjectName("px_mid");
    ask_btn_ = new QPushButton("Ask", this);
    ask_btn_->setObjectName("px_ask");
    limit_frame_ = card("field");
    auto* lfl = new QHBoxLayout(limit_frame_);
    lfl->setContentsMargins(6, 3, 6, 3);
    lfl->setSpacing(4);
    lfl->addWidget(limit_, 1);
    limit_->setParent(limit_frame_);
    for (auto* b : {bid_btn_, mid_btn_, ask_btn_}) {
        b->setParent(limit_frame_);
        b->setCheckable(true);
        b->setAutoDefault(false);
        b->setCursor(Qt::PointingHandCursor);
        b->setToolTip("On: the limit price follows this price. Changing the price yourself turns it off.");
        lfl->addWidget(b);
    }
    lfl->addLayout(arrows(limit_frame_, limit_up_, limit_down_));
    stop_frame_ = card("field");
    auto* stl = new QHBoxLayout(stop_frame_);
    stl->setContentsMargins(6, 3, 6, 3);
    stl->setSpacing(4);
    stop_ = new LadderSpinBox(stop_frame_);
    stop_->setButtonSymbols(QAbstractSpinBox::NoButtons);
    stop_->setFrame(false);
    stop_->set_blank_at_minimum(true);  // the owner always chooses the trigger: no price is suggested
    stop_->setKeyboardTracking(true);  // taken as typed, as the quantity is
    stop_->setToolTip("The order waits at the broker until the market touches this price.");
    stl->addWidget(stop_, 1);
    stl->addLayout(arrows(stop_frame_, stop_up_, stop_down_));
    stop_caption_ = caption("Stop Price");
    auto* pcol = new QVBoxLayout();
    pcol->setSpacing(4);
    pcol->addWidget(stop_caption_);
    pcol->addWidget(stop_frame_);
    pcol->addWidget(caption("Limit Price"));
    pcol->addWidget(limit_frame_);
    stop_caption_->hide();
    stop_frame_->hide();
    grid->addLayout(pcol, 2, 1, Qt::AlignTop);
    grid->setColumnStretch(0, 1);
    grid->setColumnStretch(1, 1);
    root->addLayout(grid);

    // ---- notional card: the estimate and the limit, then the preview's line (blank until Preview), constant height
    auto* nc = card();
    auto* nl = new QVBoxLayout(nc);
    nl->setContentsMargins(14, 10, 14, 10);
    nl->setSpacing(4);
    auto* n1 = new QHBoxLayout();
    notional_ = new QLabel("Est. Notional: —", nc);
    notional_->setObjectName("ticket_notional");
    max_notional_lbl_ = new QLabel(nc);
    max_notional_lbl_->setObjectName("cap");
    n1->addWidget(notional_);
    n1->addStretch(1);
    n1->addWidget(max_notional_lbl_);
    nl->addLayout(n1);
    preview_ = new ElidedLabel(nc);
    preview_->setObjectName("ticket_preview");
    nl->addWidget(preview_);
    root->addWidget(nc);

    // ---- the one status line
    status_frame_ = card("status_frame");
    auto* sfl = new QHBoxLayout(status_frame_);
    sfl->setContentsMargins(12, 8, 12, 8);
    status_ = new QLabel(status_frame_);
    status_->setObjectName("ticket_status");
    status_->setWordWrap(true);
    status_->setTextFormat(Qt::RichText);
    sfl->addWidget(status_, 1);
    ack_layout_ = new QHBoxLayout();
    ack_layout_->setSpacing(8);
    sfl->addLayout(ack_layout_);
    root->addWidget(status_frame_);

    // ---- buttons
    auto* buttons = new QHBoxLayout();
    buttons->setSpacing(10);
    preview_btn_ = new QPushButton("Preview", this);
    preview_btn_->setObjectName("btn_preview");
    preview_btn_->setAutoDefault(false);
    submit_ = new QPushButton("Buy…", this);
    submit_->setObjectName("btn_submit");
    submit_->setAutoDefault(false);
    auto* close = new QPushButton("Close", this);
    close->setAutoDefault(false);
    buttons->addWidget(preview_btn_);
    buttons->addStretch(1);
    buttons->addWidget(close);
    buttons->addWidget(submit_, 1);
    root->addLayout(buttons);
    root->addStretch(1);
    connect(close, &QPushButton::clicked, this, &QWidget::close);
    setTabOrder(account_, buy_);
}

// No rule may match the quantity, stop and limit spin boxes: with NoButtons, a styled border or padding shrinks their text
// box to 1 px on Qt 6.11, hiding the value. setFrame(false) already leaves them bare inside their framed field.
// The stylesheet comes from the palette's roles (cards from Base, borders and muted text mixed from Window and
// WindowText) plus the few semantic colours, so it follows a theme change; fonts follow the widget font.
void OrderTicket::apply_style() {
    if (styling_ || !submit_) return;  // re-entered, or still being built
    styling_ = true;
    const QPalette pal = palette();
    const auto t = tones_for(pal);
    const QColor win = pal.color(QPalette::Window), text = pal.color(QPalette::WindowText);
    const QColor card = pal.color(QPalette::Base), btn = pal.color(QPalette::Button);
    const QColor border = mix(win, text, 0.18), muted = mix(win, text, 0.62);
    const QColor dis_bg = mix(win, text, 0.10), dis_fg = mix(win, text, 0.42);
    const QColor buy_dim = mix(t.buy, win, 0.45), sell_dim = mix(t.sell, win, 0.45);
    const QString css =
        QString(R"(
QFrame#card, QFrame#segment, QFrame#field, QFrame#status_frame { background: %1; border: 1px solid %2; border-radius: 8px; }
QFrame#field { border-radius: 6px; }
QFrame#divider { background: %2; border: none; max-width: 1px; min-width: 1px; }
QLabel { background: transparent; border: none; }
QLabel#cap { color: %3; }
QLabel#ticket_badge { color: white; font-weight: bold; border-radius: 9px; padding: 1px 10px; }
QComboBox { background: %1; border: 1px solid %2; border-radius: 6px; padding: 5px 8px; }
QComboBox:disabled { color: %5; }
QFrame#field:disabled { background: %4; }
QToolButton#arrow { background: transparent; border: none; padding: 0; }
QToolButton#arrow:hover { background: %2; border-radius: 3px; }
QPushButton { background: %6; border: 1px solid %2; border-radius: 6px; padding: 7px 18px; }
QPushButton:hover { border-color: %3; }
QPushButton:disabled { background: %4; color: %5; }
QPushButton#qty { background: %6; border: 1px solid %2; padding: 5px 0; }
QPushButton#qty:hover { background: %2; }
QPushButton#pill { background: %1; border: 1px solid %3; border-radius: 8px; padding: 4px 10px; }
QPushButton#pill:hover { background: %2; }
QPushButton#pill:disabled { background: %1; border-color: %2; color: %3; }
QPushButton#px_bid, QPushButton#px_mid, QPushButton#px_ask { background: transparent; border-radius: 5px; padding: 1px 8px; font-weight: 600; }
QPushButton#px_bid { color: %7; border: 1px solid %7; }
QPushButton#px_mid { color: %8; border: 1px solid %8; }
QPushButton#px_ask { color: %9; border: 1px solid %9; }
QPushButton#px_bid:checked { background: %7; color: white; }
QPushButton#px_mid:checked { background: %8; color: white; }
QPushButton#px_ask:checked { background: %9; color: white; }
QPushButton#px_bid:disabled, QPushButton#px_mid:disabled, QPushButton#px_ask:disabled { background: %4; color: %5; border-color: %4; }
QPushButton#side_buy, QPushButton#side_sell { background: transparent; border: none; border-radius: 6px; color: %3; font-weight: bold; padding: 9px 0; }
QPushButton#side_buy:checked { background: %7; color: white; }
QPushButton#side_sell:checked { background: %10; color: white; }
QPushButton#side_buy:checked:disabled { background: %11; color: %12; }
QPushButton#side_sell:checked:disabled { background: %13; color: %12; }
QPushButton#btn_preview { background: transparent; border: 1px solid %3; }
QPushButton#btn_preview:disabled { border-color: %4; }
)")
            .arg(card.name(), border.name(), muted.name(), dis_bg.name(), dis_fg.name(), btn.name())
            .arg(t.buy.name(), QColor(kPaperColour).name(), t.orange.name(), t.sell.name(), buy_dim.name())
            .arg(mix(QColor(Qt::white), win, 0.25).name(), sell_dim.name());
    if (css != applied_style_) {
        applied_style_ = css;
        setStyleSheet(css);
    }
    const QFont base = font();
    static_cast<FitLabel*>(contract_lbl_)->set_fit_fonts(scaled(base, 1.5, true), scaled(base, 1.0, true));
    price_->setFont(with_tabular_figures(scaled(base, 2.0, true)));
    for (auto* l : {bid_val_, mid_val_, ask_val_}) l->setFont(with_tabular_figures(scaled(base, 1.25, true)));
    for (auto* w : {static_cast<QWidget*>(limit_), static_cast<QWidget*>(stop_), static_cast<QWidget*>(qty_),
                    static_cast<QWidget*>(notional_)})
        w->setFont(with_tabular_figures(base));
    for (auto* b : {bid_btn_, mid_btn_, ask_btn_}) b->setFont(scaled(base, 0.92, true));
    // A disabled box sits flat in its greyed field (a palette, not a stylesheet rule: see above).
    for (auto* w : {static_cast<QWidget*>(limit_), static_cast<QWidget*>(stop_), static_cast<QWidget*>(qty_)}) {
        QPalette bp = w->palette();
        bp.setColor(QPalette::Disabled, QPalette::Base, dis_bg);
        w->setPalette(bp);
    }
    max_notional_lbl_->setFont(with_tabular_figures(base));
    // The pill must fit its longest wording on two lines.
    position_->setMinimumWidth(QFontMetrics(base).horizontalAdvance("(closes and reverses)") + 30);
    preview_->setFixedHeight(QFontMetrics(base).height() + 2);  // one line, always: the card never changes height
    status_frame_->setMinimumHeight(QFontMetrics(base).height() + 18);
    QPalette lp = status_->palette();
    lp.setColor(QPalette::Link, t.warn);
    status_->setPalette(lp);
    styling_ = false;
    update_status();
    update_submit();
    refresh_badge();
    refresh_quote();
}

void OrderTicket::changeEvent(QEvent* e) {
    QWidget::changeEvent(e);
    switch (e->type()) {
    case QEvent::PaletteChange:
    case QEvent::ApplicationPaletteChange:
    case QEvent::FontChange:
    case QEvent::ApplicationFontChange:
        apply_style();
        break;
    case QEvent::ActivationChange:
        // Back from Settings (saved quantity buttons) or any other window: the buttons follow the stored values.
        if (isActiveWindow()) refresh_qty_buttons();
        break;
    default: break;
    }
}

void OrderTicket::paintEvent(QPaintEvent* e) {
    QWidget::paintEvent(e);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, false);
    p.setPen(QPen(border_, 2));
    p.setBrush(Qt::NoBrush);
    p.drawRect(rect().adjusted(1, 1, -1, -1));  // 2 px inside the client area; logical pixels, so Retina-safe
}

QString OrderTicket::selected_broker() const {
    if (!target_ref_.isEmpty() && svc_)
        if (const auto* o = svc_->order(target_ref_)) return o->broker;
    return account_->currentData().toString().section('/', 0, 0);
}
QString OrderTicket::selected_account() const {
    if (!target_ref_.isEmpty() && svc_)
        if (const auto* o = svc_->order(target_ref_)) return o->account;
    return account_->currentData().toString().section('/', 1);
}
bool OrderTicket::have_account() const { return !selected_account().isEmpty() && (!target_ref_.isEmpty() || account_->currentIndex() >= 0); }
market::IOrderRouter* OrderTicket::router() const { return svc_ ? svc_->router(selected_broker()) : nullptr; }

// `keep_choice` is the rebuild of an open ticket after the accounts changed; false is a (re)open. A reopen picks the
// requested account; if none was requested, the first enabled one; if one was requested and isn't listed, none. A rebuild that no longer lists the account the ticket had selected
// (it left the login, the broker reconnected) must not move the draft to another broker or from paper to live: it
// clears the selection and the owner chooses again. Once cleared it stays cleared until an explicit choice.
void OrderTicket::rebuild_accounts(const QString& broker, const QString& account, bool keep_choice) {
    const bool was = loading_;
    loading_ = true;
    account_->clear();
    const auto list = list_accounts(ctx_, broker, account, keep_choice, account_lost_, !target_ref_.isEmpty());
    for (const auto& it : list.items) {
        account_->addItem(it.text, it.key);
        if (!it.tooltip.isEmpty()) account_->setItemData(account_->count() - 1, it.tooltip, Qt::ToolTipRole);
    }
    if (list.lost) acks_.clear();  // acknowledgements were for the old account
    account_lost_ = list.lost;
    account_->setCurrentIndex(list.pick);
    loading_ = was;
}

Side OrderTicket::side() const { return sell_->isChecked() ? Side::Sell : Side::Buy; }

void OrderTicket::set_side(Side s) { (s == Side::Sell ? sell_ : buy_)->setChecked(true); }

void OrderTicket::open(const TicketRequest& r) {
    if (!svc_) return;
    const bool pick = r.pick != TicketRequest::Pick::None;
    if (pick && !OptionPicker::available(ctx_)) return;
    loading_ = true;
    target_ref_.clear();
    release_follow();
    first_price_ = false;
    picker_->stop();
    // A contract still to be picked: no instrument, so nothing can be sent, least of all the stock's shares.
    core_->release_quote();
    core_->set_instrument(pick ? Instrument{} : r.instrument);
    show_picker(pick || (in().is_option() && OptionPicker::available(ctx_)));
    acks_.clear();
    last_ref_.clear();
    clear_preview();
    transient_.clear();
    transient_kind_ = Kind::None;
    core_->clear_contract_message();
    for (auto* w : {static_cast<QWidget*>(account_), static_cast<QWidget*>(buy_), static_cast<QWidget*>(sell_),
                    static_cast<QWidget*>(type_), static_cast<QWidget*>(tif_)})
        w->setEnabled(true);
    setWindowTitle("Order ticket");
    qty_caption_->setText("Quantity");
    contract_lbl_->setText(in().display_name());
    contract_lbl_->setToolTip(in().display_name());
    rebuild_accounts(r.broker, r.account, false);
    set_side(r.side == TicketRequest::Side::Sell ? Side::Sell : Side::Buy);
    qty_->setValue(r.quantity > 0 ? r.quantity : 1);
    core_->reset_contract();
    // A stop is for one order: the next ticket starts as a limit order with no stop.
    if (market::has_stop(OrderType(type_->currentData().toInt()))) type_->setCurrentIndex(type_->findData(int(OrderType::Limit)));
    apply_capabilities();
    limit_is_stops_ = limit_follows_stop_ = false;
    show_type_fields();
    stop_->set_ladder({});
    stop_->setValue(0);
    limit_->set_ladder({});
    limit_->setValue(!pick && std::isfinite(r.price) && r.price > 0 ? r.price : 0);
    submit_->setText(side() == Side::Sell ? "Sell…" : "Buy…");
    refresh_qty_buttons();
    loading_ = false;
    update_submit();
    watch_quote();
    refresh_quote();
    refresh_position();
    if (pick) {
        picker_->choose(r.instrument, r.pick == TicketRequest::Pick::Call, r.price);  // may have its contract at once
        if (picker_->choosing()) contract_picked();
    } else {
        if (!picker_->isHidden()) picker_->show_contract(in());
        resolve_contract();
        if (limit_->value() <= 0) set_price(side() == Side::Sell ? 0 : 2);
    }
    // The notional row's texts before the first show: revalidate() runs only once the ticket is visible, and texts that
    // arrive after the window was sized widen it a moment after it opens (a jump of 15 px on Windows' fonts).
    refresh_notional();
    show();
    raise();
    activateWindow();
    revalidate();
}

void OrderTicket::open_amend(const QString& order_ref) {
    if (!svc_) return;
    const auto* o = svc_->order(order_ref);
    if (!o) return;
    if (!ticket_modifies(*o)) return;
    loading_ = true;
    target_ref_ = order_ref;
    release_follow();
    first_price_ = false;
    picker_->stop();
    show_picker(false);  // a working order's contract doesn't change
    core_->set_instrument(o->request.instrument);
    acks_.clear();
    last_ref_.clear();
    clear_preview();
    transient_.clear();
    transient_kind_ = Kind::None;
    core_->clear_contract_message();
    setWindowTitle("Modify order");
    contract_lbl_->setText(in().display_name());
    contract_lbl_->setToolTip(in().display_name());
    rebuild_accounts(o->broker, o->account, false);
    set_side(o->request.side == Side::Sell ? Side::Sell : Side::Buy);
    core_->set_contract(o->request.contract, o->broker);
    apply_capabilities();
    type_->setCurrentIndex(std::max(0, type_->findData(int(o->request.type))));
    // The order's own prices: changing one never moves the other.
    limit_is_stops_ = limit_follows_stop_ = false;
    show_type_fields();
    limit_->set_ladder(o->request.contract.ladder);
    limit_->setValue(std::isfinite(o->request.limit_price) ? o->request.limit_price : 0);
    stop_->set_ladder(o->request.contract.ladder);
    stop_->setValue(std::isfinite(o->request.stop_price) ? o->request.stop_price : 0);
    qty_->setValue(o->request.quantity);
    seen_qty_ = qty_->value();
    seen_limit_ = limit_->value();
    seen_stop_ = stop_->value();
    const double filled = o->filled();
    qty_caption_->setText(filled > 0 ? QString("New total quantity (%1 already filled)").arg(fmt::quantity(filled, fmt::kShareDecimals))
                                     : QString("New total quantity"));
    for (auto* w : {static_cast<QWidget*>(account_), static_cast<QWidget*>(buy_), static_cast<QWidget*>(sell_),
                    static_cast<QWidget*>(type_), static_cast<QWidget*>(tif_)})
        w->setEnabled(false);
    preview_btn_->hide();
    submit_->setText("Modify…");
    refresh_qty_buttons();
    loading_ = false;
    update_submit();
    watch_quote();
    refresh_quote();
    refresh_position();
    refresh_notional();  // before the first show, as in open()
    show();
    raise();
    activateWindow();
    revalidate();
}

void OrderTicket::account_changed() {
    if (account_->currentIndex() >= 0) account_lost_ = false;  // an explicit choice
    acks_.clear();  // acknowledgements were for the old account
    transient_.clear();
    transient_kind_ = Kind::None;
    clear_preview();
    apply_capabilities();
    if (selected_broker() != core_->contract_broker()) {
        core_->reset_contract();
        resolve_contract();
    }
    refresh_position();
    revalidate();
}

void OrderTicket::clear_preview() {
    ++preview_seq_;
    preview_->clear();
    preview_->setToolTip({});
}

// A field the owner changed: what the last send said is old news from here on (the contract message stays: it is about
// the instrument, not the order).
void OrderTicket::field_changed() {
    clear_preview();  // a preview is for the draft it was asked for
    if (!transient_.isEmpty()) {
        transient_.clear();
        transient_kind_ = Kind::None;
    }
    update_submit();
    refresh_position();
    revalidate();
}

void OrderTicket::apply_capabilities() {
    const bool was = loading_;
    loading_ = true;
    const auto* r = router();
    const auto caps = r ? r->capabilities() : market::BrokerCapabilities{};
    const bool modify = !target_ref_.isEmpty();
    // Without a router (the account left the login) a new order's type stays, so a stop never turns into a limit order
    // meanwhile. A modification always lists its order's own type.
    if (r || modify) {
        const int type_was = modify || type_->currentData().isValid() ? int(type()) : int(OrderType::Limit);
        type_->clear();
        const std::pair<OrderType, const char*> names[] = {
            {OrderType::Limit, "Limit"}, {OrderType::Market, "Market"}, {OrderType::Stop, "Stop"}, {OrderType::StopLimit, "Stop limit"}};
        for (const auto& [t, name] : names)
            if (caps.order_types.contains(t) || (modify && int(t) == type_was)) type_->addItem(name, int(t));
        type_->setCurrentIndex(std::max(0, type_->findData(type_was)));
    }
    tif_->clear();
    if (caps.tifs.contains(market::Tif::Day)) tif_->addItem("DAY", int(market::Tif::Day));
    // setDecimals always re-sets the value, which throws away text being typed: only when it changes (a broker's status
    // republishes often, and a Modify ticket re-applies the capabilities on each).
    const int qty_decimals = caps.fractional_shares && !in().is_option() && !picker_->choosing() ? 4 : 0;
    if (qty_->decimals() != qty_decimals) qty_->setDecimals(qty_decimals);
    preview_btn_->setVisible(caps.preview && target_ref_.isEmpty());
    loading_ = was;
    type_changed();  // the type chosen may not be one of this broker's
}

void OrderTicket::resolve_contract() {
    if (picker_->choosing()) return;  // there is no contract to look up yet
    core_->resolve_contract(selected_broker());
}

void OrderTicket::grow_with(const std::function<void()>& change) {
    const int height_was = height(), hint_was = sizeHint().height();
    change();
    layout()->activate();
    resize(width(), height_was + sizeHint().height() - hint_was);
}

void OrderTicket::show_picker(bool on) {
    if (on == !picker_->isHidden()) return;
    grow_with([&] { picker_->setVisible(on); });
}

void OrderTicket::contract_picked() {
    if (!target_ref_.isEmpty()) return;
    const bool was = loading_;
    loading_ = true;
    core_->release_quote();
    core_->reset_contract();
    core_->clear_contract_message();
    core_->set_instrument(picker_->contract());
    acks_.clear();  // acknowledgements were for the old contract
    last_ref_.clear();
    clear_preview();
    transient_.clear();
    transient_kind_ = Kind::None;
    const QString name = picker_->choosing() ? picker_->title() : in().display_name();
    contract_lbl_->setText(name);
    contract_lbl_->setToolTip(name);
    // Its prices were the old contract's. The side, the size, the type and a followed Bid, Mid or Ask stay.
    limit_->set_ladder({});
    limit_->setValue(0);
    stop_->set_ladder({});
    stop_->setValue(0);
    own_limit_ = 0;
    limit_follows_stop_ = limit_is_stops_;
    first_price_ = true;
    const auto kept = picker_->choosing() ? std::nullopt : core_->quote();
    picked_quote_ = !kept ? 0 : side() == Side::Sell ? kept->bid_time : kept->ask_time;
    apply_capabilities();
    refresh_qty_buttons();
    loading_ = was;
    if (!picker_->choosing()) {
        if (isVisible()) watch_quote();  // else once it is shown
        resolve_contract();
    }
    refresh_quote();
    refresh_position();
    fill_first_price();
    follow_price();
    update_enabled_arrows();
    refresh_notional();
    revalidate();
    update_status();  // also while hidden or loading: revalidate returns early then
}

void OrderTicket::fill_first_price() {
    if (!first_price_ || loading_ || limit_is_stops_ || picker_->choosing()) return;
    if (bid_btn_->isChecked() || mid_btn_->isChecked() || ask_btn_->isChecked()) return;  // follow_price sets it
    const Follow which = side() == Side::Sell ? Follow::Bid : Follow::Ask;
    following_ = true;
    set_price(int(which));
    following_ = false;
    // An old quote, kept from an earlier look at the contract, is replaced by the first one to come; then the price stays.
    const auto q = core_->quote();
    if (!q || !(limit_->value() > 0)) return;
    const bool came = (which == Follow::Bid ? q->bid_time : q->ask_time) > picked_quote_;
    if (came || follow_problem(q, which, now_ms(), svc_->freshness_ms()).isEmpty()) first_price_ = false;
}

void OrderTicket::watch_quote() {
    core_->watch_quote();
    if (ctx_.hub && in().id) age_timer_.start();
}

void OrderTicket::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    core_->release_quote();  // a closed ticket holds no demand
    age_timer_.stop();
}

void OrderTicket::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    refresh_qty_buttons();
    // Shown again with an instrument chosen: the subscriptions and the price hold were let go on hide.
    if (in().id) {
        watch_quote();
        refresh_quote();
    }
}

void OrderTicket::refresh_quote() {
    const auto q = svc_ && !picker_->choosing() ? svc_->quote(in()) : std::nullopt;
    if (!q) {
        quote_->setText("No quote yet");
        for (auto* l : {bid_val_, mid_val_, ask_val_, price_}) l->setText("—");
        age_->setText("Last");
        for (auto* w : {price_, age_}) w->setToolTip({});
        return;
    }
    const Millis now = now_ms();
    const double mid = std::isfinite(q->bid) && std::isfinite(q->ask) ? (q->bid + q->ask) / 2 : kNaN;
    bid_val_->setText(fmt::price(q->bid));
    mid_val_->setText(fmt::price(mid));
    ask_val_->setText(fmt::price(q->ask));
    price_->setText(fmt::price(q->last));
    const QString age = q->last_time > 0 ? fmt::age(now - q->last_time) : QString();
    age_->setText(age.isEmpty() ? QString("Last") : "Last · " + age);
    QString tail = q->provider;
    if (!q->stream) tail += tail.isEmpty() ? "snapshot" : " · snapshot";
    if (q->delayed) tail += tail.isEmpty() ? "DELAYED" : " · DELAYED";
    quote_->setText(tail);
    // An older quote than the display freshness is marked, not hidden. The quote is as old as its newest side or trade;
    // a live bid/ask stream with only an old last trade is a live quote, and the tooltip says the trade is old.
    const Millis fresh_ms = svc_ ? svc_->freshness_ms() : 15000;
    const Millis newest = std::max({q->bid_time, q->ask_time, q->last_time});
    const bool stale = newest > 0 && now - newest > fresh_ms;
    const bool last_old = !stale && std::isfinite(q->last) && q->last_time > 0 && now - q->last_time > fresh_ms;
    QString tip;
    if (stale) tip = QString("Quote is %1 old%2, not live").arg(fmt::age(now - newest), q->stream ? QString() : QString(" (snapshot)"));
    else if (last_old) tip = QString("Last trade was %1 ago").arg(age);
    price_->setToolTip(tip);
    age_->setToolTip(tip);
    const auto t = tones_for(palette());
    const QString css = stale ? QString("color: %1;").arg(t.warn.name()) : QString();
    if (age_->styleSheet() != css) age_->setStyleSheet(css);
}

double OrderTicket::position_quantity() const {
    // Not in a Modify ticket: its quantity is the order's new total, not a quantity to close.
    if (!svc_ || !have_account() || !target_ref_.isEmpty() || picker_->choosing()) return 0;
    const auto pos = svc_->position(selected_broker(), selected_account(), in().code);
    if (!pos) return 0;
    // Rounded down to what the box takes: a fraction must never fill in more than is held.
    const double scale = std::pow(10.0, qty_->decimals());
    return std::floor(std::fabs(*pos) * scale + 1e-6) / scale;
}

void OrderTicket::refresh_position() {
    const double fill = position_quantity();
    position_->setEnabled(fill > 0);
    position_->setCursor(fill > 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
    position_->setToolTip(fill > 0 ? "Set Quantity to " + fmt::quantity(fill, fmt::kShareDecimals) : QString());
    if (!svc_ || !have_account() || picker_->choosing()) {
        position_->setText({});
        return;
    }
    const auto pos = svc_->position(selected_broker(), selected_account(), in().code);
    if (!pos) {
        position_->setText(svc_->positions_complete(selected_broker()) ? "Pos: 0\n(opens)" : "Position loading…");
        return;
    }
    const double p = *pos;
    const bool buy = side() == Side::Buy;
    QString what;
    if (std::fabs(p) < 1e-9) what = "opens";
    else if ((p > 0) == buy) what = "adds";
    else what = qty_->value() > std::fabs(p) + 1e-9 ? "closes and reverses" : "closes";
    position_->setText(QString("Pos: %1\n(%2)").arg(fmt::quantity(std::fabs(p) < 1e-9 ? 0 : p, fmt::kShareDecimals), what));
}

void OrderTicket::refresh_notional() {
    const OrderType t = type();
    double price = kNaN;
    if (market::has_limit(t)) {
        if (limit_->value() > 0) price = limit_->value();
    } else if (t == OrderType::Stop) {  // valued at its stop, as the order service values it
        if (stop_->value() > 0) price = stop_->value();
    } else if (svc_) {
        price = svc_->estimate_price(in(), side()).value_or(kNaN);
    }
    const double mult = core_->multiplier();
    const double notional = std::isfinite(price) ? qty_->value() * price * mult : kNaN;
    notional_->setText("Est. Notional: " + (std::isfinite(notional) ? fmt::money(notional) : QString("—")));
    max_notional_lbl_->setText(svc_ ? "Max Allowed: " + fmt::money(svc_->limits().max_notional, {}, 0) : QString());
}

void OrderTicket::reload_settings() { refresh_qty_buttons(); }

void OrderTicket::refresh_qty_buttons() {
    const auto values = qty_buttons_for(ctx_, in().is_option() || picker_->choosing());
    for (int i = 0; i < qty_buttons_.size() && i < values.size(); ++i) qty_buttons_[i]->setText(QString::number(values[i]));
}

void OrderTicket::refresh_badge() {
    const bool have = have_account() && svc_;
    const auto paper = have ? svc_->paper_of(selected_broker(), selected_account()) : market::PaperFlag::Unknown;
    const QPalette pal = palette();
    const QColor win = pal.color(QPalette::Window), text = pal.color(QPalette::WindowText);
    QColor c = mix(win, text, 0.4);
    if (paper == market::PaperFlag::Paper) c = kPaperColour;
    else if (paper == market::PaperFlag::Live) c = kLiveColour;
    badge_->setVisible(have);
    badge_->setText(paper_text(paper));
    const QString css = QString("background: %1;").arg(c.name());
    if (badge_->styleSheet() != css) badge_->setStyleSheet(css);
    const QColor neutral = mix(win, text, 0.3);
    const QColor nb = have && paper != market::PaperFlag::Unknown ? c : neutral;
    if (nb != border_) {
        border_ = nb;
        update();
    }
}

OrderType OrderTicket::type() const {
    if (!target_ref_.isEmpty() && svc_)
        if (const auto* o = svc_->order(target_ref_)) return o->request.type;  // also while its broker offers no types (away)
    return OrderType(type_->currentData().toInt());
}

void OrderTicket::show_type_fields() {
    const OrderType t = type();
    limit_frame_->setEnabled(market::has_limit(t));
    // A stop-limit's limit belongs to its stop, not to the market now.
    for (auto* b : {bid_btn_, mid_btn_, ask_btn_}) b->setEnabled(t == OrderType::Limit);
    const bool stop = market::has_stop(t);
    if (stop == !stop_frame_->isHidden()) return;
    grow_with([&] {
        stop_caption_->setVisible(stop);
        stop_frame_->setVisible(stop);
    });
}

void OrderTicket::type_changed() {
    show_type_fields();
    if (!target_ref_.isEmpty()) return;  // a modification keeps its type and its prices
    const bool stops = type() == OrderType::StopLimit;
    if (stops == limit_is_stops_) return;
    limit_is_stops_ = stops;
    if (stops) {
        own_limit_ = limit_->value();
        limit_follows_stop_ = true;
        follow_stop();
    } else {
        limit_follows_stop_ = false;
        set_limit(own_limit_);
    }
}

void OrderTicket::set_limit(double v) {
    const bool was = following_;
    following_ = true;
    limit_->setValue(std::isfinite(v) && v > 0 ? v : 0);
    following_ = was;
}

void OrderTicket::follow_stop() {
    if (loading_ || !limit_follows_stop_) return;
    const int ticks = store::get_setting(ctx_.user, store::keys::bracket_stop_limit_ticks);
    set_limit(stop_->value() > 0 ? stop_limit_price(side(), stop_->value(), ticks, stop_->ladder()) : kNaN);
}

void OrderTicket::follow_order() {
    const auto* o = target_ref_.isEmpty() ? nullptr : svc_->order(target_ref_);
    if (!o) return;
    const bool was = loading_;
    loading_ = true;
    auto take = [](QDoubleSpinBox* box, double& seen, double now) {
        if (!std::isfinite(now)) now = 0;
        if (std::fabs(now - seen) < 1e-9) return;
        if (std::fabs(box->value() - seen) < 1e-9) box->setValue(now);
        seen = now;
    };
    take(qty_, seen_qty_, o->request.quantity);
    take(limit_, seen_limit_, o->request.limit_price);
    take(stop_, seen_stop_, o->request.stop_price);
    loading_ = was;
}

void OrderTicket::limit_by_hand() {
    limit_follows_stop_ = false;
    if (!limit_is_stops_) first_price_ = false;
    if (!limit_is_stops_) release_follow();  // a limit order's Bid, Mid or Ask waits for its type to come back
}

void OrderTicket::toggle_follow(int which) {
    QPushButton* const buttons[] = {bid_btn_, mid_btn_, ask_btn_};
    const bool on = buttons[which]->isChecked();
    release_follow();
    if (!on) return;
    buttons[which]->setChecked(true);
    follow_price();
    field_changed();
}

void OrderTicket::release_follow() {
    for (auto* b : {bid_btn_, mid_btn_, ask_btn_}) b->setChecked(false);
}

void OrderTicket::follow_price() {
    if (loading_ || type() != OrderType::Limit) return;
    const int which = bid_btn_->isChecked() ? 0 : mid_btn_->isChecked() ? 1 : ask_btn_->isChecked() ? 2 : -1;
    if (which < 0) return;
    following_ = true;
    set_price(which);
    following_ = false;
}

void OrderTicket::set_price(int which) {
    const auto q = core_->quote();
    if (!q) return;
    // The mid usually sits between ticks: rounded to the ladder, towards the passive side.
    const double p = followed_price(*q, Follow(which), side(), limit_->ladder(), MidRounding::Passive);
    if (!std::isfinite(p)) return;
    limit_->setValue(p);
}

void OrderTicket::update_enabled_arrows() {
    qty_up_->setEnabled(qty_->value() < qty_->maximum());
    qty_down_->setEnabled(qty_->value() > qty_->minimum());
    limit_up_->setEnabled(limit_->can_step(1));
    limit_down_->setEnabled(limit_->can_step(-1));
    stop_up_->setEnabled(stop_->can_step(1));
    stop_down_->setEnabled(stop_->can_step(-1));
}

void OrderTicket::update_submit() {
    const bool sell = side() == Side::Sell;
    const auto t = tones_for(palette());
    const QString css = action_button_style(sell ? t.sell : t.buy, palette());
    if (submit_->styleSheet() != css) submit_->setStyleSheet(css);
    if (target_ref_.isEmpty()) submit_->setText(sell ? "Sell…" : "Buy…");
}

orders::Draft OrderTicket::draft() const {
    const OrderType t = type();
    const double limit = market::has_limit(t) ? limit_->value() : kNaN, stop = market::has_stop(t) ? stop_->value() : kNaN;
    if (!target_ref_.isEmpty() && svc_) {
        if (auto d = svc_->amend_draft(target_ref_, qty_->value(), limit, stop)) return *d;
        orders::Draft d;
        d.kind = market::OrderOp::Amend;
        d.target_ref = target_ref_;
        return d;
    }
    orders::Draft d;
    d.kind = market::OrderOp::Place;
    auto& r = d.request;
    r.broker = selected_broker();
    r.account = selected_account();
    r.instrument = in();
    if (core_->contract()) r.contract = *core_->contract();
    r.side = side();
    r.quantity = qty_->value();
    r.type = t;
    r.limit_price = limit;
    r.stop_price = stop;
    r.tif = market::Tif::Day;
    return d;
}

void OrderTicket::revalidate() {
    if (loading_ || !svc_ || !isVisible()) return;
    QVector<Issue> list;
    if (account_lost_ && account_->currentIndex() < 0 && target_ref_.isEmpty()) {
        // The ticket's own state, not an order rule: no account is chosen, so there is nothing to validate.
        list.push_back(Issue{Issue::Refusal, "ticket.account.gone",
                             "The account you had chosen is no longer available. Choose an account explicitly before sending; the "
                             "order was not moved to another account.",
                             {}, false});
    } else if (picker_->choosing()) {
        list.push_back(Issue{Issue::Refusal, "ticket.contract.choosing", "No option is chosen yet.", {}, false});
    } else {
        list = svc_->validate(draft(), acks_);
    }
    // Acknowledgements only count for warnings still shown.
    QSet<QString> warnings;
    for (const auto& i : list)
        if (i.level == Issue::Warning) warnings.insert(i.code);
    acks_.intersect(warnings);
    issues_ = list;

    // Reconcile the acknowledge boxes with the warnings by code: a box that is still wanted is kept (and the click on it),
    // whatever its text does. Only a gone warning loses its box.
    for (auto it = ack_boxes_.begin(); it != ack_boxes_.end();) {
        if (warnings.contains(it.key())) {
            ++it;
            continue;
        }
        QCheckBox* box = it.value();
        ack_layout_->removeWidget(box);
        box->hide();
        box->deleteLater();
        it = ack_boxes_.erase(it);
    }
    for (const auto& i : issues_) {
        if (i.level != Issue::Warning) continue;
        QCheckBox* box = ack_boxes_.value(i.code);
        if (!box) {
            box = new QCheckBox(i.code == "duplicate" ? "Send again" : "Acknowledge", status_frame_);
            box->setObjectName("ack:" + i.code);
            box->setToolTip(i.text);
            connect(box, &QCheckBox::toggled, this, [this, code = i.code](bool on) {
                if (on) acks_.insert(code);
                else acks_.remove(code);
                QTimer::singleShot(0, this, [this] { revalidate(); });
            });
            ack_boxes_.insert(i.code, box);
            ack_layout_->addWidget(box);
            box->setVisible(false);  // update_status shows it while it is the line's content
        }
        if (box->toolTip() != i.text) box->setToolTip(i.text);
        if (box->isChecked() != acks_.contains(i.code)) {
            const QSignalBlocker block(box);
            box->setChecked(acks_.contains(i.code));
        }
    }
    const bool can = !orders::blocks(issues_, acks_) && !account_lost_;
    submit_->setEnabled(can);
    preview_btn_->setEnabled(!account_lost_ && !picker_->choosing());

    // The tooltip says why Submit is off (refusals, warnings not yet acknowledged), or, when it is on, what to look at.
    QStringList lines;
    for (const auto& i : issues_) {
        if (can ? i.level == Issue::Notice : (i.level == Issue::Refusal || (i.level == Issue::Warning && !acks_.contains(i.code))))
            lines << "• " + i.text.toHtmlEscaped();
    }
    submit_->setToolTip(lines.isEmpty() ? QString() : "<div>" + lines.join("<br>") + "</div>");

    refresh_position();  // a fill changes it with no field change
    refresh_notional();
    refresh_badge();
    update_enabled_arrows();
    update_status();
}

void OrderTicket::follow_sent() {
    const QString now = sent_problem(*svc_, {last_ref_});
    if (now == sent_said_) return;
    const QString before = std::exchange(sent_said_, now);
    if (!now.isEmpty()) set_transient(now, Kind::Err);
    else if (transient_ == before) set_transient("Order sent. Follow it in the Orders panel.", Kind::Ok);  // it settled well after all
}

void OrderTicket::set_transient(const QString& text, Kind kind) {
    transient_ = text;
    transient_kind_ = kind;
    update_status();
}

// The one status line. Highest priority first: an error outcome; the contract lookup; a warning from validate (with its
// acknowledge box; it outranks the Ok and Info outcomes, so "Send again" is still there after "Order sent"); an
// Ok or Info outcome; otherwise the trading state, read from the issues validate returned.
void OrderTicket::update_status() {
    if (!status_) return;
    QString html, tip;
    Kind kind = Kind::None;
    bool show_acks = false;
    const auto t = tones_for(palette());
    auto esc = [](const QString& s) { return s.toHtmlEscaped(); };
    QStringList warn;
    bool pass = false, gone = false, account_off = false;
    QString first_refusal;
    for (const auto& i : issues_) {
        if (i.level == Issue::Warning) warn << i.text;
        if (i.level == Issue::Pass && i.code == "account.on") pass = true;
        if (i.level == Issue::Refusal) {
            if (i.code == "ticket.account.gone") gone = true;
            if (i.code == "account.off") account_off = true;
            if (first_refusal.isEmpty()) first_refusal = i.text;
        }
    }
    const bool outcome = !transient_.isEmpty();
    if (outcome && transient_kind_ == Kind::Err) {
        html = esc(transient_);
        kind = transient_kind_;
        status_plain_ = transient_;
    } else if (picker_->choosing()) {
        status_plain_ = picker_->status();
        html = esc(status_plain_);
        kind = picker_->waiting() ? Kind::Info : Kind::Warn;
    } else if (core_->finding()) {
        html = "Finding the contract at the broker…";
        kind = Kind::Info;
        status_plain_ = html;
    } else if (!core_->contract_message().isEmpty()) {
        html = esc(core_->contract_message());
        kind = Kind::Err;
        status_plain_ = core_->contract_message();
    } else if (!warn.isEmpty()) {
        QStringList h;
        for (const auto& w : warn) h << esc(w);
        html = h.join("<br>");
        status_plain_ = warn.join("\n");
        kind = Kind::Warn;
        show_acks = true;
    } else if (outcome) {
        html = esc(transient_);
        kind = transient_kind_;
        status_plain_ = transient_;
    } else if (gone) {
        html = "Choose an account";
        status_plain_ = html;
        kind = Kind::Warn;
    } else if (pass) {
        const bool live = svc_ && svc_->paper_of(selected_broker(), selected_account()) == market::PaperFlag::Live;
        if (live) {
            html = QString("Trading enabled for <b style='color:%1'>LIVE</b> account")
                       .arg(t.dark ? QString("#ff6b64") : QString(kLiveColour));
            status_plain_ = "Trading enabled for LIVE account";
        } else {
            html = "✓ Trading enabled for paper account";
            status_plain_ = html;
        }
        kind = Kind::Ok;
    } else if (account_off) {
        status_plain_ = "Trading not enabled for this account";
        html = QString("<a href=\"trading\">%1</a>").arg(status_plain_);
        kind = Kind::Warn;
    } else if (!first_refusal.isEmpty()) {
        // Any other refusal (the broker is blocked or not connected, live not signed off, an order that can't be changed):
        // the line says what validate said.
        html = esc(first_refusal);
        status_plain_ = first_refusal;
        kind = Kind::Err;
    } else {
        status_plain_.clear();
    }
    for (auto* box : ack_boxes_) box->setVisible(show_acks);
    if (status_->text() != html) status_->setText(html);
    status_->setToolTip(tip);
    QColor fg = palette().color(QPalette::WindowText), bg = palette().color(QPalette::Base);
    const QColor win = palette().color(QPalette::Window);
    QColor edge = mix(win, fg, 0.18);
    switch (kind) {
    case Kind::Ok: fg = t.ok; bg = mix(bg, t.ok, 0.14); edge = mix(win, t.ok, 0.45); break;
    case Kind::Warn: fg = t.warn; bg = mix(bg, t.warn, 0.14); edge = mix(win, t.warn, 0.45); break;
    case Kind::Err: fg = t.sell; bg = mix(bg, t.sell, 0.14); edge = mix(win, t.sell, 0.45); break;
    case Kind::Info: fg = mix(win, fg, 0.75); break;
    case Kind::None: break;
    }
    const QString css = QString("QFrame#status_frame { background: %1; border: 1px solid %2; border-radius: 8px; }"
                                "QFrame#status_frame QLabel { color: %3; background: transparent; border: none; }"
                                "QFrame#status_frame QCheckBox { color: %3; }")
                            .arg(bg.name(), edge.name(), fg.name());
    if (css != status_style_) {
        status_style_ = css;
        status_frame_->setStyleSheet(css);
    }
}

void OrderTicket::on_preview() {
    if (!svc_ || account_lost_ || picker_->choosing()) return;
    const auto d = draft();
    clear_preview();
    const quint64 seq = preview_seq_;
    preview_->setText("Asking the broker for a preview…");
    QPointer<OrderTicket> self(this);
    svc_->preview(d.request, [self, seq](market::OrderPreview p) {
        if (!self || seq != self->preview_seq_) return;  // the draft changed while the broker answered
        auto set = [&](const QString& text) {
            self->preview_->setText(text);
            self->preview_->setToolTip(text);  // the line elides; the tooltip has all of it
        };
        if (!p.ok) {
            set("No preview: " + p.message);
            return;
        }
        auto val = [&](const std::optional<double>& v) { return v ? fmt::money(*v) : QString("—"); };
        QStringList parts;
        if (p.commission_min || p.commission_max) {
            const QString lo = val(p.commission_min), hi = val(p.commission_max);
            parts << "Commission " + (lo == hi ? lo : lo + " – " + hi);
        }
        if (p.init_margin_change) parts << "Margin change " + val(p.init_margin_change);
        if (p.equity_with_loan) parts << "Equity with loan " + val(p.equity_with_loan);
        QString text = parts.join(" · ");
        if (!p.warning.isEmpty()) text += (text.isEmpty() ? "" : " · ") + QString("Broker warning: ") + p.warning;
        set(text.isEmpty() ? QString("The broker returned no figures for this order.") : text);
    });
}

void OrderTicket::on_submit() {
    if (!svc_ || account_lost_ || picker_->choosing()) return;
    const auto d = draft();
    core_->on_confirm_dialog = on_confirm_dialog;
    QPointer<OrderTicket> self(this);
    const auto res = core_->send(d, acks_, this);
    if (!self) return;  // the ticket went away while the dialog was open (core_->send sent nothing)
    using Outcome = OrderFormCore::Outcome;
    switch (res.outcome) {
    case Outcome::NotReady:
        revalidate();
        set_transient(res.message.isEmpty() ? OrderFormCore::not_ready_text(res.issues, acks_) : res.message, Kind::Err);
        return;
    case Outcome::Cancelled: set_transient("Not sent.", Kind::Info); return;
    case Outcome::Expired: set_transient("The confirmation expired. Nothing was transmitted.", Kind::Info); return;
    case Outcome::Abandoned: set_transient(res.message, Kind::Info); return;
    case Outcome::Refused:
        set_transient(res.message, Kind::Err);
        revalidate();
        return;
    case Outcome::Sent: break;
    }
    last_ref_ = res.order_ref;
    // A new order's quantity doesn't carry over: the ticket stays on the same contract and side, and the same quantity
    // again is usually another order (after a close, an opening; checked against what was just sent, not what's held).
    // The next order needs a quantity entered. A modification keeps its fields: it names the order's new total.
    if (d.kind == market::OrderOp::Place) qty_->setValue(0);  // a field change: clears the old outcome first
    transient_ = d.kind == market::OrderOp::Amend ? QString("Modification sent. Follow it in the Orders panel.")
                                                  : QString("Order sent. Follow it in the Orders panel.");
    transient_kind_ = Kind::Ok;
    acks_.clear();
    sent_said_.clear();
    follow_sent();  // the answer may have come already
    revalidate();
    Q_EMIT submitted(res.order_ref);
}

}  // namespace swa::ui
