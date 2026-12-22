// SPDX-License-Identifier: Apache-2.0
#include "ui/quick_trade.hpp"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QEvent>
#include <QFontMetrics>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QAbstractItemView>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStyle>
#include <QStyleOptionComboBox>
#include <QStylePainter>
#include <QToolButton>
#include <QValidator>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

#include "base/base.hpp"
#include "hub/hub.hpp"
#include "market/market.hpp"
#include "market/registry.hpp"
#include "options/options.hpp"
#include "store/stores.hpp"
#include "ui/chart_bracket.hpp"
#include "ui/chart_working.hpp"
#include "ui/order_ticket.hpp"

namespace swa::ui {

using market::OrderType;
using market::Side;
using orders::Issue;

namespace {

Millis wall_now() { return QDateTime::currentMSecsSinceEpoch(); }

QString strike_text(double k) {
    QString s = QString::number(k, 'f', 3);
    while (s.contains('.') && (s.endsWith('0') || s.endsWith('.'))) s.chop(1);
    return s;
}

QString contracts_text(double n) {
    const QString q = QLocale().toString(n, 'g', 10);
    return std::fabs(n - 1) < 1e-9 ? q + " contract" : q + " contracts";
}

// The chain's call and put colours (option_chain.cpp), so the panel names the side as the chain colours it.
const QColor kCallColour(38, 166, 154), kPutColour(239, 83, 80);

// The account box shows the masked account alone, so the header fits a narrow panel: the PAPER or LIVE badge beside it
// says the rest. Its list, its tooltip and what a screen reader reads keep the whole text ("DE•••001 · PAPER"), so a
// choice among accounts still shows which ones are live.
class AccountBox : public QComboBox {
public:
    static constexpr int kShortRole = Qt::UserRole + 101;
    explicit AccountBox(QWidget* parent) : QComboBox(parent) {
        // The sizes are this class's own (fit), but only this policy makes the box tell its layout when items change:
        // the accounts arrive after the window is laid out, when the broker connects.
        setSizeAdjustPolicy(QComboBox::AdjustToContents);
        connect(this, &QComboBox::currentIndexChanged, this, [this](int i) { setToolTip(itemData(i, Qt::ToolTipRole).toString()); });
    }
    QSize sizeHint() const override { return fit(); }
    QSize minimumSizeHint() const override { return fit(); }

protected:
    void paintEvent(QPaintEvent*) override {  // as QComboBox::paintEvent, with the short text
        QStylePainter p(this);
        p.setPen(palette().color(QPalette::Text));
        QStyleOptionComboBox opt;
        initStyleOption(&opt);
        p.drawComplexControl(QStyle::CC_ComboBox, opt);
        if (currentIndex() < 0 && !placeholderText().isEmpty()) {
            opt.palette.setBrush(QPalette::ButtonText, opt.palette.placeholderText());
            opt.currentText = placeholderText();
        } else {
            opt.currentText = shown(currentIndex());
        }
        p.drawControl(QStyle::CE_ComboBoxLabel, opt);
    }

private:
    QString shown(int i) const {
        const QString s = itemData(i, kShortRole).toString();
        return s.isEmpty() ? itemText(i) : s;
    }
    // As Qt sizes a box to its contents, over the short texts and the placeholder.
    QSize fit() const {
        ensurePolished();
        const QFontMetrics fm(font());
        int w = fm.horizontalAdvance(placeholderText());
        for (int i = 0; i < count(); ++i) w = std::max(w, fm.horizontalAdvance(shown(i)));
        QStyleOptionComboBox opt;
        initStyleOption(&opt);
        const QSize content(w, std::max(fm.height(), 14) + 2);
        return {style()->sizeFromContents(QStyle::CT_ComboBox, &opt, content, this).width(), QComboBox::sizeHint().height()};
    }
};

constexpr Millis kConfirmMs = 30000;  // OrderService's confirmation lifetime

// The trigger grid (market::snap_trigger) as a ladder for the Stock price boxes: 0.0001 under 1, else 0.01.
const market::TickLadder& trigger_ladder() {
    static const market::TickLadder l{{{0.0, 0.0001}, {1.0, 0.01}}};
    return l;
}

QString signed_money(double v) { return (v < 0 ? QString::fromUtf8("−") : QString("+")) + fmt::money(std::fabs(v)); }

// Which row a refusal is about (the box that turns red): 1 the take profit, 2 the stop loss, 3 both, 0 neither.
int fault_rows(const QString& code) {
    if (code.startsWith("take_profit.") || code == "bracket.target" || code == "bracket.option.target") return 1;
    if (code.startsWith("stop_loss.") || code == "bracket.stop" || code == "bracket.option.stop" || code == "bracket.stop.type") return 2;
    if (code == "bracket.exits.order") return 3;
    return 0;
}

}  // namespace

// ================================================================ Settings → Trading's TP / SL fields
QVector<OrderType> QuickTradeTpslDefaults::stop_types() { return {OrderType::Stop, OrderType::StopLimit}; }

QString QuickTradeTpslDefaults::stop_type_key(OrderType t) { return t == OrderType::StopLimit ? "stop_limit" : "stop"; }

QuickTradeTpslDefaults QuickTradeTpslDefaults::load(store::UserStore* u) {
    QuickTradeTpslDefaults d;
    if (!u) return d;
    bool ok = false;
    const int tp = u->setting(kQuickTradeTpPctKey, d.tp_pct).toInt(&ok);
    if (ok && tp >= 1 && tp <= 500) d.tp_pct = tp;
    const int sl = u->setting(kQuickTradeSlPctKey, d.sl_pct).toInt(&ok);
    if (ok && sl >= 1 && sl <= 95) d.sl_pct = sl;
    const QString t = u->setting(kQuickTradeStopTypeKey, "stop").toString().trimmed().toLower();
    for (const auto type : stop_types())
        if (t == stop_type_key(type)) d.stop_type = type;  // anything else, or a type not offered: Stop
    const auto bd = BracketDefaults::load(u);
    d.stop_limit_ticks = bd.stop_limit_ticks;
    d.trigger_method = bd.trigger_method;
    d.trigger_rth = bd.trigger_rth;
    return d;
}

// ================================================================ the panel
QuickTradePanel::QuickTradePanel(AppContext& ctx, QWidget* parent)
    : QFrame(parent), ctx_(ctx), svc_(ctx.orders), form_(new OrderFormCore(ctx, this)), und_form_(new OrderFormCore(ctx, this)) {
    setObjectName("quick-trade");
    tpsl_defaults_ = QuickTradeTpslDefaults::load(ctx_.user);
    build_ui();
    apply_style();

    connect(account_, &QComboBox::currentIndexChanged, this, [this] {
        if (!loading_) account_changed();
    });
    connect(qty_, &QSpinBox::valueChanged, this, [this] {
        if (!loading_) field_changed();
    });
    connect(qty_down_, &QToolButton::clicked, this, [this] { qty_->stepBy(-1); });
    connect(qty_up_, &QToolButton::clicked, this, [this] { qty_->stepBy(1); });
    connect(price_, &QDoubleSpinBox::valueChanged, this, [this] {
        if (setting_price_ || loading_) return;  // the caller refreshes
        release_follow();  // a price changed by hand: following is off
        field_changed();
    });
    connect(price_, &LadderSpinBox::user_edited, this, [this] {
        if (!setting_price_) release_follow();
    });
    // The box widens as a price is typed, before it is taken (keyboard tracking is off): all of the text shows.
    if (auto* edit = price_->findChild<QLineEdit*>()) connect(edit, &QLineEdit::textChanged, this, [this] { fit_width(); });
    connect(price_down_, &QToolButton::clicked, this, [this] {
        if (price_->can_step(-1)) price_->stepBy(-1);
    });
    connect(price_up_, &QToolButton::clicked, this, [this] {
        if (price_->can_step(1)) price_->stepBy(1);
    });
    connect(mode_box_, &QComboBox::activated, this, &QuickTradePanel::choose_mode);
    connect(limit_btn_, &QPushButton::toggled, this, [this] {
        if (loading_) return;
        follow_price();
        field_changed();
    });
    connect(form_, &OrderFormCore::contract_status_changed, this, [this] { refresh(); });
    connect(form_, &OrderFormCore::contract_resolved, this, [this] {
        setting_price_ = true;  // a change of decimals is not the owner's edit
        price_->set_ladder(form_->contract()->ladder);
        setting_price_ = false;
        follow_price();  // the mid rounds to this ladder
        refresh();
    });
    connect(form_, &OrderFormCore::quote_changed, this, [this] {
        follow_price();
        refresh();
    });
    // TP / SL: the switch, the basis, and the two rows (each follows the entry until it is typed or stepped).
    connect(tpsl_switch_, &QCheckBox::toggled, this, [this](bool on) {
        if (!loading_) set_tpsl(on);
    });
    connect(basis_box_, &QComboBox::activated, this, [this](int i) { choose_basis(TpslBasis(basis_box_->itemData(i).toInt())); });
    for (const bool tp : {true, false}) {
        LadderSpinBox* box = tp ? tp_box_ : sl_box_;
        connect(box, &QDoubleSpinBox::valueChanged, this, [this, tp] {
            if (!setting_levels_ && !loading_) row_edited(tp);
        });
        connect(box, &LadderSpinBox::user_edited, this, [this, tp] {
            if (!setting_levels_ && !loading_) row_edited(tp);
        });
        if (auto* edit = box->findChild<QLineEdit*>()) connect(edit, &QLineEdit::textChanged, this, [this] { fit_width(); });
        connect(tp ? tp_down_ : sl_down_, &QToolButton::clicked, this, [box] {
            if (box->can_step(-1)) box->stepBy(-1);
        });
        connect(tp ? tp_up_ : sl_up_, &QToolButton::clicked, this, [box] {
            if (box->can_step(1)) box->stepBy(1);
        });
    }
    connect(und_form_, &OrderFormCore::contract_status_changed, this, [this] { refresh(); });
    connect(und_form_, &OrderFormCore::contract_resolved, this, [this] { refresh(); });
    connect(und_form_, &OrderFormCore::quote_changed, this, [this] { refresh(); });  // the estimates, and Stock price's check
    connect(buy_, &QPushButton::clicked, this, [this] {
        // What the button said is what is sent: should TP / SL's availability have changed since it was drawn, nothing.
        if (tpsl_on() != buy_bracket_shown_) {
            transient_ = "TP / SL changed as you pressed BUY, so nothing was sent. Check the panel and press again.";
            transient_kind_ = Kind::Err;
            refresh();
            return;
        }
        if (buy_bracket_shown_) send_bracket();
        else send(Side::Buy);
    });
    connect(sell_, &QPushButton::clicked, this, [this] { send(Side::Sell); });
    connect(status_, &QLabel::linkActivated, this, [this](const QString& page) {
        // Settings runs a modal loop: open it after this signal returns (as the ticket does).
        QTimer::singleShot(0, this, [this, page] {
            if (ctx_.open_settings) ctx_.open_settings(page);
        });
    });
    // Keyboard and accidental sends (Q2): the wheel changes a field only while it has focus, so a scroll over the panel
    // never changes the quantity or the price; a click doesn't leave keyboard focus on BUY or SELL.
    for (QWidget* w : {static_cast<QWidget*>(qty_), static_cast<QWidget*>(price_), static_cast<QWidget*>(account_),
                       static_cast<QWidget*>(mode_box_), static_cast<QWidget*>(basis_box_), static_cast<QWidget*>(tp_box_),
                       static_cast<QWidget*>(sl_box_)}) {
        w->setFocusPolicy(Qt::StrongFocus);
        w->installEventFilter(this);
    }
    for (auto* b : {buy_, sell_}) b->setFocusPolicy(Qt::TabFocus);
    // Tab order (Q4, QB3): the fields in reading order, then the buttons; the step buttons take no focus (the arrow keys
    // step).
    QWidget::setTabOrder(account_, qty_);
    QWidget::setTabOrder(qty_, price_);
    QWidget::setTabOrder(price_, mode_box_);
    QWidget::setTabOrder(mode_box_, limit_btn_);
    QWidget::setTabOrder(limit_btn_, market_btn_);
    QWidget::setTabOrder(market_btn_, tpsl_switch_);
    QWidget::setTabOrder(tpsl_switch_, basis_box_);
    QWidget::setTabOrder(basis_box_, tp_box_);
    QWidget::setTabOrder(tp_box_, sl_box_);
    QWidget::setTabOrder(sl_box_, buy_);
    QWidget::setTabOrder(buy_, sell_);
    if (svc_) {
        connect(svc_, &orders::OrderService::accounts_changed, this, [this] {
            const QString before = account_->currentData().toString();
            rebuild_accounts(true);
            // Never leave the choice quietly on another account: a lost account clears it (list_accounts).
            if (account_->currentData().toString() != before) account_changed();
            else refresh();
        });
        connect(svc_, &orders::OrderService::orders_changed, this, [this] {
            if (isVisible()) refresh();
        });
        connect(svc_, &orders::OrderService::dispatch_failed, this, [this](const QString& ref, const QString& msg) {
            if (ref != last_ref_ && !last_bracket_refs_.contains(ref)) return;
            transient_ = msg;
            transient_kind_ = Kind::Err;
            refresh();
        });
    }
    age_timer_.setInterval(1000);
    connect(&age_timer_, &QTimer::timeout, this, [this] {
        follow_price();
        refresh();  // quotes age, and positions arrive with no signal of their own
    });
    rebuild_accounts(false);
    refresh();
}

QuickTradePanel::~QuickTradePanel() {
    // As the ticket: a spin box still holding typed text commits it as it loses focus while the children are deleted.
    age_timer_.stop();
    for (QObject* child : findChildren<QObject*>()) QObject::disconnect(child, nullptr, this, nullptr);
}

void QuickTradePanel::build_ui() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);
    auto line = [this] {
        auto* f = new QFrame(this);
        f->setObjectName("qt_rule");
        f->setFrameShape(QFrame::HLine);
        f->setFixedHeight(1);
        return f;
    };

    // ---- header: QUICK TRADE, the PAPER/LIVE badge and the account
    auto* head = new QHBoxLayout();
    head->setSpacing(6);
    title_ = new QLabel("QUICK TRADE", this);
    title_->setObjectName("qt_title");
    badge_ = new QLabel(this);
    badge_->setObjectName("qt_badge");
    badge_->setAlignment(Qt::AlignCenter);
    account_ = new AccountBox(this);
    account_->setObjectName("qt_account");
    account_->setPlaceholderText("Account");  // the status line says "Choose an account."
    head->addWidget(title_);
    head->addStretch(1);
    head->addWidget(badge_);
    head->addWidget(account_);
    root->addLayout(head);
    root->addWidget(line());

    // ---- the contract
    auto* name = new QHBoxLayout();
    name->setSpacing(6);
    contract_ = new QLabel(this);
    contract_->setObjectName("qt_contract");
    contract_->setTextFormat(Qt::RichText);
    expiry_ = new QLabel(this);
    expiry_->setObjectName("qt_expiry");
    name->addWidget(contract_);
    name->addWidget(expiry_);
    name->addStretch(1);
    root->addLayout(name);
    quote_ = new QLabel(this);
    quote_->setObjectName("qt_quote");
    root->addWidget(quote_);
    root->addWidget(line());

    // ---- quantity, price, type
    auto* grid = new QGridLayout();
    grid->setHorizontalSpacing(6);
    grid->setVerticalSpacing(8);
    auto caption = [this](const QString& t) {
        auto* l = new QLabel(t, this);
        l->setObjectName("qt_cap");
        return l;
    };
    auto step_button = [this](const QString& text, const char* name) {
        auto* b = new QToolButton(this);
        b->setObjectName(name);
        b->setText(text);
        b->setAutoRepeat(true);
        b->setFocusPolicy(Qt::NoFocus);
        return b;
    };
    auto stepper = [](QWidget* down, QWidget* box, QWidget* up) {  // –, the box and + close together: one control
        auto* l = new QHBoxLayout();
        l->setSpacing(2);
        l->addWidget(down);
        l->addWidget(box);
        l->addWidget(up);
        return l;
    };
    qty_down_ = step_button("–", "qt_qty_down");
    qty_ = new QSpinBox(this);
    qty_->setObjectName("qt_qty");
    qty_->setRange(0, 9999);
    qty_->setValue(1);
    qty_->setAlignment(Qt::AlignCenter);
    qty_->setKeyboardTracking(false);
    qty_->setButtonSymbols(QAbstractSpinBox::NoButtons);
    qty_up_ = step_button("+", "qt_qty_up");
    grid->addWidget(caption("Qty"), 0, 0);
    grid->addLayout(stepper(qty_down_, qty_, qty_up_), 0, 1);

    price_down_ = step_button("–", "qt_price_down");
    price_ = new LadderSpinBox(this);
    price_->setObjectName("qt_price");
    price_->setAlignment(Qt::AlignCenter);
    price_->setButtonSymbols(QAbstractSpinBox::NoButtons);
    price_up_ = step_button("+", "qt_price_up");
    mode_box_ = new QComboBox(this);
    mode_box_->setObjectName("qt_mode");
    mode_box_->addItem("Ask", int(Follow::Ask));
    mode_box_->addItem("Mid", int(Follow::Mid));
    mode_box_->addItem("Bid", int(Follow::Bid));
    mode_box_->setToolTip("The price follows the ask, the mid or the bid while ↑ is shown. Choose the same item again, or "
                          "change the price yourself, to stop following.");
    grid->addWidget(caption("Price"), 1, 0);
    grid->addLayout(stepper(price_down_, price_, price_up_), 1, 1);
    grid->addWidget(mode_box_, 1, 2);

    auto* types = new QHBoxLayout();
    types->setSpacing(6);
    limit_btn_ = new QPushButton("Limit", this);
    limit_btn_->setObjectName("qt_limit");
    market_btn_ = new QPushButton("Market", this);
    market_btn_->setObjectName("qt_market");
    auto* group = new QButtonGroup(this);
    group->setExclusive(true);
    for (auto* b : {limit_btn_, market_btn_}) {
        b->setCheckable(true);
        b->setAutoDefault(false);
        group->addButton(b);
        types->addWidget(b);
    }
    limit_btn_->setChecked(true);
    types->addStretch(1);
    grid->addWidget(caption("Type"), 2, 0);
    grid->addLayout(types, 2, 1, 1, 2);

    // ---- TP / SL (QB3): the switch, the basis to its right, and the two rows while it is on
    auto* sw = new QHBoxLayout();
    sw->setSpacing(6);
    tpsl_switch_ = new QCheckBox(this);
    tpsl_switch_->setObjectName("qt_tpsl");
    tpsl_switch_->setAccessibleName("TP and SL");
    tpsl_switch_->setFocusPolicy(Qt::StrongFocus);
    basis_box_ = new QComboBox(this);
    basis_box_->setObjectName("qt_tpsl_basis");
    basis_box_->setAccessibleName("TP and SL levels are in");
    basis_box_->addItem("Option price", int(TpslBasis::Premium));
    basis_box_->addItem("Stock price", int(TpslBasis::Stock));
    // Sized by its names, not by a disabled item's reason ("Stock price · IB only"), which only the list shows.
    basis_box_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    basis_box_->setMinimumContentsLength(int(QString("Option price").size()));
    basis_box_->setToolTip("Option price: the levels are the option's own price. Stock price: they are the underlying's price, and "
                           "≈ is the option's estimated price there.");
    basis_box_->setVisible(false);
    sw->addWidget(tpsl_switch_);
    sw->addWidget(basis_box_);
    sw->addStretch(1);
    grid->addWidget(caption("TP / SL"), 3, 0);
    grid->addLayout(sw, 3, 1, 1, 2);
    auto level_row = [&](bool tp, int row) {
        auto* cap = new QLabel(tp ? "TP" : "SL", this);
        cap->setObjectName(tp ? "qt_tp_cap" : "qt_sl_cap");
        auto* sym = new QLabel(this);
        sym->setObjectName(tp ? "qt_tp_sym" : "qt_sl_sym");
        auto* down = step_button("–", tp ? "qt_tp_down" : "qt_sl_down");
        auto* box = new LadderSpinBox(this);
        box->setObjectName(tp ? "qt_tp" : "qt_sl");
        box->setAlignment(Qt::AlignCenter);
        box->setButtonSymbols(QAbstractSpinBox::NoButtons);
        box->set_blank_at_minimum(true);  // no level yet: blank, not 0.00 (a dash refused what was typed beside it)
        box->setAccessibleName(tp ? "Take profit" : "Stop loss");
        auto* up = step_button("+", tp ? "qt_tp_up" : "qt_sl_up");
        auto* note = new QLabel(this);
        note->setObjectName(tp ? "qt_tp_note" : "qt_sl_note");
        auto* l = new QHBoxLayout();
        l->setSpacing(2);
        l->addWidget(sym);
        l->addWidget(down);
        l->addWidget(box);
        l->addWidget(up);
        grid->addWidget(cap, row, 0);
        grid->addLayout(l, row, 1);
        grid->addWidget(note, row, 2);
        row_widgets_ << cap << sym << down << box << up << note;
        (tp ? tp_cap_ : sl_cap_) = cap;
        (tp ? tp_sym_ : sl_sym_) = sym;
        (tp ? tp_down_ : sl_down_) = down;
        (tp ? tp_box_ : sl_box_) = box;
        (tp ? tp_up_ : sl_up_) = up;
        (tp ? tp_note_ : sl_note_) = note;
    };
    level_row(true, 4);
    level_row(false, 5);
    for (QWidget* w : row_widgets_) w->setVisible(false);
    grid->setColumnStretch(3, 1);  // the boxes keep their width (fit_width): any spare room goes to the right of the rows
    root->addLayout(grid);
    root->addWidget(line());

    // ---- estimate and holding
    auto* facts = new QGridLayout();
    facts->setHorizontalSpacing(12);
    facts->setVerticalSpacing(6);
    cost_cap_ = caption("Est. cost");
    cost_ = new QLabel("—", this);
    cost_->setObjectName("qt_cost");
    held_ = new QLabel("—", this);
    held_->setObjectName("qt_held");
    facts->addWidget(cost_cap_, 0, 0);
    facts->addWidget(cost_, 0, 1);
    facts->addWidget(caption("Held"), 1, 0);
    facts->addWidget(held_, 1, 1);
    facts->setColumnStretch(1, 1);
    root->addLayout(facts);

    // ---- the buttons and the one status line
    auto* buttons = new QHBoxLayout();
    buttons->setSpacing(8);
    buy_ = new QPushButton("BUY", this);
    buy_->setObjectName("qt_buy");
    sell_ = new QPushButton("SELL", this);
    sell_->setObjectName("qt_sell");
    for (auto* b : {buy_, sell_}) {
        b->setAutoDefault(false);
        b->setDefault(false);
        b->setEnabled(false);
        buttons->addWidget(b, 1);
    }
    root->addLayout(buttons);
    status_frame_ = new QFrame(this);
    status_frame_->setObjectName("qt_status_frame");
    auto* sfl = new QVBoxLayout(status_frame_);
    sfl->setContentsMargins(0, 2, 0, 2);
    sfl->setSpacing(4);
    status_ = new QLabel(status_frame_);
    status_->setObjectName("qt_status");
    status_->setWordWrap(true);
    status_->setTextFormat(Qt::RichText);
    sfl->addWidget(status_);
    ack_layout_ = new QVBoxLayout();  // a warning's box goes under its line: beside it, it would squeeze the text
    ack_layout_->setSpacing(2);
    sfl->addLayout(ack_layout_);
    root->addWidget(status_frame_);
    root->addStretch(1);
}

