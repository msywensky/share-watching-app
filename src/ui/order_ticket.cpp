// SPDX-License-Identifier: Apache-2.0
#include "ui/order_ticket.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QVBoxLayout>

#include <cmath>

#include "base/base.hpp"
#include "market/registry.hpp"

namespace swa::ui {

using market::OrderType;
using market::Side;
using orders::Issue;

namespace {

constexpr int kConfirmMs = 30000;  // OrderService's confirmation lifetime
constexpr const char* kBuyColour = "#1e8e3e";
constexpr const char* kSellColour = "#c5221f";
constexpr const char* kLiveColour = "#c5221f";
constexpr const char* kPaperColour = "#1a73e8";

Millis wall_now() { return QDateTime::currentMSecsSinceEpoch(); }

QString price_text(double p) {
    if (!std::isfinite(p)) return "—";
    return QString::number(p, 'f', std::fabs(p) < 1 ? 4 : 2);
}

QString age_text(Millis t, Millis now) {
    if (t <= 0) return {};
    const qint64 s = std::max<qint64>(0, (now - t) / 1000);
    if (s < 60) return QString("%1 s").arg(s);
    if (s < 3600) return QString("%1 min").arg(s / 60);
    return QString("%1 h").arg(s / 3600);
}

QString button_style(const char* colour) {
    return QString("QPushButton { background: %1; color: white; font-weight: bold; padding: 4px 14px; }"
                   "QPushButton:disabled { background: palette(mid); color: palette(window); }").arg(colour);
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

// ================================================================ LadderSpinBox
LadderSpinBox::LadderSpinBox(QWidget* parent) : QDoubleSpinBox(parent) {
    setRange(0, 1e7);
    setDecimals(2);
    setSingleStep(0.01);
    setKeyboardTracking(false);
}

void LadderSpinBox::set_ladder(const market::TickLadder& l) {
    ladder_ = l;
    double smallest = 0.01;
    for (const auto& t : l.tiers)
        if (t.second > 0) smallest = std::min(smallest, t.second);
    setDecimals(smallest < 0.01 - 1e-12 ? 4 : 2);
}

void LadderSpinBox::stepBy(int steps) {
    if (ladder_.tiers.isEmpty()) {
        QDoubleSpinBox::stepBy(steps);
        return;
    }
    const double next = ladder_.step(value(), steps);
    if (std::isfinite(next) && next >= 0) setValue(next);
}

QAbstractSpinBox::StepEnabled LadderSpinBox::stepEnabled() const {
    StepEnabled e = StepUpEnabled;
    if (value() > minimum()) e |= StepDownEnabled;
    return e;
}

// ================================================================ confirmation
OrderConfirmDialog::OrderConfirmDialog(const orders::Confirmation& c, const QString& summary, const QString& broker_name,
                                       std::function<Millis()> now, QWidget* parent)
    : QDialog(parent), c_(c), now_(now ? std::move(now) : std::function<Millis()>(wall_now)) {
    setWindowTitle(c.draft.kind == market::OrderOp::Amend ? "Confirm the amendment" : "Confirm the order");
    setModal(true);
    auto* v = new QVBoxLayout(this);
    const bool live = c.paper == market::PaperFlag::Live;
    // LIVE/PAPER first, then the account (masked) and the broker it is at: the owner sees exactly where the order goes.
    const QString at = broker_name.isEmpty() ? c.draft.request.broker : broker_name;
    auto* banner = new QLabel(QString("%1 ACCOUNT  %2 · %3").arg(paper_text(c.paper), base::mask_account(c.account), at), this);
    banner->setObjectName("confirm_banner");
    banner->setAlignment(Qt::AlignCenter);
    banner->setStyleSheet(QString("background: %1; color: white; font-weight: bold; padding: 8px;").arg(live ? kLiveColour : kPaperColour));
    v->addWidget(banner);
    auto* body = new QLabel(summary, this);
    body->setObjectName("confirm_summary");
    body->setWordWrap(true);
    body->setTextFormat(Qt::RichText);
    v->addWidget(body);
    countdown_ = new QLabel(this);
    countdown_->setObjectName("confirm_countdown");
    v->addWidget(countdown_);
    auto* row = new QHBoxLayout();
    auto* cancel = new QPushButton("Cancel", this);
    const bool sell = c.draft.request.side == Side::Sell;
    place_ = new QPushButton(c.draft.kind == market::OrderOp::Amend ? "Send amendment" : "Place order", this);
    place_->setObjectName("confirm_place");
    place_->setStyleSheet(button_style(sell ? kSellColour : kBuyColour));
    place_->setAutoDefault(false);
    cancel->setDefault(true);  // Enter never places an order
    row->addStretch(1);
    row->addWidget(cancel);
    row->addWidget(place_);
    v->addLayout(row);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(place_, &QPushButton::clicked, this, [this] {
        if (!expired()) accept();
    });
    timer_.setInterval(250);
    connect(&timer_, &QTimer::timeout, this, &OrderConfirmDialog::tick);
    timer_.start();
    tick();
}

bool OrderConfirmDialog::expired() const { return now_() > c_.expires_at; }

void OrderConfirmDialog::tick() {
    const qint64 left = (c_.expires_at - now_() + 999) / 1000;
    if (expired()) {
        countdown_->setText("This confirmation expired. Nothing was transmitted: check the ticket and submit again.");
        place_->setEnabled(false);
        timer_.stop();
        return;
    }
    countdown_->setText(QString("Expires in %1 s").arg(left));
}

// ================================================================ ticket
OrderTicket::OrderTicket(AppContext& ctx, QWidget* parent) : QWidget(parent, Qt::Tool), ctx_(ctx), svc_(ctx.orders) {
    setObjectName("order-ticket");
    setWindowTitle("Order ticket");
    setAttribute(Qt::WA_DeleteOnClose, false);
    auto* v = new QVBoxLayout(this);
    contract_lbl_ = new QLabel(this);
    contract_lbl_->setObjectName("ticket_contract");
    contract_lbl_->setStyleSheet("font-weight: bold; font-size: 120%;");
    v->addWidget(contract_lbl_);
    quote_ = new QLabel(this);
    quote_->setObjectName("ticket_quote");
    quote_->setWordWrap(true);
    v->addWidget(quote_);

    auto* form = new QFormLayout();
    account_ = new QComboBox(this);
    account_->setPlaceholderText("Choose an account");  // shown when the chosen account disappeared
    form->addRow("Account", account_);
    side_ = new QComboBox(this);
    side_->addItem("Buy", int(Side::Buy));
    side_->addItem("Sell", int(Side::Sell));
    position_ = new QLabel(this);
    auto* side_row = new QHBoxLayout();
    side_row->addWidget(side_);
    side_row->addWidget(position_, 1);
    form->addRow("Side", side_row);
    qty_ = new QDoubleSpinBox(this);
    qty_->setDecimals(0);
    qty_->setRange(0, 1e7);
    qty_->setValue(1);
    qty_->setKeyboardTracking(false);
    form->addRow("Quantity", qty_);
    type_ = new QComboBox(this);
    form->addRow("Type", type_);
    tif_ = new QComboBox(this);
    form->addRow("Time in force", tif_);
    limit_ = new LadderSpinBox(this);
    bid_btn_ = new QPushButton("Bid", this);
    mid_btn_ = new QPushButton("Mid", this);
    ask_btn_ = new QPushButton("Ask", this);
    auto* price_row = new QHBoxLayout();
    price_row->addWidget(limit_, 1);
    for (auto* b : {bid_btn_, mid_btn_, ask_btn_}) {
        b->setAutoDefault(false);
        price_row->addWidget(b);
    }
    form->addRow("Limit price", price_row);
    v->addLayout(form);

    issues_box_ = new QFrame(this);
    issues_box_->setObjectName("ticket_issues");
    issues_layout_ = new QVBoxLayout(issues_box_);
    issues_layout_->setContentsMargins(0, 4, 0, 4);
    issues_layout_->setSpacing(2);
    v->addWidget(issues_box_);

    preview_ = new QLabel(this);
    preview_->setObjectName("ticket_preview");
    preview_->setWordWrap(true);
    preview_->hide();
    v->addWidget(preview_);
    status_ = new QLabel(this);
    status_->setObjectName("ticket_status");
    status_->setWordWrap(true);
    v->addWidget(status_);
    auto* buttons = new QHBoxLayout();
    preview_btn_ = new QPushButton("Preview", this);
    preview_btn_->setAutoDefault(false);
    submit_ = new QPushButton("Submit…", this);
    submit_->setAutoDefault(false);
    auto* close = new QPushButton("Close", this);
    close->setAutoDefault(false);
    buttons->addWidget(preview_btn_);
    buttons->addStretch(1);
    buttons->addWidget(close);
    buttons->addWidget(submit_);
    v->addLayout(buttons);
    v->addStretch(1);
    resize(420, 520);

    connect(account_, &QComboBox::currentIndexChanged, this, [this] {
        if (!loading_) account_changed();
    });
    connect(side_, &QComboBox::currentIndexChanged, this, [this] {
        update_submit_colour();
        refresh_position();
        revalidate();
    });
    connect(qty_, &QDoubleSpinBox::valueChanged, this, [this] {
        refresh_position();
        revalidate();
    });
    connect(type_, &QComboBox::currentIndexChanged, this, [this] {
        const bool limit = type_->currentData().toInt() == int(OrderType::Limit);
        limit_->setEnabled(limit);
        for (auto* b : {bid_btn_, mid_btn_, ask_btn_}) b->setEnabled(limit);
        revalidate();
    });
    connect(tif_, &QComboBox::currentIndexChanged, this, [this] { revalidate(); });
    connect(limit_, &QDoubleSpinBox::valueChanged, this, [this] { revalidate(); });
    connect(bid_btn_, &QPushButton::clicked, this, [this] { set_price(0); });
    connect(mid_btn_, &QPushButton::clicked, this, [this] { set_price(1); });
    connect(ask_btn_, &QPushButton::clicked, this, [this] { set_price(2); });
    connect(preview_btn_, &QPushButton::clicked, this, &OrderTicket::on_preview);
    connect(submit_, &QPushButton::clicked, this, &OrderTicket::on_submit);
    connect(close, &QPushButton::clicked, this, &QWidget::close);
    if (svc_) {
        connect(svc_, &orders::OrderService::accounts_changed, this, [this] {
            if (!isVisible() || !target_ref_.isEmpty()) return;
            const QString before = account_->currentData().toString();
            rebuild_accounts(selected_broker(), selected_account(), true);
            // Never leave the selection quietly on another account: a lost account clears it (see rebuild_accounts).
            if (account_->currentData().toString() != before) account_changed();
            else revalidate();
        });
        connect(svc_, &orders::OrderService::orders_changed, this, [this] {
            if (isVisible()) revalidate();
        });
        connect(svc_, &orders::OrderService::dispatch_failed, this, [this](const QString& ref, const QString& msg) {
            if (ref == last_ref_) {
                status_->setStyleSheet(QString("color: %1;").arg(kSellColour));
                status_->setText(msg);
            }
        });
    }
    age_timer_.setInterval(1000);
    connect(&age_timer_, &QTimer::timeout, this, [this] {
        refresh_quote();
        revalidate();  // quotes age; the confirmation-free checks follow
    });
}

OrderTicket::~OrderTicket() = default;

QString OrderTicket::selected_broker() const { return account_->currentData().toString().section('/', 0, 0); }
QString OrderTicket::selected_account() const { return account_->currentData().toString().section('/', 1); }
market::IOrderRouter* OrderTicket::router() const { return svc_ ? svc_->router(selected_broker()) : nullptr; }

// `keep_choice` is the rebuild of an open ticket after the accounts changed; false is a (re)open. A reopen picks the
// requested account, else the first enabled one. A rebuild that no longer lists the account the ticket had selected
// (it left the login, the broker reconnected) must not move the draft to another broker or from paper to live: it
// clears the selection and the owner chooses again. Once cleared it stays cleared until an explicit choice.
void OrderTicket::rebuild_accounts(const QString& broker, const QString& account, bool keep_choice) {
    const bool was = loading_;
    loading_ = true;
    account_->clear();
    int pick = -1, first_enabled = -1;
    for (const auto& a : svc_->accounts()) {
        if (!a.on_login) continue;
        QString text = QString("%1 · %2").arg(base::mask_account(a.account), paper_text(a.paper));
        if (!a.enabled) text += " (trading off)";
        account_->addItem(text, a.key());
        const int i = account_->count() - 1;
        if (a.enabled && first_enabled < 0) first_enabled = i;
        if (a.broker == broker && a.account == account) pick = i;
    }
    if (!keep_choice) account_lost_ = false;
    if (pick >= 0) {
        account_lost_ = false;
    } else if (keep_choice && (account_lost_ || !account.isEmpty())) {
        account_lost_ = true;
        acks_.clear();  // acknowledgements were for the old account
    } else {
        pick = first_enabled >= 0 ? first_enabled : 0;
    }
    account_->setCurrentIndex(account_->count() > 0 ? pick : -1);
    loading_ = was;
}

void OrderTicket::open(const TicketRequest& r) {
    if (!svc_) return;
    loading_ = true;
    target_ref_.clear();
    in_ = r.instrument;
    acks_.clear();
    last_ref_.clear();
    preview_->hide();
    status_->clear();
    status_->setStyleSheet({});
    for (auto* w : {static_cast<QWidget*>(account_), static_cast<QWidget*>(side_), static_cast<QWidget*>(type_),
                    static_cast<QWidget*>(tif_)})
        w->setEnabled(true);
    setWindowTitle("Order ticket");
    contract_lbl_->setText(in_.display_name());
    rebuild_accounts(r.broker, r.account, false);
    side_->setCurrentIndex(r.side == TicketRequest::Side::Sell ? 1 : 0);
    qty_->setValue(r.quantity > 0 ? r.quantity : 1);
    contract_.reset();
    contract_broker_.clear();
    apply_capabilities();
    limit_->set_ladder({});
    limit_->setValue(std::isfinite(r.price) && r.price > 0 ? r.price : 0);
    submit_->setText("Submit…");
    update_submit_colour();
    loading_ = false;
    watch_quote();
    refresh_quote();
    refresh_position();
    resolve_contract();
    if (limit_->value() <= 0) set_price(side_->currentIndex() == 1 ? 0 : 2);
    show();
    raise();
    activateWindow();
    revalidate();
}

void OrderTicket::open_amend(const QString& order_ref) {
    if (!svc_) return;
    const auto* o = svc_->order(order_ref);
    if (!o) return;
    loading_ = true;
    target_ref_ = order_ref;
    in_ = o->request.instrument;
    acks_.clear();
    last_ref_.clear();
    preview_->hide();
    status_->clear();
    status_->setStyleSheet({});
    setWindowTitle("Amend order");
    contract_lbl_->setText("Amend: " + in_.display_name());
    rebuild_accounts(o->broker, o->account, false);
    side_->setCurrentIndex(o->request.side == Side::Sell ? 1 : 0);
    contract_ = o->request.contract;
    contract_broker_ = o->broker;
    apply_capabilities();
    type_->setCurrentIndex(std::max(0, type_->findData(int(o->request.type))));
    limit_->set_ladder(o->request.contract.ladder);
    limit_->setValue(std::isfinite(o->request.limit_price) ? o->request.limit_price : 0);
    qty_->setValue(o->request.quantity);
    for (auto* w : {static_cast<QWidget*>(account_), static_cast<QWidget*>(side_), static_cast<QWidget*>(type_),
                    static_cast<QWidget*>(tif_)})
        w->setEnabled(false);
    preview_btn_->hide();
    submit_->setText("Amend…");
    update_submit_colour();
    loading_ = false;
    watch_quote();
    refresh_quote();
    refresh_position();
    show();
    raise();
    activateWindow();
    revalidate();
}

void OrderTicket::account_changed() {
    if (account_->currentIndex() >= 0) account_lost_ = false;  // an explicit choice
    else acks_.clear();
    apply_capabilities();
    if (selected_broker() != contract_broker_) {
        contract_.reset();
        resolve_contract();
    }
    refresh_position();
    revalidate();
}

void OrderTicket::apply_capabilities() {
    const bool was = loading_;
    loading_ = true;
    const auto* r = router();
    const auto caps = r ? r->capabilities() : market::BrokerCapabilities{};
    const int type_was = type_->currentData().isValid() ? type_->currentData().toInt() : int(OrderType::Limit);
    type_->clear();
    if (caps.order_types.contains(OrderType::Limit)) type_->addItem("Limit", int(OrderType::Limit));
    if (caps.order_types.contains(OrderType::Market)) type_->addItem("Market", int(OrderType::Market));
    type_->setCurrentIndex(std::max(0, type_->findData(type_was)));
    tif_->clear();
    if (caps.tifs.contains(market::Tif::Day)) tif_->addItem("DAY", int(market::Tif::Day));
    qty_->setDecimals(caps.fractional_shares && !in_.is_option() ? 4 : 0);
    preview_btn_->setVisible(caps.preview && target_ref_.isEmpty());
    const bool limit = type_->currentData().toInt() == int(OrderType::Limit);
    limit_->setEnabled(limit);
    for (auto* b : {bid_btn_, mid_btn_, ask_btn_}) b->setEnabled(limit);
    loading_ = was;
}

void OrderTicket::resolve_contract() {
    auto* r = router();
    const quint64 seq = ++resolve_seq_;
    contract_broker_ = selected_broker();  // also when there is none, so choosing the old broker again resolves again
    if (!r || !in_.valid()) {
        status_->setText(r ? QString() : "No broker can trade from this account.");
        return;
    }
    status_->setStyleSheet({});
    status_->setText("Finding the contract at the broker…");
    QPointer<OrderTicket> self(this);
    r->resolve(in_, [self, seq](market::BrokerContract bc) {
        if (!self || seq != self->resolve_seq_) return;
        self->contract_ = bc;
        self->limit_->set_ladder(bc.ladder);
        if (!bc.tradable || !bc.standard) {
            self->status_->setStyleSheet(QString("color: %1;").arg(kSellColour));
            self->status_->setText("This contract can't be traded here: " + (bc.message.isEmpty() ? QString("the broker refused it.") : bc.message));
        } else {
            self->status_->clear();
        }
        self->revalidate();
    });
}

void OrderTicket::watch_quote() {
    quote_sub_.reset();
    feed_sub_.reset();
    if (!ctx_.hub || !in_.id) return;
    // A stock's price is QuoteService's, held while the ticket shows it; an option's is its own tick topic.
    quote_hold_ = !in_.is_option() && ctx_.quotes ? ctx_.quotes->hold(in_) : history::QuoteWatch{};
    const int channels = hub::QuotesChannel | hub::TradesChannel;
    auto on_quote = [this] {
        refresh_quote();
        revalidate();
    };
    if (in_.is_option())
        quote_sub_ = ctx_.hub->subscribe(hub::OptionTickTopic{in_.id}, this, [on_quote](const hub::OptionTick&) { on_quote(); },
                                         hub::Throttle::latest(250), hub::TicketDemand, channels);
    else
        quote_sub_ = ctx_.hub->subscribe(hub::SnapshotTopic{in_.id}, this, [on_quote](const hub::QuoteSnapshot&) { on_quote(); },
                                         hub::Throttle::latest(250), hub::TicketDemand, channels);
    feed_sub_ = ctx_.hub->subscribe(hub::FeedStatusTopic{in_.id}, this, [on_quote](const hub::FeedStatus&) { on_quote(); },
                                    hub::Throttle::latest(250));
    age_timer_.start();
}

void OrderTicket::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    quote_sub_.reset();  // a closed ticket holds no demand
    feed_sub_.reset();
    quote_hold_.release();
    age_timer_.stop();
}

void OrderTicket::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    // Shown again with an instrument chosen: the subscriptions and the price hold were let go on hide.
    if (in_.id) {
        watch_quote();
        refresh_quote();
    }
}

void OrderTicket::refresh_quote() {
    const auto q = svc_ ? svc_->quote(in_) : std::nullopt;
    if (!q) {
        quote_->setText("No quote yet");
        return;
    }
    const Millis now = wall_now();
    auto field = [&](const QString& name, double v, Millis t) {
        QString s = name + " " + price_text(v);
        if (std::isfinite(v) && t > 0) s += " (" + age_text(t, now) + ")";
        return s;
    };
    const double mid = std::isfinite(q->bid) && std::isfinite(q->ask) ? (q->bid + q->ask) / 2 : kNaN;
    QStringList parts{field("Bid", q->bid, q->bid_time), "Mid " + price_text(mid), field("Ask", q->ask, q->ask_time),
                      field("Last", q->last, q->last_time)};
    QString tail = q->provider;
    if (!q->stream) tail += tail.isEmpty() ? "snapshot" : " · snapshot";
    if (q->delayed) tail += tail.isEmpty() ? "DELAYED" : " · DELAYED";
    quote_->setText(parts.join(" · ") + (tail.isEmpty() ? QString() : "\n" + tail));
}

void OrderTicket::refresh_position() {
    if (!svc_ || selected_account().isEmpty()) {
        position_->clear();
        return;
    }
    const auto pos = svc_->position(selected_broker(), selected_account(), in_.code);
    if (!pos) {
        position_->setText(svc_->positions_complete(selected_broker()) ? "No position: opens" : "Position loading…");
        return;
    }
    const double p = *pos;
    const bool buy = side_->currentData().toInt() == int(Side::Buy);
    QString what;
    if (std::fabs(p) < 1e-9) what = "opens";
    else if ((p > 0) == buy) what = "adds";
    else what = qty_->value() > std::fabs(p) + 1e-9 ? "closes and reverses" : "closes";
    position_->setText(QString("Position %1%2: %3").arg(p > 0 ? "+" : "").arg(p, 0, 'g', 10).arg(what));
}

void OrderTicket::set_price(int which) {
    const auto q = svc_ ? svc_->quote(in_) : std::nullopt;
    if (!q) return;
    double p = kNaN;
    if (which == 0) p = q->bid;
    else if (which == 2) p = q->ask;
    else if (std::isfinite(q->bid) && std::isfinite(q->ask)) p = (q->bid + q->ask) / 2;
    if (!std::isfinite(p) || p <= 0) return;
    // The mid usually sits between ticks: round it to the ladder, towards the passive side.
    if (which == 1 && !limit_->ladder().tiers.isEmpty() && !limit_->ladder().on_ladder(p)) {
        const double inc = limit_->ladder().increment_at(p);
        if (inc > 0) {
            const bool buy = side_->currentData().toInt() == int(Side::Buy);
            p = buy ? std::floor(p / inc + 1e-9) * inc : std::ceil(p / inc - 1e-9) * inc;
        }
    }
    limit_->setValue(p);
}

void OrderTicket::update_submit_colour() {
    const bool sell = side_->currentData().toInt() == int(Side::Sell);
    submit_->setStyleSheet(button_style(sell ? kSellColour : kBuyColour));
}

orders::Draft OrderTicket::draft() const {
    const bool limit = type_->currentData().toInt() == int(OrderType::Limit);
    if (!target_ref_.isEmpty() && svc_) {
        if (auto d = svc_->amend_draft(target_ref_, qty_->value(), limit ? limit_->value() : kNaN)) return *d;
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
    r.instrument = in_;
    if (contract_) r.contract = *contract_;
    r.side = side_->currentData().toInt() == int(Side::Sell) ? Side::Sell : Side::Buy;
    r.quantity = qty_->value();
    r.type = limit ? OrderType::Limit : OrderType::Market;
    r.limit_price = limit ? limit_->value() : kNaN;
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
    } else {
        list = svc_->validate(draft(), acks_);
    }
    // Acknowledgements only count for warnings still shown.
    QSet<QString> warnings;
    for (const auto& i : list)
        if (i.level == Issue::Warning) warnings.insert(i.code);
    acks_.intersect(warnings);
    issues_ = list;

    // Reconcile the widgets with the issues by (level, code): a widget that is still wanted is updated in place, so a
    // warning's checkbox (and a click on it) survives a change of its text. Only gone issues lose their widget.
    const auto key_of_issue = [](const Issue& i) { return QString::number(int(i.level)) + ":" + i.code; };
    QSet<QString> wanted;
    for (const auto& i : issues_) wanted.insert(key_of_issue(i));
    for (auto it = issue_widgets_.begin(); it != issue_widgets_.end();) {
        if (wanted.contains(it.key())) {
            ++it;
            continue;
        }
        QWidget* w = it.value();
        if (auto* box = qobject_cast<QCheckBox*>(w)) ack_boxes_.remove(box->objectName().mid(4));
        w->hide();
        w->deleteLater();
        it = issue_widgets_.erase(it);
    }
    // Put the widgets back in the issues' order (the items are taken out; the widgets stay).
    while (auto* item = issues_layout_->takeAt(0)) delete item;
    const auto set_style = [](QWidget* w, const QString& css) {
        if (w->styleSheet() != css) w->setStyleSheet(css);
    };
    for (const auto& i : issues_) {
        const QString key = key_of_issue(i);
        QWidget* w = issue_widgets_.value(key);
        if (i.level == Issue::Warning) {
            auto* box = static_cast<QCheckBox*>(w);
            if (!box) {
                box = new QCheckBox(issues_box_);
                box->setObjectName("ack:" + i.code);
                box->setStyleSheet("color: #b06000;");
                connect(box, &QCheckBox::toggled, this, [this, code = i.code](bool on) {
                    if (on) acks_.insert(code);
                    else acks_.remove(code);
                    QTimer::singleShot(0, this, [this] { revalidate(); });
                });
                issue_widgets_.insert(key, box);
                ack_boxes_.insert(i.code, box);
                box->show();
            }
            if (box->text() != i.text) box->setText(i.text);
            if (box->isChecked() != acks_.contains(i.code)) {
                const QSignalBlocker block(box);
                box->setChecked(acks_.contains(i.code));
            }
            issues_layout_->addWidget(box);
            continue;
        }
        auto* l = static_cast<QLabel*>(w);
        if (!l) {
            l = new QLabel(issues_box_);
            l->setObjectName("issue:" + i.code);
            l->setWordWrap(true);
            l->setTextFormat(Qt::RichText);
            // Opening Settings runs a modal loop: do it after this signal has returned, never from inside it, so the
            // issue list can be rebuilt (by the timer or a quote) while Settings is open.
            connect(l, &QLabel::linkActivated, this, [this](const QString& page) {
                QTimer::singleShot(0, this, [this, page] {
                    if (ctx_.open_settings) ctx_.open_settings(page);
                });
            });
            issue_widgets_.insert(key, l);
            l->show();
        }
        QString text = i.text.toHtmlEscaped();
        if (i.setting == "trading") text += " <a href=\"trading\">Settings → Trading</a>";
        QString shown, css;
        switch (i.level) {
        case Issue::Refusal: shown = "✖ " + text; css = QString("color: %1;").arg(kSellColour); break;
        case Issue::Notice: shown = "• " + text; css = i.highlight ? "color: #b06000; font-weight: bold;" : ""; break;
        case Issue::Pass: shown = "✔ " + text; css = QString("color: %1;").arg(kBuyColour); break;
        default: break;
        }
        if (l->text() != shown) l->setText(shown);
        set_style(l, css);
        issues_layout_->addWidget(l);
    }
    submit_->setEnabled(!orders::blocks(issues_, acks_) && !account_lost_);
    preview_btn_->setEnabled(!account_lost_);
}

QString OrderTicket::order_summary(const orders::Draft& d) const {
    const auto& r = d.request;
    const bool sell = r.side == Side::Sell;
    QString s = QString("<p style='font-size:130%%'><b style='color:%1'>%2</b> <b>%3</b> %4</p>")
                    .arg(sell ? kSellColour : kBuyColour, sell ? "SELL" : "BUY", QLocale().toString(r.quantity, 'g', 10),
                         r.instrument.display_name().toHtmlEscaped());
    s.replace("%%", "%");
    s += QString("<p>%1 · DAY</p>").arg(r.type == OrderType::Limit ? "Limit " + price_text(r.limit_price) : QString("Market"));
    if (r.type == OrderType::Limit && std::isfinite(r.limit_price)) {
        const double mult = r.contract.multiplier > 0 ? r.contract.multiplier : 1;
        s += QString("<p>Notional (estimate): %1</p>").arg(QLocale().toCurrencyString(r.quantity * r.limit_price * mult, "$"));
    }
    if (d.kind == market::OrderOp::Amend) s += "<p>Amends the working order: the new total quantity and price.</p>";
    return s;
}

void OrderTicket::on_preview() {
    if (!svc_ || account_lost_) return;
    const auto d = draft();
    preview_->show();
    preview_->setText("Asking the broker for a preview…");
    QPointer<OrderTicket> self(this);
    const auto q = svc_->quote(in_);
    double price = d.request.limit_price;
    if (!std::isfinite(price) && q) {
        if (auto pc = market::price_for(*q, d.request.side, market::Strictness::Estimate, wall_now(), 15000); pc.price) price = *pc.price;
    }
    const double mult = d.request.contract.multiplier > 0 ? d.request.contract.multiplier : 1;
    const double cost = std::isfinite(price) ? d.request.quantity * price * mult : kNaN;
    svc_->preview(d.request, [self, cost](market::OrderPreview p) {
        if (!self) return;
        if (!p.ok) {
            self->preview_->setText("No preview: " + p.message);
            return;
        }
        auto money = [&](const std::optional<double>& v) { return v ? QLocale().toCurrencyString(*v, "$") : QString("—"); };
        QStringList parts;
        if (std::isfinite(cost)) parts << "Estimated cost " + QLocale().toCurrencyString(cost, "$");
        if (p.commission_min || p.commission_max) {
            const QString lo = money(p.commission_min), hi = money(p.commission_max);
            parts << "Commission " + (lo == hi ? lo : lo + " – " + hi);
        }
        if (p.init_margin_change) parts << "Margin change " + money(p.init_margin_change);
        if (p.equity_with_loan) parts << "Equity with loan after " + money(p.equity_with_loan);
        QString text = parts.join(" · ");
        if (!p.warning.isEmpty()) text += "\nBroker warning: " + p.warning;
        self->preview_->setText(text.isEmpty() ? QString("The broker returned no figures for this order.") : text);
    });
}

void OrderTicket::on_submit() {
    if (!svc_ || account_lost_) return;
    const auto d = draft();
    QVector<Issue> issues;
    auto c = svc_->confirm(d, acks_, &issues);
    if (!c) {
        revalidate();
        status_->setStyleSheet(QString("color: %1;").arg(kSellColour));
        status_->setText("Not ready to send: see the checks above.");
        return;
    }
    // The dialog counts the 30 s down on the wall clock; OrderService checks its own expiry again at submit.
    orders::Confirmation shown = *c;
    shown.expires_at = wall_now() + kConfirmMs;
    const QString broker_id = c->draft.request.broker;
    const auto* entry = ctx_.brokers ? ctx_.brokers->entry(broker_id) : nullptr;
    OrderConfirmDialog dlg(shown, order_summary(c->draft), entry ? entry->name : broker_id, wall_now, this);
    if (on_confirm_dialog) on_confirm_dialog(&dlg);
    if (dlg.exec() != QDialog::Accepted) {
        status_->setStyleSheet({});
        status_->setText(dlg.expired() ? "The confirmation expired. Nothing was transmitted." : "Not sent.");
        return;
    }
    const auto res = svc_->submit(*c);
    if (!res.sent) {
        status_->setStyleSheet(QString("color: %1;").arg(kSellColour));
        status_->setText(res.message.isEmpty() ? QString("Nothing was transmitted.") : res.message);
        revalidate();
        return;
    }
    last_ref_ = res.order_ref;
    status_->setStyleSheet(QString("color: %1;").arg(kBuyColour));
    status_->setText(d.kind == market::OrderOp::Amend ? QString("Amendment sent. Follow it in the Orders panel.")
                                                       : QString("Order sent. Follow it in the Orders panel."));
    acks_.clear();
    revalidate();
    Q_EMIT submitted(res.order_ref);
}

}  // namespace swa::ui
