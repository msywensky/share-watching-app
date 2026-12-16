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
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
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

}  // namespace

QuickTradePanel::QuickTradePanel(AppContext& ctx, QWidget* parent)
    : QFrame(parent), ctx_(ctx), svc_(ctx.orders), form_(new OrderFormCore(ctx, this)) {
    setObjectName("quick-trade");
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
    connect(buy_, &QPushButton::clicked, this, [this] { send(Side::Buy); });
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
                       static_cast<QWidget*>(mode_box_)}) {
        w->setFocusPolicy(Qt::StrongFocus);
        w->installEventFilter(this);
    }
    for (auto* b : {buy_, sell_}) b->setFocusPolicy(Qt::TabFocus);
    // Tab order (Q4): the fields in reading order, then the buttons; the step buttons take no focus (the arrow keys step).
    QWidget::setTabOrder(account_, qty_);
    QWidget::setTabOrder(qty_, price_);
    QWidget::setTabOrder(price_, mode_box_);
    QWidget::setTabOrder(mode_box_, limit_btn_);
    QWidget::setTabOrder(limit_btn_, market_btn_);
    QWidget::setTabOrder(market_btn_, buy_);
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
            if (ref != last_ref_) return;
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
)")
                            .arg(border.name(), muted.name(), dis_bg.name(), dis_fg.name(), QColor(kPaperColour).name());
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
    if (price_->minimumWidth() != field || price_->maximumWidth() != field) {
        price_->setFixedWidth(field);
        qty_->setFixedWidth(field);
    }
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
    refresh();
}

void QuickTradePanel::load(const Instrument& in, Follow mode) {
    if (!in.valid() || !in.is_option() || mode == Follow::None) return;
    const bool same = loaded() && in.id == instrument().id;
    if (!same && form_->sending()) form_->abandon("Another contract was loaded while the confirmation was open. Nothing was transmitted.");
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
    if (form_->sending()) form_->abandon((why.isEmpty() ? QString("The contract was cleared.") : why) + " Nothing was transmitted.");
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
    refresh_quote();
    refresh_expiry();
    refresh_badge();
    refresh_held();
    refresh_cost();
    revalidate();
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
    if (svc_ && loaded() && have_account() && form_->contract()) {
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
    if (form_->sending()) return say("A confirmation is open.");
    if (!have_account()) return say("Choose an account.");
    if (form_->finding() || !form_->contract() || !form_->contract_message().isEmpty()) return say(form_->contract_message());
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
    return qty_ok && price_ok;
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
    if (qty > available + 1e-9)
        // Held back: working, pending and Unknown sells, and sells filled after the position list (available_to_close).
        return QString("Sell is off: %1 available (%2 held, %3 in other sells).").arg(n(available), n(held), n(held - available));
    return {};
}

void QuickTradePanel::abandon_if_changed(const QString& why) {
    if (!form_->sending()) return;
    const QString key = account_->currentData().toString() + "|" + QString::number(instrument().id);
    if (key != sending_key_) form_->abandon(why);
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
        const double working = p - svc_->available_to_close(selected_broker(), selected_account(), instrument().code);
        held_->setText(working > 1e-9 ? QString("%1 · %2 in other sells").arg(QLocale().toString(p, 'g', 10), QLocale().toString(working, 'g', 10))
                                      : contracts_text(p));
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
    // has says which, since the other button can be on (a close skips the limits, so a buy can be over one alone).
    const bool both = loaded() && have_account() && sell_off.isEmpty();
    if (sell_quiet) sell_off.clear();
    // The text for an issue: named by side while both sides are in play and the other side doesn't have it too.
    auto sided = [&](Side side, const Issue& i) {
        if (!both) return i.text;
        for (const auto& o : issues(side == Side::Buy ? Side::Sell : Side::Buy))
            if (o.level == i.level && o.text == i.text) return i.text;
        return (side == Side::Buy ? QString("Buy: ") : QString("Sell: ")) + i.text;
    };
    for (const Side side : {Side::Buy, Side::Sell})
        for (const auto& i : issues(side)) {
            const QString t = sided(side, i);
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
    } else if (!follow_issue.isEmpty()) {
        text = (follow_issue.endsWith("not live") ? follow_issue + "." : follow_issue + ": the price isn't live.") +
               " Type a price to use your own.";
        kind = Kind::Warn;
    } else if (!warnings.isEmpty()) {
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
    }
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

}  // namespace swa::ui