// As the ticket's: no rule matches the spin boxes (a styled border or padding shrinks their text box on Qt 6.11).
void QuickTradePanel::apply_style() {
    if (styling_ || !status_) return;
    styling_ = true;
    const QPalette pal = palette();
    const auto t = order_tones(pal);
    const QColor win = pal.color(QPalette::Window), text = pal.color(QPalette::WindowText);
    const QColor border = mix_colour(win, text, 0.18), muted = mix_colour(win, text, 0.62);
    const QColor dis_bg = mix_colour(win, text, 0.10), dis_fg = mix_colour(win, text, 0.42);
    const QString css = QString(R"(
QFrame#quick-trade { border-left: 1px solid %1; }
QFrame#qt_rule { background: %1; border: none; }
QLabel { background: transparent; border: none; }
QLabel#qt_title, QLabel#qt_cap { color: %2; }
QLabel#qt_badge { color: white; font-weight: bold; border-radius: 4px; padding: 1px 6px; }
QToolButton { border: 1px solid %1; border-radius: 4px; padding: 2px 6px; }
QToolButton:disabled { color: %4; }
QPushButton#qt_limit, QPushButton#qt_market { background: transparent; border: 1px solid %1; border-radius: 5px; padding: 4px 12px; }
QPushButton#qt_limit:checked, QPushButton#qt_market:checked { border-color: %5; }
QPushButton#qt_limit:disabled, QPushButton#qt_market:disabled { color: %4; background: %3; }
QLabel#qt_tp_cap, QLabel#qt_tp_note { color: %6; }
QLabel#qt_tp_cap, QLabel#qt_sl_cap { font-weight: bold; }
QLabel#qt_sl_cap, QLabel#qt_sl_note { color: %7; }
QLabel#qt_tp_note[estimate="true"], QLabel#qt_sl_note[estimate="true"] { color: %2; }
QLabel#qt_tp_sym, QLabel#qt_sl_sym { color: %2; }
)")
                            .arg(border.name(), muted.name(), dis_bg.name(), dis_fg.name(), QColor(kPaperColour).name(), t.buy.name(),
                                 t.sell.name());
    if (css != applied_style_) {
        applied_style_ = css;
        setStyleSheet(css);
    }
    buy_->setStyleSheet(action_button_style(t.buy, pal));
    sell_->setStyleSheet(action_button_style(t.sell, pal));
    // The contract's name is bold and a size up (a rule: the panel's stylesheet would override a font set on the label).
    const qreal pt = font().pointSizeF() > 0 ? font().pointSizeF() * 1.2 : 14;
    contract_->setStyleSheet(QString("font-weight: bold; font-size: %1pt;").arg(pt, 0, 'f', 1));
    const QFontMetrics fm(font());
    mode_box_->setMinimumWidth(fm.horizontalAdvance("↑ Mid") + 44);  // the arrow, the longest item and the drop-down
    styling_ = false;
    refresh();  // and fit_width
}

void QuickTradePanel::fit_width() {
    if (!price_ || !layout()) return;
    // An option's price fits in 999.99, and a quantity up to 9999 does too; a longer price widens both boxes while it is
    // shown, since the text must never hide the value (the price sent is the price shown).
    const int field = std::max(price_->width_for(QStringLiteral("999.99")), price_->width_for(price_->text()));
    int levels = field;  // the TP and SL boxes are as wide as the price box, or as their own text needs
    for (auto* b : {tp_box_, sl_box_}) levels = std::max(levels, b->width_for(b->text()));
    if (price_->minimumWidth() != field || price_->maximumWidth() != field) {
        price_->setFixedWidth(field);
        qty_->setFixedWidth(field);
    }
    for (auto* b : {tp_box_, sl_box_})
        if (b->minimumWidth() != levels || b->maximumWidth() != levels) b->setFixedWidth(levels);
    layout()->activate();  // the rows' sizes now, not as they were at the last layout pass
    const int w = minimumSizeHint().width();
    if (minimumWidth() != w || maximumWidth() != w) setFixedWidth(w);  // the chain's scroll area follows (OptionChain)
}

bool QuickTradePanel::event(QEvent* e) {
    const bool done = QFrame::event(e);
    if (e->type() == QEvent::LayoutRequest && !styling_) fit_width();  // a label, a box or a badge changed its size
    return done;
}

void QuickTradePanel::changeEvent(QEvent* e) {
    QFrame::changeEvent(e);
    switch (e->type()) {
    case QEvent::PaletteChange:
    case QEvent::ApplicationPaletteChange:
    case QEvent::FontChange:
    case QEvent::ApplicationFontChange: apply_style(); break;
    default: break;
    }
}

void QuickTradePanel::paintEvent(QPaintEvent* e) {
    QFrame::paintEvent(e);
    if (!live_) return;
    QPainter p(this);
    p.fillRect(QRect(0, 0, width(), 3), QColor(kLiveColour));  // LIVE: the red top edge
}

void QuickTradePanel::showEvent(QShowEvent* e) {
    QFrame::showEvent(e);
    if (loaded()) {
        form_->watch_quote();
        age_timer_.start();
    }
    refresh();
}

void QuickTradePanel::hideEvent(QHideEvent* e) {
    QFrame::hideEvent(e);
    form_->release_quote();  // a hidden panel holds no demand
    und_form_->release_quote();
    und_quote_id_ = 0;
    age_timer_.stop();
}

QString QuickTradePanel::selected_broker() const { return account_->currentData().toString().section('/', 0, 0); }
QString QuickTradePanel::selected_account() const { return account_->currentData().toString().section('/', 1); }
bool QuickTradePanel::have_account() const { return account_->currentIndex() >= 0 && !selected_account().isEmpty(); }
bool QuickTradePanel::is_limit() const { return limit_btn_->isChecked(); }

void QuickTradePanel::rebuild_accounts(bool keep_choice) {
    const QString broker = keep_choice ? selected_broker() : QString(), account = keep_choice ? selected_account() : QString();
    const bool was = loading_;
    loading_ = true;
    account_->clear();
    const auto list = list_accounts(ctx_, broker, account, keep_choice, account_lost_, false);
    for (const auto& it : list.items) {
        const QString b = it.key.section('/', 0, 0), a = it.key.section('/', 1);
        // The account and PAPER or LIVE, as the ticket lists it. The header has no room for "(trading off)": the status line
        // says so with a link to Settings → Trading, and the item's tooltip says it too.
        QString text = it.text;
        QString tip = it.tooltip;
        if (svc_ && !svc_->account_enabled(b, a)) {
            text.remove(" (trading off)");
            tip = (tip.isEmpty() ? QString() : tip + "\n") + "Trading is off for this account: Settings → Trading.";
        }
        account_->addItem(text, it.key);
        account_->setItemData(account_->count() - 1, tip, Qt::ToolTipRole);
        account_->setItemData(account_->count() - 1, base::mask_account(a), AccountBox::kShortRole);
    }
    if (list.lost) clear_acks();  // acknowledgements were for the old account
    account_lost_ = list.lost;
    account_->setCurrentIndex(list.pick);
    account_->setToolTip(account_->itemData(account_->currentIndex(), Qt::ToolTipRole).toString());  // also when the index stays
    account_->updateGeometry();  // the short texts are item data: the box's size follows them
    loading_ = was;
}

void QuickTradePanel::account_changed() {
    abandon_if_changed("The account changed while the confirmation was open. Nothing was transmitted.");
    if (account_->currentIndex() >= 0) account_lost_ = false;  // an explicit choice
    clear_acks();
    transient_.clear();
    transient_kind_ = Kind::None;
    if (loaded() && selected_broker() != form_->contract_broker()) {
        form_->reset_contract();
        form_->resolve_contract(selected_broker());
    }
    // TP / SL: both rows follow again, and the underlying's contract is looked up at the new broker (refresh_tpsl).
    reset_rows();
    und_form_->reset_contract();
    und_lookup_key_.clear();
    convert_fail_.clear();
    refresh();
}

void QuickTradePanel::load(const Instrument& in, Follow mode) {
    if (!in.valid() || !in.is_option() || mode == Follow::None) return;
    const bool same = loaded() && in.id == instrument().id;
    if (!same && sending()) abandon_sending("Another contract was loaded while the confirmation was open. Nothing was transmitted.");
    mode_ = mode;
    following_ = true;
    if (!same) {
        loading_ = true;
        form_->set_instrument(in);
        form_->reset_contract();
        form_->clear_contract_message();
        clear_acks();
        transient_.clear();
        transient_kind_ = Kind::None;
        qty_->setValue(1);
        limit_btn_->setChecked(true);
        setting_price_ = true;
        price_->set_ladder({});
        price_->setValue(0);
        setting_price_ = false;
        // TP / SL: a new contract starts from the starting levels (T3), read again from Settings → Trading. The underlying
        // is the one the chain shows (it clears the panel when it changes, D2).
        tpsl_defaults_ = QuickTradeTpslDefaults::load(ctx_.user);
        reset_rows();
        Instrument und;
        if (in.underlying && ctx_.master)
            if (const auto u = ctx_.master->by_id(in.underlying)) und = *u;
        if (!und.valid() && ctx_.chain) und = ctx_.chain->underlying();
        if (und.id != underlying_.id) {
            underlying_ = und;
            und_form_->reset_contract();
            und_lookup_key_.clear();
        } else {
            retry_underlying_lookup();
        }
        convert_fail_.clear();
        loading_ = false;
        const QString root = in.option_root.isEmpty() ? in.code : in.option_root;
        const bool call = in.right.toUpper() == QChar('C');
        contract_->setText(QString("%1 %2 <span style='color:%3'>%4</span>")
                               .arg(root.toHtmlEscaped(), strike_text(in.strike), (call ? kCallColour : kPutColour).name(),
                                    call ? "CALL" : "PUT"));
        contract_->setToolTip(in.display_name());
        if (isVisible()) {
            form_->watch_quote();
            age_timer_.start();
        }
        form_->resolve_contract(selected_broker());
        Q_EMIT loaded_changed(in.id);
    }
    refresh_mode_texts();
    follow_price();
    refresh();
}

void QuickTradePanel::clear(const QString& why) {
    if (!loaded()) return;
    if (sending()) abandon_sending((why.isEmpty() ? QString("The contract was cleared.") : why) + " Nothing was transmitted.");
    form_->release_quote();
    age_timer_.stop();
    form_->set_instrument({});
    form_->reset_contract();
    form_->clear_contract_message();
    clear_acks();
    following_ = false;
    transient_ = why;
    transient_kind_ = why.isEmpty() ? Kind::None : Kind::Info;
    loading_ = true;
    setting_price_ = true;
    price_->set_ladder({});
    price_->setValue(0);
    setting_price_ = false;
    qty_->setValue(1);
    reset_rows();
    underlying_ = {};
    und_form_->reset_contract();
    und_lookup_key_.clear();
    loading_ = false;
    refresh_mode_texts();
    Q_EMIT loaded_changed(0);
    refresh();
}

void QuickTradePanel::set_chain_expiry(const QDate& d) {
    chain_expiry_ = d;
    refresh_expiry();
}

void QuickTradePanel::choose_mode(int index) {
    const auto m = Follow(mode_box_->itemData(index).toInt());
    if (following_ && m == mode_) {
        following_ = false;  // the followed item again: following off, the price stays
    } else {
        mode_ = m;
        following_ = loaded();
        follow_price();
    }
    refresh_mode_texts();
    field_changed();
}

void QuickTradePanel::release_follow() {
    if (!following_) return;
    following_ = false;
    refresh_mode_texts();
}

void QuickTradePanel::refresh_mode_texts() {
    const QSignalBlocker block(mode_box_);
    for (int i = 0; i < mode_box_->count(); ++i) {
        const auto m = Follow(mode_box_->itemData(i).toInt());
        const QString base = m == Follow::Ask ? "Ask" : m == Follow::Mid ? "Mid" : "Bid";
        mode_box_->setItemText(i, following_ && m == mode_ ? "↑ " + base : base);
    }
    mode_box_->setCurrentIndex(mode_box_->findData(int(mode_)));
}

// The followed price, put in the price box. The mid goes to the nearest tick, a tie down (D3), whichever button is
// pressed: the price shown is the price sent. A price the quote can't give leaves the box as it is; the status says why.
void QuickTradePanel::follow_price() {
    if (!following_ || !loaded() || !is_limit()) return;
    const auto q = form_->quote();
    if (!q) return;
    const double p = followed_price(*q, mode_, Side::Buy, price_->ladder(), MidRounding::Nearest);
    if (!std::isfinite(p)) return;
    setting_price_ = true;
    price_->setValue(p);
    setting_price_ = false;
}

bool QuickTradePanel::price_live() const {
    if (!following_ || !is_limit()) return true;
    const Millis fresh = svc_ ? svc_->freshness_ms() : 15000;
    return follow_problem(form_->quote(), mode_, wall_now(), fresh).isEmpty();
}

void QuickTradePanel::field_changed() {
    transient_.clear();
    transient_kind_ = Kind::None;
    convert_fail_.clear();
    refresh();
}

orders::Draft QuickTradePanel::draft(Side side) const {
    orders::Draft d;
    d.kind = market::OrderOp::Place;
    auto& r = d.request;
    r.broker = selected_broker();
    r.account = selected_account();
    r.instrument = instrument();
    if (form_->contract()) r.contract = *form_->contract();
    r.side = side;
    r.quantity = qty_->value();
    r.type = is_limit() ? OrderType::Limit : OrderType::Market;
    r.limit_price = is_limit() ? price_->value() : kNaN;
    r.tif = market::Tif::Day;
    return d;
}

void QuickTradePanel::refresh() {
    if (styling_ || !status_) return;
    watch_positions();
    const bool have = loaded();
    for (QWidget* w : {static_cast<QWidget*>(qty_), static_cast<QWidget*>(qty_down_), static_cast<QWidget*>(qty_up_),
                       static_cast<QWidget*>(limit_btn_), static_cast<QWidget*>(market_btn_), static_cast<QWidget*>(mode_box_)})
        w->setEnabled(have);
    const auto caps = svc_ && svc_->router(selected_broker()) ? svc_->router(selected_broker())->capabilities() : market::BrokerCapabilities{};
    market_btn_->setEnabled(have && caps.order_types.contains(OrderType::Market));
    const bool price_on = have && is_limit();
    for (QWidget* w : {static_cast<QWidget*>(price_), static_cast<QWidget*>(price_down_), static_cast<QWidget*>(price_up_),
                       static_cast<QWidget*>(mode_box_)})
        w->setEnabled(price_on);
    price_down_->setEnabled(price_on && price_->can_step(-1));
    qty_down_->setEnabled(have && qty_->value() > qty_->minimum());
    // A followed price that isn't live is greyed (it stays editable: a typed price lifts the rule). On the box's own line
    // edit: the panel's stylesheet keeps a palette set on the spin box from reaching it.
    if (auto* edit = price_->findChild<QLineEdit*>()) {
        QPalette pp = edit->palette();
        const QColor normal = palette().color(QPalette::Text);
        const QColor grey = mix_colour(palette().color(QPalette::Base), palette().color(QPalette::Text), 0.45);
        const QColor want = price_live() ? normal : grey;
        if (pp.color(QPalette::Active, QPalette::Text) != want) {
            pp.setColor(QPalette::Active, QPalette::Text, want);
            pp.setColor(QPalette::Inactive, QPalette::Text, want);
            edit->setPalette(pp);
        }
    }
    if (!have) {
        contract_->setText("<span>—</span>");
        contract_->setToolTip({});
    }
    refresh_tpsl();
    sync_underlying_quote();
    refresh_quote();
    refresh_expiry();
    refresh_badge();
    refresh_held();
    refresh_cost();
    revalidate();
    tpsl_fault_style();
    update_buttons();
    update_status();
    fit_width();
}

bool QuickTradePanel::eventFilter(QObject* o, QEvent* e) {
    if (e->type() == QEvent::Wheel)
        if (auto* w = qobject_cast<QWidget*>(o); w && !w->hasFocus()) {
            e->ignore();
            return true;  // not focused: the wheel changes nothing
        }
    return QFrame::eventFilter(o, e);
}

void QuickTradePanel::revalidate() {
    buy_issues_.clear();
    sell_issues_.clear();
    if (svc_ && loaded() && have_account() && form_->contract() && tpsl_on()) {
        // TP / SL: the buy is the bracket, checked whole; SELL is off (a bracket buys to open).
        buy_issues_ = svc_->validate_bracket(bracket_draft(), acks_bracket_);
    } else if (svc_ && loaded() && have_account() && form_->contract()) {
        buy_issues_ = svc_->validate(draft(Side::Buy), acks_buy_);
        // A sell is validated only once the sell rule allows it: a sell the rule refuses would only bring the uncovered-short
        // warnings, which Quick Trade never offers to acknowledge (decision 0017, Q-A).
        if (sell_problem(qty_->value()).isEmpty()) sell_issues_ = svc_->validate(draft(Side::Sell), acks_sell_);
    }
    // Acknowledgements only count for warnings still shown, each for its own side.
    QSet<QString> warnings;  // ack keys
    for (const Side side : {Side::Buy, Side::Sell}) {
        QSet<QString> codes;
        for (const auto& i : issues(side))
            if (i.level == Issue::Warning) {
                codes.insert(i.code);
                warnings.insert(ack_key(side, i.code));
            }
        acks(side).intersect(codes);
    }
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
    for (const Side side : {Side::Buy, Side::Sell})
        for (const auto& i : issues(side)) {
            if (i.level != Issue::Warning) continue;
            const QString key = ack_key(side, i.code);
            QCheckBox* box = ack_boxes_.value(key);
            if (!box) {
                const bool sell = side == Side::Sell;
                box = new QCheckBox(i.code == "duplicate" ? (sell ? "Sell again" : "Buy again") : (sell ? "Acknowledge for the sell" : "Acknowledge for the buy"),
                                    status_frame_);
                box->setObjectName("ack:" + key);
                connect(box, &QCheckBox::toggled, this, [this, side, code = i.code](bool on) {
                    if (on) acks(side).insert(code);
                    else acks(side).remove(code);
                    QTimer::singleShot(0, this, [this] { refresh(); });
                });
                ack_boxes_.insert(key, box);
                ack_layout_->addWidget(box);
                box->setVisible(false);  // update_status shows it while it is the line's content
            }
            if (box->toolTip() != i.text) box->setToolTip(i.text);
            if (box->isChecked() != acks(side).contains(i.code)) {
                const QSignalBlocker block(box);
                box->setChecked(acks(side).contains(i.code));
            }
        }
}

void QuickTradePanel::watch_positions() {
    const QString b = have_account() ? selected_broker() : QString();
    if (b == positions_broker_) return;
    positions_broker_ = b;
    positions_sub_ = {};
    if (!ctx_.hub || b.isEmpty()) return;
    // The service reads the hub's last list, which is the new one by the time this runs.
    positions_sub_ = ctx_.hub->subscribe(market::PositionsTopic{b}, this, [this](const market::PositionList&) {
        if (isVisible()) refresh();
    });
}

bool QuickTradePanel::can_send(Side side, QString* why) const {
    auto say = [why](const QString& w) {
        if (why) *why = w;
        return false;
    };
    if (!svc_ || !loaded()) return say({});
    if (sending()) return say("A confirmation is open.");
    if (!have_account()) return say("Choose an account.");
    if (form_->finding() || !form_->contract() || !form_->contract_message().isEmpty()) return say(form_->contract_message());
    if (tpsl_on()) {
        if (side == Side::Sell) return say("TP / SL is for buys. Turn it off to sell.");
        if (basis_ == TpslBasis::Stock) {
            if (und_form_->finding()) return say(QString("Looking up %1 at the broker…").arg(underlying_.code));
            if (!und_form_->contract() || !und_form_->contract_message().isEmpty())
                return say(und_form_->contract_message().isEmpty() ? QString("%1 isn't known at the broker yet.").arg(underlying_.code)
                                                                   : und_form_->contract_message());
        }
        if (const QString p = levels_problem(); !p.isEmpty()) return say(p);
    }
    if (is_limit() && following_) {
        const Millis fresh = svc_->freshness_ms();
        if (const QString p = follow_problem(form_->quote(), mode_, wall_now(), fresh); !p.isEmpty()) return say(p + ": the price isn't live.");
    }
    if (side == Side::Sell)
        if (const QString p = sell_problem(qty_->value()); !p.isEmpty()) return say(p);
    const auto& list = issues(side);
    if (orders::blocks(list, acks(side))) {
        for (const auto& i : list)
            if (i.level == Issue::Refusal || (i.level == Issue::Warning && !acks(side).contains(i.code))) return say(i.text);
        return say({});
    }
    return true;
}

bool QuickTradePanel::commit_typed() {
    // Text the box doesn't accept as it stands would revert to the old value on commit: refused, not sent as the old value.
    // (An off-ladder price is accepted here and refused by validate as price.tick: the box never snaps it.)
    auto commit = [](QAbstractSpinBox* box) {
        QString text = box->text();
        int pos = 0;
        const bool takes = box->validate(text, pos) == QValidator::Acceptable;
        box->interpretText();  // emits valueChanged if the typed text was new: the panel re-validates
        return takes;
    };
    const bool qty_ok = commit(qty_);
    const bool price_ok = !is_limit() || commit(price_);
    bool levels_ok = true;
    if (tpsl_on())
        for (auto* b : {tp_box_, sl_box_}) levels_ok = commit(b) && levels_ok;
    return qty_ok && price_ok && levels_ok;
}

QString QuickTradePanel::sell_problem(double qty, bool* quiet) const {
    if (quiet) *quiet = false;
    auto hush = [quiet](const QString& why) {
        if (quiet) *quiet = true;
        return why;
    };
    if (!svc_ || !loaded() || !have_account()) return hush("Sell is off: nothing loaded.");
    const QString b = selected_broker(), a = selected_account(), sym = instrument().code;
    // 1. A complete list for this connection: one from before a reconnect never counts (positions_complete checks the
    // router's connection generation), so after a reconnect Sell waits for the new list.
    const auto pos = svc_->positions_complete(b) ? svc_->position(b, a, sym) : std::nullopt;
    if (!pos) return "Sell is off: positions loading.";
    // 2. Long only. available_to_close works on the absolute position, so a short would otherwise look sellable.
    if (*pos < -1e-9) return "Sell is off: the position is short. Quick Trade sells only what is held.";
    if (*pos < 1e-9) return hush("Sell is off: nothing held.");
    // 3. Whole contracts, within what isn't already in sell orders (working, pending, Unknown, or filled after the list).
    const double held = *pos;
    const double available = std::floor(svc_->available_to_close(b, a, sym) + 1e-9);
    const auto n = [](double v) { return QLocale().toString(v, 'g', 10); };
    if (!(qty > 0)) return hush("Sell is off: enter a quantity.");
    if (qty > held + 1e-9) return QString("Sell is off: qty %1 is more than the %2 you hold.").arg(n(qty), n(held));
    if (qty > available + 1e-9) {
        // Held back: working, pending and Unknown sells, and sells filled after the position list (available_to_close); the
        // bracket exits' part said as TP/SL (QB3).
        const double working = held - available;
        const double exits = std::min(svc_->bracket_exits_holding(b, a, sym), std::max(working, 0.0));
        const double other = working - exits;
        QStringList parts{QString("%1 held").arg(n(held))};
        if (exits > 1e-9) parts << QString("%1 in TP/SL").arg(n(exits));
        if (other > 1e-9 || exits <= 1e-9) parts << QString("%1 in other sells").arg(n(other));
        return QString("Sell is off: %1 available (%2).").arg(n(available), parts.join(", "));
    }
    return {};
}

void QuickTradePanel::abandon_if_changed(const QString& why) {
    if (!sending()) return;
    const QString key = account_->currentData().toString() + "|" + QString::number(instrument().id);
    if (key != sending_key_) abandon_sending(why);
}

bool QuickTradePanel::sending() const { return form_->sending() || bracket_dialog_; }

void QuickTradePanel::abandon_sending(const QString& why) {
    if (form_->sending()) form_->abandon(why);
    if (bracket_dialog_) {
        bracket_abandoned_ = why.isEmpty() ? QString("Nothing was transmitted.") : why;
        bracket_dialog_->reject();
    }
}

// One press, one order: the draft is built now, from what the panel shows now, and the form core submits the Confirmation
// it got for it (docs/quick-trade-plan.md, "Freezing the order"). The panel keeps following the quote while the dialog is
// open; that changes the panel, not the order.
void QuickTradePanel::send(Side side) {
    if (!can_send(side)) {
        refresh();  // a button that was on until now: it goes off, and the line says why
        return;
    }
    // Text typed in the quantity or price box that the box hasn't taken yet (keyboard tracking is off, and a click on BUY
    // or SELL takes no focus, so nothing has committed it): take it now, so the order is what the boxes show. Text the box
    // can't take as it stands (it would revert or change it) sends nothing: the owner checks the box and presses again.
    if (!commit_typed()) {
        transient_ = "The quantity or the price as typed isn't valid, so nothing was sent. Check it and press again.";
        transient_kind_ = Kind::Err;
        refresh();
        return;
    }
    // The followed price at the press: the box can trail the quote by the panel's throttle (and never moves while the
    // quote isn't live), so it takes the followed price of the quote now. That is the price confirmed: the dialog shows it,
    // and the panel shows it behind the dialog. Never an older followed price.
    follow_price();
    refresh();  // the buttons and the issues for that price
    if (!can_send(side)) {
        refresh();
        return;
    }
    const orders::Draft d = draft(side);
    const QString key = account_->currentData().toString() + "|" + QString::number(instrument().id);
    sending_key_ = key;
    form_->on_confirm_dialog = on_confirm_dialog;
    // After the dialog, immediately before submit: still the account and contract confirmed (a backstop to abandon()).
    auto last_check = [this, key, side, qty = d.request.quantity]() -> QString {
        if (account_->currentData().toString() + "|" + QString::number(instrument().id) != key || !have_account())
            return "The account or the contract changed while the confirmation was open. Nothing was transmitted.";
        // The sell rule again, for the quantity confirmed: a sell placed elsewhere, a fill or a reconnect while the dialog
        // was open can leave less to sell (docs/quick-trade-plan.md, "The sell rule").
        if (side == Side::Sell)
            if (const QString p = sell_problem(qty); !p.isEmpty()) return p + " Nothing was transmitted.";
        return {};
    };
    // A sell must be confirmed as a close (condition 5). submit() refuses it later if it would no longer be one.
    auto ready = [side](const orders::Confirmation& c) -> QString {
        if (side == Side::Sell && c.draft.request.effect != market::PositionEffect::Close)
            return "Sell is off: the broker's position doesn't cover this sell. Nothing was transmitted.";
        return {};
    };
    QPointer<QuickTradePanel> self(this);
    const auto res = form_->send(d, acks(side), this, ready, last_check);
    if (!self) return;  // the panel went away while the dialog was open (form_->send sent nothing)
    sending_key_.clear();
    using Outcome = OrderFormCore::Outcome;
    switch (res.outcome) {
    case Outcome::NotReady:
        transient_ = res.message.isEmpty() ? OrderFormCore::not_ready_text(res.issues, acks(side)) : res.message;
        transient_kind_ = Kind::Err;
        break;
    case Outcome::Cancelled:
        transient_ = "Not sent.";
        transient_kind_ = Kind::Info;
        break;
    case Outcome::Expired:
        transient_ = "The confirmation expired. Nothing was transmitted.";
        transient_kind_ = Kind::Info;
        break;
    case Outcome::Abandoned:  // the account or the contract changed under the dialog: said first, above "Choose an account"
        transient_ = res.message;
        transient_kind_ = Kind::Err;
        break;
    case Outcome::Refused:
        transient_ = res.message;
        transient_kind_ = Kind::Err;
        break;
    case Outcome::Sent:
        last_ref_ = res.order_ref;
        // As the ticket: the next order needs a quantity entered, so a second click can't repeat this one.
        loading_ = true;
        qty_->setValue(0);
        loading_ = false;
        clear_acks();
        transient_ = "Order sent. Follow it in the Orders panel.";
        transient_kind_ = Kind::Ok;
        break;
    }
    refresh();
}

void QuickTradePanel::refresh_quote() {
    if (!loaded()) {
        quote_->setText("Click a call or a put in the chain");
        return;
    }
    const auto q = form_->quote();
    if (!q || (!std::isfinite(q->bid) && !std::isfinite(q->ask))) {
        quote_->setText("No quote yet");
        return;
    }
    QString t = QString("Bid %1 · Ask %2").arg(fmt::price_text(q->bid), fmt::price_text(q->ask));
    if (q->delayed) t += " · DELAYED";
    // TP / SL: the underlying's price too, which Stock price's levels and the ≈ estimates are against.
    if (tpsl_on() && underlying_.valid()) {
        const auto s = snapshot();
        if (std::isfinite(s.und)) t += QString(" · %1 %2").arg(underlying_.code, fmt::price_text(s.und));
    }
    quote_->setText(t);
}

void QuickTradePanel::refresh_expiry() {
    const bool have = loaded();
    const QDate e = have ? instrument().expiry : QDate();
    expiry_->setText(e.isValid() ? QLocale(QLocale::English).toString(e, "d MMM yyyy") : QString());
    expiry_highlight_ = have && e.isValid() && chain_expiry_.isValid() && chain_expiry_ != e;
    const auto t = order_tones(palette());
    const QColor muted = mix_colour(palette().color(QPalette::Window), palette().color(QPalette::WindowText), 0.62);
    const QString css = expiry_highlight_ ? QString("color: %1; font-weight: bold;").arg(t.warn.name()) : QString("color: %1;").arg(muted.name());
    if (expiry_->styleSheet() != css) expiry_->setStyleSheet(css);
    expiry_->setToolTip(expiry_highlight_ ? QString("The chain is showing %1; this contract expires %2")
                                                .arg(QLocale(QLocale::English).toString(chain_expiry_, "d MMM yyyy"), expiry_->text())
                                          : QString());
}

void QuickTradePanel::refresh_badge() {
    const bool have = have_account() && svc_;
    const auto paper = have ? svc_->paper_of(selected_broker(), selected_account()) : market::PaperFlag::Unknown;
    QColor c = mix_colour(palette().color(QPalette::Window), palette().color(QPalette::WindowText), 0.4);
    if (paper == market::PaperFlag::Paper) c = kPaperColour;
    else if (paper == market::PaperFlag::Live) c = kLiveColour;
    badge_->setVisible(have);
    badge_->setText(paper_text(paper));
    const QString css = QString("background: %1;").arg(c.name());
    if (badge_->styleSheet() != css) badge_->setStyleSheet(css);
    const bool live = have && paper == market::PaperFlag::Live;
    if (live != live_) {
        live_ = live;
        update();
    }
}

void QuickTradePanel::refresh_held() {
    if (!loaded() || !have_account() || !svc_) {
        held_->setText("—");
        return;
    }
    const auto pos = svc_->position(selected_broker(), selected_account(), instrument().code);
    if (!pos) {
        held_->setText("Positions loading");
        return;
    }
    const double p = *pos;
    if (std::fabs(p) < 1e-9) held_->setText(contracts_text(0));
    else if (p < 0) held_->setText(QString("%1 short").arg(QLocale().toString(-p, 'g', 10)));
    else {
        // QB3: what the bracket exits hold, each bracket once at its larger exit (never position − available, which also
        // holds other sells and fills the positions haven't caught up with), then the other sells.
        const auto n = [](double v) { return QLocale().toString(v, 'g', 10); };
        const QString b = selected_broker(), a = selected_account(), sym = instrument().code;
        const double working = p - svc_->available_to_close(b, a, sym);
        const double exits = std::min(svc_->bracket_exits_holding(b, a, sym), std::max(working, 0.0));
        const double other = working - exits;
        if (exits > 1e-9)
            held_->setText(other > 1e-9 ? QString("%1 · %2 in TP/SL · %3 in other sells").arg(contracts_text(p), n(exits), n(other))
                                        : QString("%1 · %2 in TP/SL").arg(contracts_text(p), n(exits)));
        else held_->setText(working > 1e-9 ? QString("%1 · %2 in other sells").arg(n(p), n(working)) : contracts_text(p));
    }
}

void QuickTradePanel::refresh_cost() {
    double held = 0;
    if (loaded() && have_account() && svc_)
        if (const auto pos = svc_->position(selected_broker(), selected_account(), instrument().code)) held = *pos;
    cost_cap_->setText(held > 0 ? "Est. value" : "Est. cost");
    if (!loaded()) {
        cost_->setText("—");
        return;
    }
    double price = kNaN;
    if (is_limit()) {
        if (price_->value() > 0) price = price_->value();
    } else if (svc_) {
        price = svc_->estimate_price(instrument(), held > 0 ? Side::Sell : Side::Buy).value_or(kNaN);  // a value: the bid
    }
    const double v = std::isfinite(price) ? qty_->value() * price * form_->multiplier() : kNaN;
    cost_->setText(std::isfinite(v) ? fmt::money(v) : QString("—"));
}

void QuickTradePanel::update_buttons() {
    QString why;
    const bool buy = can_send(Side::Buy, &why);
    buy_bracket_shown_ = tpsl_on();
    buy_->setText(buy_bracket_shown_ ? "BUY + TP/SL" : "BUY");
    buy_->setEnabled(buy);
    buy_->setToolTip(buy ? QString() : why);
    why.clear();
    const bool sell = can_send(Side::Sell, &why);
    sell_->setEnabled(sell);
    sell_->setToolTip(sell ? QString() : why);
}

// The one status line, highest priority first: an error outcome; nothing loaded; the contract lookup; no account; a
// followed price that isn't live; a warning to acknowledge (its box under it); an outcome; trading off for the account
// (a link to Settings → Trading); another refusal; a notice worth seeing (a wide spread, a limit through the market); why
// Sell is off. While both sides are validated (SELL's rule allows it), a warning or refusal for one side only names it.
void QuickTradePanel::update_status() {
    QString text, html;
    Kind kind = Kind::None;
    bool show_acks = false;
    const Millis fresh = svc_ ? svc_->freshness_ms() : 15000;
    const QString follow_issue = following_ && is_limit() && loaded() ? follow_problem(form_->quote(), mode_, wall_now(), fresh) : QString();
    QStringList warnings;
    QString refusal, notice;
    bool account_off = false;
    bool sell_quiet = true;
    QString sell_off = loaded() && have_account() ? sell_problem(qty_->value(), &sell_quiet) : QString();
    // Both sides are in play while the sell rule allows a sell (its draft is validated too): then an issue only one side
    // has says which, since the other button can be on (a close skips the limits, so a buy can be over one alone). With
    // TP / SL on, only the bracket's buy is.
    const bool tpsl = tpsl_on();
    const bool both = !tpsl && loaded() && have_account() && sell_off.isEmpty();
    if (sell_quiet || tpsl) sell_off.clear();
    // The text for an issue: named by side while both sides are in play and the other side doesn't have it too.
    auto sided = [&](Side side, const Issue& i) {
        if (!both) return i.text;
        for (const auto& o : issues(side == Side::Buy ? Side::Sell : Side::Buy))
            if (o.level == i.level && o.text == i.text) return i.text;
        return (side == Side::Buy ? QString("Buy: ") : QString("Sell: ")) + i.text;
    };
    bool acked_all = true;  // every warning shown is acknowledged
    for (const Side side : {Side::Buy, Side::Sell})
        for (const auto& i : issues(side)) {
            const QString t = sided(side, i);
            if (i.level == Issue::Warning && !acks(side).contains(i.code)) acked_all = false;
            if (i.level == Issue::Warning && !warnings.contains(t)) warnings << t;
            if (i.level == Issue::Refusal && i.code == "account.off") account_off = true;
            if (i.level == Issue::Refusal && refusal.isEmpty()) refusal = t;
            if (i.level == Issue::Notice && notice.isEmpty() && (i.highlight || i.code == "price.through")) notice = t;
        }
    if (!transient_.isEmpty() && transient_kind_ == Kind::Err) {
        text = transient_;
        kind = Kind::Err;
    } else if (!loaded()) {
        text = transient_;
        kind = transient_kind_;
    } else if (form_->finding()) {
        text = "Finding the contract at the broker…";
        kind = Kind::Info;
    } else if (!form_->contract_message().isEmpty()) {
        text = form_->contract_message();
        kind = Kind::Err;
    } else if (!have_account()) {
        text = account_lost_ ? QString("Choose an account: the one chosen is no longer available.") : QString("No trading account is connected.");
        kind = Kind::Warn;
    } else if (tpsl && !convert_fail_.isEmpty() && refusal.isEmpty()) {  // a basis change the panel couldn't make: said at once
        text = convert_fail_;
        kind = Kind::Warn;
    } else if (!follow_issue.isEmpty()) {
        text = (follow_issue.endsWith("not live") ? follow_issue + "." : follow_issue + ": the price isn't live.") +
               " Type a price to use your own.";
        kind = Kind::Warn;
    } else if (tpsl && basis_ == TpslBasis::Stock && und_form_->finding()) {
        text = QString("Looking up %1 at %2…").arg(underlying_.code, broker_name());
        kind = Kind::Info;
    } else if (tpsl && basis_ == TpslBasis::Stock && !und_form_->contract_message().isEmpty()) {
        text = und_form_->contract_message();
        kind = Kind::Err;
    } else if (tpsl && !levels_problem().isEmpty()) {
        text = levels_problem();
        kind = Kind::Warn;
    } else if (!warnings.isEmpty() && !(tpsl && (acked_all || !transient_.isEmpty()))) {
        // With TP / SL on, a premium bracket always has a warning (the stop's quote): once ticked it gives way to the rest of
        // the line, its box staying under it; an outcome (sent, not sent) shows above it until a field changes.
        text = warnings.join("\n");
        kind = Kind::Warn;
        show_acks = true;
    } else if (!transient_.isEmpty()) {
        text = transient_;
        kind = transient_kind_;
    } else if (account_off) {
        text = "Trading not enabled for this account";
        html = QString("<a href=\"trading\">%1</a>").arg(text);
        kind = Kind::Warn;
    } else if (!refusal.isEmpty()) {
        text = refusal;
        kind = Kind::Err;
    } else if (!notice.isEmpty()) {
        text = notice;
        kind = Kind::Warn;
    } else if (!sell_off.isEmpty()) {  // below the notices: SELL's tooltip says it too
        text = sell_off;
        kind = Kind::Info;
    } else if (tpsl) {  // the bracket's risk and reward
        text = risk_reward_text();
        kind = Kind::None;
    }
    // With TP / SL on, the bracket's warning boxes show whenever there are warnings, whatever the line says: ticked, to be
    // unticked; not ticked, to be ticked under an outcome or a message that outranks them.
    if (tpsl && !warnings.isEmpty()) show_acks = true;
    for (auto* box : ack_boxes_) box->setVisible(show_acks);
    status_plain_ = text;
    if (html.isEmpty()) html = text.toHtmlEscaped().replace("\n", "<br>");
    if (status_->text() != html) status_->setText(html);
    const auto t = order_tones(palette());
    QColor fg = palette().color(QPalette::WindowText);
    switch (kind) {
    case Kind::Ok: fg = t.ok; break;
    case Kind::Warn: fg = t.warn; break;
    case Kind::Err: fg = t.sell; break;
    case Kind::Info: fg = mix_colour(palette().color(QPalette::Window), fg, 0.7); break;
    case Kind::None: break;
    }
    const QString css = QString("QLabel { color: %1; }").arg(fg.name());
    if (css != status_style_) {
        status_style_ = css;
        status_frame_->setStyleSheet(css);
    }
}

// ================================================================ TP / SL (docs/quick-trade-tpsl-plan.md QB3, decision 0020)

QString QuickTradePanel::broker_name() const {
    const QString b = selected_broker();
    if (ctx_.brokers)
        if (const auto* e = ctx_.brokers->entry(b)) return e->name;
    return b.isEmpty() ? QString("the broker") : b;
}

bool QuickTradePanel::basis_offered(TpslBasis b, QString* why) const {
    auto no = [why](const QString& w) {
        if (why) *why = w;
        return false;
    };
    if (!svc_ || !have_account()) return no("choose an account");
    const auto* r = svc_->router(selected_broker());
    if (!r) return no("no broker");
    const auto caps = r->capabilities();
    if (!caps.options) return no("not on this broker");
    if (b == TpslBasis::Premium) {
        if (!caps.option_bracket_modes.contains(market::OptionBracketMode::Premium)) return no("not on this broker");
        if (caps.premium_option_brackets_paper_only && svc_->paper_of(selected_broker(), selected_account()) != market::PaperFlag::Paper)
            return no("paper only for now");
        return true;
    }
    // Stock price: B10's exits, held by the broker as conditions on the underlying's price.
    if (!caps.conditional_exits || !caps.option_bracket_modes.contains(market::OptionBracketMode::Underlying)) return no("IB only");
    if (loaded() && !underlying_.valid()) return no("no underlying");
    return true;
}

bool QuickTradePanel::tpsl_on() const { return tpsl_wanted_ && basis_offered(basis_); }

void QuickTradePanel::set_tpsl(bool on) {
    if (on == tpsl_wanted_) {
        refresh();
        return;
    }
    tpsl_wanted_ = on;
    acks_bracket_.clear();  // a tick belongs to what it was given for: the bracket's, and the plain buy's and sell's
    acks_buy_.clear();
    acks_sell_.clear();
    transient_.clear();
    transient_kind_ = Kind::None;
    convert_fail_.clear();
    if (on) retry_underlying_lookup();
    Q_EMIT tpsl_changed();
    refresh();
}

void QuickTradePanel::sync_basis() {
    // A basis the account's broker doesn't offer falls back to the other one, when that one is (T3); the owner's choice is
    // kept for an account that offers it.
    TpslBasis b = basis_wanted_;
    const TpslBasis other = b == TpslBasis::Premium ? TpslBasis::Stock : TpslBasis::Premium;
    if (!basis_offered(b) && basis_offered(other)) b = other;
    if (b == basis_) return;
    basis_ = b;
    reset_rows();
    acks_bracket_.clear();
}

void QuickTradePanel::reset_rows() {
    tp_ = sl_ = Row{};
    kept_ = Kept{};
}

QJsonObject QuickTradePanel::tpsl_state() const {
    QJsonObject o;
    o["on"] = tpsl_wanted_;
    o["basis"] = basis_wanted_ == TpslBasis::Stock ? "stock" : "option";
    return o;
}

void QuickTradePanel::restore_tpsl(const QJsonObject& o) {
    tpsl_wanted_ = o.value("on").toBool(false);
    basis_wanted_ = o.value("basis").toString() == "stock" ? TpslBasis::Stock : TpslBasis::Premium;
    basis_ = basis_wanted_;
    reset_rows();
    acks_bracket_.clear();
    convert_fail_.clear();
    refresh();
}

const market::TickLadder& QuickTradePanel::option_ladder() const {
    static const market::TickLadder none;
    return form_->contract() ? form_->contract()->ladder : none;
}

double QuickTradePanel::premium_on_ladder(double v) const {
    if (!std::isfinite(v)) return kNaN;
    const auto& l = option_ladder();
    const double tick = l.tiers.isEmpty() ? 0.01 : l.increment_at(0);
    const double p = snap_price(v, l);
    return p > tick / 2 ? p : tick;  // never zero or below: one tick above it
}

double QuickTradePanel::entry_ref() const {
    if (is_limit()) return price_->value() > 0 ? price_->value() : kNaN;
    const auto q = form_->quote();
    return q && market::valid_price(q->ask) ? q->ask : kNaN;  // a market entry is reckoned at the ask
}

QuickTradePanel::Snapshot QuickTradePanel::snapshot() const {
    Snapshot s;
    if (!loaded()) return s;
    // Each mid only from a live two-sided quote, as a followed price (follow_problem): an estimate from a stale, delayed
    // or snapshot quote would show levels and a loss the market no longer gives.
    const Millis fresh = svc_ ? svc_->freshness_ms() : 15000;
    auto mid_of = [fresh](const std::optional<market::MarketQuote>& q, QString* issue) {
        if (!q) return kNaN;
        if (const QString p = follow_problem(q, Follow::Mid, wall_now(), fresh); !p.isEmpty()) {
            *issue = p.left(1).toLower() + p.mid(1);
            return kNaN;
        }
        return (q->bid + q->ask) / 2;
    };
    if (svc_ && underlying_.valid()) s.und = mid_of(svc_->quote(underlying_), &s.und_issue);
    s.mid = mid_of(form_->quote(), &s.mid_issue);
    const Instrument& in = instrument();
    if (ctx_.calendar && in.expiry.isValid())
        s.years = std::max(ctx_.calendar->years_to_expiry(in.expiry, wall_now()), 1.0 / (365.0 * 24 * 60));
    s.rate = hub::risk_free_rate(ctx_.hub ? ctx_.hub->last(hub::OptionModelTopic{}) : std::nullopt);
    if (const auto iv = option_iv(s.und, in.strike, s.years, s.rate, in.right.toUpper() == QChar('C'), s.mid)) s.iv = *iv;
    return s;
}

QString QuickTradePanel::snapshot_problem(const Snapshot& s) const {
    const QString sym = underlying_.code.isEmpty() ? QString("the underlying") : underlying_.code;
    if (!s.mid_issue.isEmpty()) return QString("No estimate for %1 from the option's quote: %2.").arg(sym, s.mid_issue);
    if (!std::isfinite(s.mid)) return QString("No estimate for %1: no option quote.").arg(sym);
    if (!s.und_issue.isEmpty()) return QString("No estimate for %1 from its quote: %2.").arg(sym, s.und_issue);
    if (!std::isfinite(s.und)) return QString("No estimate for %1: no %1 quote.").arg(sym);
    if (!std::isfinite(s.years)) return QString("No estimate for %1: no time to expiry.").arg(sym);
    if (!s.ok()) return QString("No estimate for %1: the option's price gives no volatility.").arg(sym);
    return {};
}

double QuickTradePanel::follow_value(bool tp, const Snapshot& s) const {
    // The starting levels (T1): a premium the set percent above or below the entry, on the option's ticks; for Stock price
    // the underlying's level at which the option's ≈ price is that premium, on the trigger grid.
    const double e = entry_ref();
    if (!(e > 0)) return kNaN;
    const double premium = premium_on_ladder(tp ? e * (1 + tpsl_defaults_.tp_pct / 100.0) : e * (1 - tpsl_defaults_.sl_pct / 100.0));
    if (basis_ == TpslBasis::Premium) return premium;
    if (!s.ok()) return kNaN;
    const Instrument& in = instrument();
    const auto level = option_level_for(premium, in.strike, s.years, s.rate, in.right.toUpper() == QChar('C'), s.iv);
    return level ? market::snap_trigger(*level) : kNaN;
}

double QuickTradePanel::row_value(bool tp, const Snapshot& s) const {
    const Row& r = tp ? tp_ : sl_;
    return r.typed ? r.value : follow_value(tp, s);
}

double QuickTradePanel::tp_level() const { return row_value(true, snapshot()); }
double QuickTradePanel::sl_level() const { return row_value(false, snapshot()); }

QString QuickTradePanel::levels_problem() const {
    if (!tpsl_on() || !loaded()) return {};
    const auto s = snapshot();
    if (std::isfinite(row_value(true, s)) && std::isfinite(row_value(false, s))) return {};
    if (!(entry_ref() > 0)) return is_limit() ? QString("Enter a price for the take profit and stop loss to start from.")
                                              : QString("No ask for the take profit and stop loss to start from.");
    if (basis_ == TpslBasis::Stock && !s.ok()) return snapshot_problem(s);
    const QString sym = underlying_.code.isEmpty() ? QString("the underlying") : underlying_.code;
    return QString("No %1 level gives the option those prices. Type the levels.").arg(sym);
}

void QuickTradePanel::row_edited(bool tp) {
    Row& r = tp ? tp_ : sl_;
    r.typed = true;  // this row stops following; the other keeps following
    r.value = (tp ? tp_box_ : sl_box_)->value();  // 0 too: the service refuses it, and the box turns red
    kept_ = Kept{};  // an edit: switching back converts again
    transient_.clear();
    transient_kind_ = Kind::None;
    convert_fail_.clear();
    refresh();
}

bool QuickTradePanel::choose_basis(TpslBasis to) {
    auto stay = [this](const QString& why, bool quote = false) {
        convert_fail_ = why;
        convert_fail_quote_ = quote;
        refresh();  // the dropdown shows the basis kept
        return false;
    };
    QString why;
    if (!basis_offered(to, &why)) return stay(QString("%1 isn't offered here: %2.").arg(to == TpslBasis::Stock ? "Stock price" : "Option price", why));
    convert_fail_.clear();
    if (to == basis_) {
        const bool changed = basis_wanted_ != to;
        basis_wanted_ = to;
        retry_underlying_lookup();
        if (changed) Q_EMIT tpsl_changed();
        refresh();
        return true;
    }
    const Snapshot s = snapshot();
    const Instrument& in = instrument();
    const bool call = in.right.toUpper() == QChar('C');
    Row ntp, nsl;
    // Switching back with nothing typed since and the same snapshot: the levels as they were, never drifted by rounding.
    if (kept_.valid && kept_.basis == to && tp_ == kept_.tp_after && sl_ == kept_.sl_after && kept_.und == s.und && kept_.mid == s.mid) {
        ntp = kept_.tp;
        nsl = kept_.sl;
    } else if (loaded()) {
        // T2: one snapshot converts both rows. A following row keeps following (its level comes from the same estimate); a
        // typed one is converted and snapped to the other grid. Either failing keeps the basis and both levels. With
        // nothing typed there is nothing to convert: the basis changes, and following Stock price rows have no level (BUY
        // off, the line saying why) until the quotes are live.
        const bool convert = (tp_.typed && std::isfinite(tp_.value)) || (sl_.typed && std::isfinite(sl_.value));
        if (convert && !s.ok()) return stay(snapshot_problem(s), true);
        for (const bool tp : {true, false}) {
            const Row& from = tp ? tp_ : sl_;
            Row& out = tp ? ntp : nsl;
            if (!from.typed || !std::isfinite(from.value)) continue;
            out.typed = true;
            if (to == TpslBasis::Stock) {
                const auto level = option_level_for(from.value, in.strike, s.years, s.rate, call, s.iv);
                if (!level)
                    return stay(QString("No %1 level gives the option %2: the levels stay as they are.")
                                    .arg(underlying_.code, fmt::price_text(from.value)));
                out.value = market::snap_trigger(*level);
            } else {
                const double p = option_estimate(from.value, in.strike, s.years, s.rate, call, s.iv);
                if (!std::isfinite(p))
                    return stay(QString("No option price at %1 %2: the levels stay as they are.")
                                    .arg(underlying_.code, fmt::price_text(from.value)));
                out.value = premium_on_ladder(p);
            }
        }
    }
    Kept k;
    k.valid = loaded();
    k.basis = basis_;
    k.tp = tp_;
    k.sl = sl_;
    k.tp_after = ntp;
    k.sl_after = nsl;
    k.und = s.und;
    k.mid = s.mid;
    tp_ = ntp;
    sl_ = nsl;
    basis_ = basis_wanted_ = to;
    kept_ = k;
    acks_bracket_.clear();  // a warning ticked for IB-held exits never passes others
    transient_.clear();
    transient_kind_ = Kind::None;
    retry_underlying_lookup();
    Q_EMIT tpsl_changed();
    refresh();
    return true;
}

void QuickTradePanel::sync_underlying_quote() {
    // TP / SL reads the underlying's bid and ask: the levels' estimates, a basis change, and Stock price's check that the
    // broker streams the stock live (OrderService::watched_price, strict and fresh). They are asked for here while the panel
    // shows a contract with TP / SL on, as the option's own are; nothing else on the chain asks for them (its underlying
    // row takes trades only), so without this the stock's quote goes stale and BUY is off.
    const InstrumentId want = isVisible() && loaded() && tpsl_on() && underlying_.valid() ? underlying_.id : 0;
    if (want == und_quote_id_) return;
    und_quote_id_ = want;
    if (!want) {
        und_form_->release_quote();
        return;
    }
    if (und_form_->instrument().id != want) und_form_->set_instrument(underlying_);
    und_form_->watch_quote();
}

void QuickTradePanel::retry_underlying_lookup() {
    // A lookup that failed (the broker briefly away, say) is asked again on the owner's next choice: a contract loaded, the
    // switch turned on, the basis chosen. Never on a refresh: a broker that keeps refusing isn't asked every second.
    if (!und_form_->finding() && !und_form_->contract_message().isEmpty()) und_lookup_key_.clear();
}

void QuickTradePanel::start_underlying_lookup() {
    // Stock price: the underlying's contract at the account's broker, which each exit's condition names. Asked once per
    // broker and underlying; an answer for an older pair is dropped (OrderFormCore::resolve_contract).
    if (!tpsl_on() || basis_ != TpslBasis::Stock || !underlying_.valid() || !have_account()) return;
    const QString key = selected_broker() + "|" + QString::number(underlying_.id);
    const auto* r = svc_ ? svc_->router(selected_broker()) : nullptr;
    const quint64 gen = r ? r->connection_generation() : 0;
    // The same broker and underlying: asked again only after a failure on a new connection.
    if (key == und_lookup_key_ && (gen == und_lookup_gen_ || und_form_->finding() || und_form_->contract_message().isEmpty())) return;
    und_lookup_key_ = key;
    und_lookup_gen_ = gen;
    und_form_->set_instrument(underlying_);
    und_form_->reset_contract();
    und_form_->clear_contract_message();
    und_form_->resolve_contract(selected_broker());
}

void QuickTradePanel::refresh_tpsl() {
    sync_basis();
    const bool have = loaded();
    const bool on = tpsl_on();
    QString why_premium, why_stock;
    const bool premium_ok = basis_offered(TpslBasis::Premium, &why_premium);
    const bool stock_ok = basis_offered(TpslBasis::Stock, &why_stock);
    {
        const QSignalBlocker block(tpsl_switch_);
        tpsl_switch_->setChecked(on);
    }
    tpsl_switch_->setEnabled(have && (premium_ok || stock_ok) && !sending());
    tpsl_switch_->setToolTip(premium_ok || stock_ok ? QString("Attach a take profit and a stop loss to the buy, as one bracket.")
                             : have_account()        ? QString("This broker can't hold a take profit and a stop loss on an option.")
                                                     : QString("Choose an account."));
    // The dropdown: each item enabled only where the account's broker offers it, saying why in a few words where not.
    if (auto* m = qobject_cast<QStandardItemModel*>(basis_box_->model())) {
        for (int i = 0; i < basis_box_->count(); ++i) {
            const auto b = TpslBasis(basis_box_->itemData(i).toInt());
            const bool ok = b == TpslBasis::Premium ? premium_ok : stock_ok;
            const QString base = b == TpslBasis::Premium ? "Option price" : "Stock price";
            const QString text = ok ? base : base + QString::fromUtf8(" · ") + (b == TpslBasis::Premium ? why_premium : why_stock);
            if (auto* item = m->item(i)) {
                item->setEnabled(ok);
                if (item->text() != text) item->setText(text);
            }
        }
        // The list as wide as its longest item, whatever the box's width.
        if (auto* view = basis_box_->view()) view->setMinimumWidth(view->sizeHintForColumn(0) + 2 * view->frameWidth() + 8);
    }
    {
        const QSignalBlocker block(basis_box_);
        basis_box_->setCurrentIndex(basis_box_->findData(int(basis_)));
    }
    basis_box_->setVisible(on);
    basis_box_->setEnabled(have && !sending());
    const bool stock = basis_ == TpslBasis::Stock;
    // Each row widget shown or hidden once, to where it ends: Stock price has "AAA ≥" in place of the step buttons.
    for (QWidget* w : row_widgets_) {
        bool want = on;
        if (w == tp_sym_ || w == sl_sym_) want = on && stock;
        else if (w == tp_down_ || w == tp_up_ || w == sl_down_ || w == sl_up_) want = on && !stock;
        if (w->isHidden() == want) w->setVisible(want);
    }
    if (!on) return;
    // A basis change that failed for want of live quotes says so until they come back.
    if (convert_fail_quote_ && !convert_fail_.isEmpty() && snapshot().ok()) convert_fail_.clear();
    start_underlying_lookup();
    const Instrument& in = instrument();
    const bool call = !have || in.right.toUpper() == QChar('C');
    const QString sym = underlying_.code;
    // Stock price: "AAA ≥" and "AAA ≤" (a put swaps them).
    tp_sym_->setText(sym + (call ? QString::fromUtf8(" ≥") : QString::fromUtf8(" ≤")));
    sl_sym_->setText(sym + (call ? QString::fromUtf8(" ≤") : QString::fromUtf8(" ≥")));
    const Snapshot s = snapshot();
    setting_levels_ = true;
    for (const bool tp : {true, false}) {
        LadderSpinBox* box = tp ? tp_box_ : sl_box_;
        const auto& ladder = stock ? trigger_ladder() : option_ladder();
        if (box->ladder().tiers != ladder.tiers) box->set_ladder(ladder);
        box->setEnabled(have && !sending());
        const Row& r = tp ? tp_ : sl_;
        const double v = r.typed ? r.value : follow_value(tp, s);
        // A following row shows its level now; a typed one what was typed, or what the conversion made of it (never while
        // its box has the focus: text being typed stays).
        const double shown = std::isfinite(v) ? v : 0.0;
        if (std::fabs(box->value() - shown) > 1e-12 && !(r.typed && box->hasFocus())) box->setValue(shown);
        QLabel* note = tp ? tp_note_ : sl_note_;
        QString t;
        if (stock) {
            const double est = std::isfinite(v) && s.ok() ? option_estimate(v, in.strike, s.years, s.rate, call, s.iv) : kNaN;
            t = QString::fromUtf8("≈ ") + (std::isfinite(est) ? fmt::price_text(est) : QString::fromUtf8("—"));
        } else if (const double e = entry_ref(); e > 0 && std::isfinite(v)) {
            const long pct = std::lround((v / e - 1) * 100);
            t = (pct < 0 ? QString::fromUtf8("−") : QString("+")) + QString::number(std::labs(pct)) + "%";
        }
        if (note->text() != t) note->setText(t);
        if (note->property("estimate").toBool() != stock) {  // an estimate is muted, as design C shows it
            note->setProperty("estimate", stock);
            note->style()->unpolish(note);
            note->style()->polish(note);
        }
    }
    // The stop's type, which the row doesn't show: where it comes from and what it does.
    const QString stop_tip = stock ? QString("The stop loss sells the option at market once %1 reaches its level.").arg(sym)
                             : tpsl_defaults_.stop_type == OrderType::StopLimit
                                 ? QString("The stop loss is a stop-limit: once the option's price falls to it, it sells at a limit %1 "
                                           "ticks below (Settings → Trading).").arg(tpsl_defaults_.stop_limit_ticks)
                                 : QString("The stop loss is a stop: once the option's price falls to it, it sells at market "
                                           "(Settings → Trading).");
    for (QWidget* w : {static_cast<QWidget*>(sl_cap_), static_cast<QWidget*>(sl_box_)})
        if (w->toolTip() != stop_tip) w->setToolTip(stop_tip);
    setting_levels_ = false;
    for (auto* b : {tp_down_, sl_down_}) b->setEnabled(have && !sending());
    for (auto* b : {tp_up_, sl_up_}) b->setEnabled(have && !sending());
}

bool QuickTradePanel::row_at_fault(bool tp) const {
    if (!tpsl_on()) return false;
    for (const auto& i : buy_issues_)
        if (i.level == Issue::Refusal) {
            const int rows = fault_rows(i.code);
            if (rows) return (rows & (tp ? 1 : 2)) != 0;
        }
    return false;
}

void QuickTradePanel::tpsl_fault_style() {
    // The box at fault turns red (its text: the panel's stylesheet keeps rules off the spin boxes, as the price box's grey).
    const auto t = order_tones(palette());
    for (const bool tp : {true, false}) {
        auto* edit = (tp ? tp_box_ : sl_box_)->findChild<QLineEdit*>();
        if (!edit) continue;
        const QColor want = row_at_fault(tp) ? t.sell : palette().color(QPalette::Text);
        QPalette pp = edit->palette();
        if (pp.color(QPalette::Active, QPalette::Text) != want) {
            pp.setColor(QPalette::Active, QPalette::Text, want);
            pp.setColor(QPalette::Inactive, QPalette::Text, want);
            edit->setPalette(pp);
        }
    }
}

QString QuickTradePanel::risk_reward_text() const {
    if (!tpsl_on() || !loaded()) return {};
    // Quantity × the contract's multiplier × the move from the entry reference (the limit, or the ask for a market entry).
    // Stock price's figures, and any market entry's, are estimates.
    const double units = qty_->value() * form_->multiplier();
    const double e = entry_ref();
    const auto s = snapshot();
    const Instrument& in = instrument();
    const bool call = in.right.toUpper() == QChar('C');
    auto at = [&](bool tp) {
        const double v = row_value(tp, s);
        if (basis_ == TpslBasis::Premium) return v;
        return std::isfinite(v) && s.ok() ? option_estimate(v, in.strike, s.years, s.rate, call, s.iv) : kNaN;
    };
    const double risk = std::isfinite(e) && units > 0 ? (e - at(false)) * units : kNaN;
    const double reward = std::isfinite(e) && units > 0 ? (at(true) - e) * units : kNaN;
    const QString approx = basis_ == TpslBasis::Stock || !is_limit() ? QString::fromUtf8("≈ ") : QString();
    auto money = [](double v) { return std::isfinite(v) ? fmt::money(v) : QString::fromUtf8("—"); };
    return QString("%1Risk %2 · %1Reward %3").arg(approx, money(risk), money(reward));
}

orders::BracketDraft QuickTradePanel::bracket_draft() const {
    const auto d = draft(Side::Buy);
    OptionBracketEntry e{d.request.broker, d.request.account, d.request.instrument, form_->contract(), d.request.quantity,
                         d.request.type, d.request.limit_price};
    const auto s = snapshot();
    if (basis_ == TpslBasis::Stock) {
        // B10's exits: Market (T5), the trigger method and regular hours from the chart ticket's saved defaults.
        UnderlyingExits x;
        x.underlying = underlying_;
        x.underlying_contract = und_form_->contract();
        x.method = tpsl_defaults_.trigger_method;
        x.regular_hours_only = tpsl_defaults_.trigger_rth;
        x.target_level = row_value(true, s);
        x.stop_level = row_value(false, s);
        x.exit_type = OrderType::Market;
        return option_bracket_draft(e, x);
    }
    // The option's own price: a limit at the target, a stop (or stop-limit) at the stop, the type from Settings → Trading
    // (T4) and a stop-limit's limit the chart's saved ticks below its stop.
    PremiumExits x;
    x.target = row_value(true, s);
    x.stop = row_value(false, s);
    x.stop_type = tpsl_defaults_.stop_type;
    if (x.stop_type == OrderType::StopLimit && std::isfinite(x.stop)) {
        const double l = stop_limit_price(Side::Sell, x.stop, tpsl_defaults_.stop_limit_ticks, option_ladder());
        x.stop_limit = std::isfinite(l) ? premium_on_ladder(l) : kNaN;
    }
    return option_bracket_draft(e, x);
}

// One press, one bracket (the plan's "Sending"): the draft is built now, confirm_bracket binds it, the confirmation shows the
// three legs, and submit_bracket is given that confirmation. The panel never rebuilds the draft after the dialog; a change
// of account or contract while it is open closes it with nothing transmitted.
void QuickTradePanel::send_bracket() {
    if (!can_send(Side::Buy)) {
        refresh();
        return;
    }
    if (!commit_typed()) {
        transient_ = "A quantity, price or level as typed isn't valid, so nothing was sent. Check it and press again.";
        transient_kind_ = Kind::Err;
        refresh();
        return;
    }
    follow_price();  // the followed price at the press (see send())
    // Settings → Trading as it is now: a stop type or a trigger setting changed since the contract was loaded is what the
    // bracket uses (the starting percentages only move following rows, and stay until the next contract).
    if (auto now_set = QuickTradeTpslDefaults::load(ctx_.user); !(now_set == tpsl_defaults_)) {
        now_set.tp_pct = tpsl_defaults_.tp_pct;
        now_set.sl_pct = tpsl_defaults_.sl_pct;
        tpsl_defaults_ = now_set;
    }
    refresh();
    if (!can_send(Side::Buy)) {
        refresh();
        return;
    }
    const orders::BracketDraft d = bracket_draft();
    QVector<Issue> issues;
    const auto c = svc_->confirm_bracket(d, acks_bracket_, &issues);
    if (!c) {
        transient_ = OrderFormCore::not_ready_text(issues, acks_bracket_);
        transient_kind_ = Kind::Err;
        refresh();
        return;
    }
    // What is confirmed is what is sent: `c` is kept as it is.
    orders::BracketConfirmation shown = *c;
    // The countdown ends when the service's confirmation does (on its clock), never after.
    shown.expires_at = wall_now() + std::clamp<Millis>(c->expires_at - svc_->clock_now(), 0, kConfirmMs);
    BracketConfirmDetails details;
    details.broker_name = broker_name();
    const auto& legs = c->legs;
    const double units = legs[0].quantity * form_->multiplier();
    const bool market_entry = legs[0].type == OrderType::Market;
    const auto oq = form_->quote();
    const double entry = market_entry ? (oq && market::valid_price(oq->ask) ? oq->ask : kNaN) : legs[0].limit_price;
    const QString approx = market_entry ? QString::fromUtf8("≈ ") : QString();
    if (std::isfinite(entry)) details.cost = approx + fmt::money(entry * units);
    const Instrument& in = instrument();
    const bool call = in.right.toUpper() == QChar('C');
    const auto s = snapshot();
    if (basis_ == TpslBasis::Premium) {
        if (std::isfinite(entry)) {
            details.max_loss = approx + signed_money((legs[2].stop_price - entry) * units);
            details.gain = approx + signed_money((legs[1].limit_price - entry) * units);
        }
    } else if (std::isfinite(entry) && s.ok()) {
        const auto& x = *d.option;
        const double at_stop = option_estimate(x.stop_level, in.strike, s.years, s.rate, call, s.iv);
        const double at_target = option_estimate(x.target_level, in.strike, s.years, s.rate, call, s.iv);
        if (std::isfinite(at_stop))
            details.max_loss = QString::fromUtf8("≈ ") + signed_money((at_stop - entry) * units) +
                               QString(" (estimated, if it sells near %1 at the stop's level)").arg(fmt::price_text(at_stop));
        if (std::isfinite(at_target))
            details.gain = QString::fromUtf8("≈ ") + signed_money((at_target - entry) * units) +
                           QString(" (estimated, if it sells near %1 at the target's level)").arg(fmt::price_text(at_target));
    }
    QStringList now;
    if (oq && (std::isfinite(oq->bid) || std::isfinite(oq->ask)))
        now << QString("option bid %1 · ask %2").arg(fmt::price_text(oq->bid), fmt::price_text(oq->ask));
    if (std::isfinite(s.und)) now << QString("%1 %2").arg(underlying_.code, fmt::price_text(s.und));
    details.quote_now = now.join(QString::fromUtf8(" · "));
    for (const auto& i : issues)
        if (i.level == Issue::Notice && ((i.code.endsWith("spread") && i.highlight) || i.code == "bracket.option.hours"))
            details.cautions << i.text;
    if (market_entry)
        details.cautions << QString("A market entry buys at the option's ask when it arrives, whatever it is then (%1 now). With a wide "
                                    "spread or in a fast market it can cost well above the mid.")
                                .arg(std::isfinite(entry) ? fmt::price_text(entry) : QString("no ask"));
    if (basis_ == TpslBasis::Premium) {
        if (legs[2].type == OrderType::StopLimit)
            details.cautions << "A stop-limit may not fill if the option's price gaps through its limit. The position then has no stop.";
        else
            details.cautions << QString("The stop becomes a market order once triggered, and sells at the option's bid: in a fast or "
                                        "thin market well below %1.").arg(fmt::price_text(legs[2].stop_price));
    } else {
        details.cautions << QString("A market exit sells at the option's bid once %1 reaches its level. In a fast market the bid can be "
                                    "far below the estimate.").arg(underlying_.code);
        if (s.ok())
            details.cautions << QString::fromUtf8("The ≈ prices are Black-Scholes estimates at IV %1%: real fills move with volatility and decay.")
                                    .arg(QString::number(s.iv * 100, 'f', 1));
    }
    const Millis at = clock ? clock() : wall_now();
    if (const auto end = calendar_close(ctx_.calendar)(in, at)) details.session_close = end->text;
    details.expires_today = in.expiry.isValid() && in.expiry == exchange_date(ctx_.calendar, in, at);

    const QString key = account_->currentData().toString() + "|" + QString::number(instrument().id);
    sending_key_ = key;
    QPointer<QuickTradePanel> self(this);
    QPointer<BracketConfirmDialog> dlg(new BracketConfirmDialog(shown, details, wall_now, window()));
    bracket_dialog_ = dlg;
    bracket_abandoned_.clear();
    refresh();  // the fields go off while the dialog is open
    if (on_bracket_dialog) on_bracket_dialog(dlg);
    const int answer = bracket_abandoned_.isEmpty() && dlg ? dlg->exec() : int(QDialog::Rejected);
    if (!self) {  // the panel went away while the dialog was open: nothing is sent
        if (dlg) dlg->deleteLater();
        return;
    }
    const bool expired = dlg && dlg->expired();
    delete dlg.data();
    bracket_dialog_ = nullptr;
    sending_key_.clear();
    if (!bracket_abandoned_.isEmpty()) {
        transient_ = std::exchange(bracket_abandoned_, QString());
        transient_kind_ = Kind::Err;
        refresh();
        return;
    }
    if (answer != QDialog::Accepted) {
        transient_ = expired ? QString("The confirmation expired. Nothing was transmitted.") : QString("Not sent.");
        transient_kind_ = Kind::Info;
        refresh();
        return;
    }
    // After the dialog, immediately before submit: still the account and contract confirmed (a backstop to the abandon).
    if (account_->currentData().toString() + "|" + QString::number(instrument().id) != key || !have_account()) {
        transient_ = "The account or the contract changed while the confirmation was open. Nothing was transmitted.";
        transient_kind_ = Kind::Err;
        refresh();
        return;
    }
    // submit_bracket checks everything again: a quote move that made a confirmed level invalid, an expired confirmation or a
    // reconnect sends nothing, and says why.
    const auto sub = svc_->submit_bracket(*c);
    last_bracket_refs_.clear();
    for (const auto& ref : sub.order_refs)
        if (!ref.isEmpty()) last_bracket_refs_ << ref;
    if (!sub.sent) {
        // The check that refused it, when it was one of the rules (a quote that moved through a level, a reconnect).
        QString why = sub.message.isEmpty() ? QString("Nothing was transmitted.") : sub.message;
        for (const auto& i : sub.issues)
            if (i.level == Issue::Refusal || (i.level == Issue::Warning && !c->acks.contains(i.code))) {
                why = i.text + " Nothing was transmitted.";
                break;
            }
        int out = 0;
        for (const auto& ref : sub.order_refs)
            if (const auto* o = ref.isEmpty() ? nullptr : svc_->order(ref); o && o->state != market::OrderState::Rejected) ++out;
        transient_ = out == 0 ? "Bracket not sent: " + why : "Bracket partly sent: " + why + " See the Orders panel.";
        transient_kind_ = Kind::Err;
        refresh();
        return;
    }
    last_ref_ = sub.order_refs[0];
    // As after a single order: the next one needs a quantity entered, so a second click can't repeat this one.
    loading_ = true;
    qty_->setValue(0);
    loading_ = false;
    clear_acks();
    transient_ = "Bracket sent: 3 orders. Follow them in the Orders panel.";
    transient_kind_ = Kind::Ok;
    refresh();
}

}  // namespace swa::ui
