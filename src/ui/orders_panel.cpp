// SPDX-License-Identifier: Apache-2.0
#include "ui/orders_panel.hpp"

#include "base/format.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QStackedWidget>
#include <QTabBar>
#include <QTableView>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "base/base.hpp"
#include "portfolio/portfolio.hpp"
#include "store/setting_keys.hpp"
#include "trading/order_service.hpp"
#include "ui/column_chooser.hpp"
#include "ui/order_ticket.hpp"
#include "ui/portfolio_panel.hpp"

namespace swa::ui {

using market::OrderState;

namespace {

QString price_or_blank(double v) {
    if (!std::isfinite(v) || v == 0) return {};
    return fmt::price(v);
}
QString key_of(const orders::TrackedOrder& o) { return o.broker + "/" + o.account; }

// What "Cancel all working" will act on: this app's own orders the service can cancel in that account
// (TrackedOrder::cancellable, the service's own rule). Orders placed outside the app (read-only here) are not counted.
int cancellable_count(const orders::OrderService* svc, const QString& account_key) {
    if (!svc || account_key.isEmpty()) return 0;
    int n = 0;
    for (const auto& o : svc->orders()) n += key_of(o) == account_key && o.cancellable();
    return n;
}

}  // namespace

// ================================================================ model
const QStringList& OrdersModel::columns() {
    static const QStringList c{"Time", "Account", "Symbol", "Side", "Qty", "Type", "Limit", "Status", "Filled", "Avg fill", "Commission", "Source"};
    return c;
}

OrdersModel::OrdersModel(orders::OrderService* svc, QObject* parent) : LiveTableModel(parent), svc_(svc) {}

int OrdersModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : int(refs_.size()); }
int OrdersModel::columnCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : int(columns().size()); }

OrdersModel::Day OrdersModel::Day::of(Millis t) {
    // Local midnight to the next local midnight (23 or 25 hours across a clock change).
    const QDate d = QDateTime::fromMSecsSinceEpoch(t).date();
    return {QDateTime(d, QTime(0, 0)).toMSecsSinceEpoch(), QDateTime(d.addDays(1), QTime(0, 0)).toMSecsSinceEpoch()};
}

bool OrdersModel::in_tab(const orders::TrackedOrder& o, Tab tab, const Day& today, bool earlier) {
    const Millis when = std::max(o.updated, o.created);
    switch (tab) {
    case Working: return o.working() && o.state != OrderState::Unknown;
    case Filled: return o.state == OrderState::Filled && (earlier || today.contains(when));
    case Closed:
        return (o.state == OrderState::Cancelled || o.state == OrderState::Rejected || o.state == OrderState::Replaced ||
                (o.state == OrderState::Unknown && o.resolved)) &&
               (earlier || today.contains(when));
    case Unknown: return o.state == OrderState::Unknown && !o.resolved;
    }
    return false;
}

std::array<int, 4> OrdersModel::counts(const QString& account_key) const {
    std::array<int, 4> n{0, 0, 0, 0};
    if (!svc_) return n;
    const Day today = Day::of(now_ms());
    for (const auto& o : svc_->orders()) {
        if (!account_key.isEmpty() && key_of(o) != account_key) continue;
        for (int t = 0; t < 4; ++t) n[t] += in_tab(o, Tab(t), today, earlier_);
    }
    return n;
}

void OrdersModel::set_show_earlier(bool on) {
    earlier_ = on;
    rebuild();
}

void OrdersModel::set_view(Tab tab, const QString& account_key) {
    tab_ = tab;
    account_ = account_key;
    rebuild();
}

void OrdersModel::rebuild() {
    flush();
    beginResetModel();
    refs_.clear();
    if (svc_) {
        const Day today = Day::of(now_ms());
        std::vector<const orders::TrackedOrder*> list;
        for (const auto& o : svc_->orders())
            if ((account_.isEmpty() || key_of(o) == account_) && in_tab(o, tab_, today, earlier_)) list.push_back(&o);
        std::sort(list.begin(), list.end(), [](auto* a, auto* b) { return a->created > b->created; });  // newest first
        for (auto* o : list) refs_.push_back(o->order_ref);
    }
    endResetModel();
}

void OrdersModel::on_order_changed(const QString& ref) {
    const auto it = std::find(refs_.begin(), refs_.end(), ref);
    const auto* o = svc_ ? svc_->order(ref) : nullptr;
    const bool belongs = o && (account_.isEmpty() || key_of(*o) == account_) && in_tab(*o, tab_, Day::of(now_ms()), earlier_);
    if (it == refs_.end() || !belongs) {
        if ((it == refs_.end()) != !belongs) rebuild();  // joined or left this tab
        return;
    }
    mark_changed(int(it - refs_.begin()));
}

const orders::TrackedOrder* OrdersModel::order(int row) const {
    if (!svc_ || row < 0 || row >= int(refs_.size())) return nullptr;
    return svc_->order(refs_[size_t(row)]);
}

QString OrdersModel::cell_text(int row, const QString& col) const {
    const auto* o = order(row);
    if (!o) return {};
    const auto& r = o->request;
    if (col == "Time") {
        const Millis when = o->created ? o->created : o->updated;
        const auto t = QDateTime::fromMSecsSinceEpoch(when);
        return Day::of(now_ms()).contains(when) ? t.toString("HH:mm:ss") : t.toString("d MMM HH:mm");
    }
    if (col == "Account") return base::mask_account(o->account);
    if (col == "Symbol") return r.instrument.code.isEmpty() ? r.instrument.display_name() : r.instrument.display_name();
    if (col == "Side") return r.side == market::Side::Sell ? "Sell" : "Buy";
    if (col == "Qty") return fmt::quantity(r.quantity, fmt::kShareDecimals);
    // A stop type shows its stop with the type ("STP 582.50", "STP LMT 582.50"): the Limit column keeps the limit (B1).
    if (col == "Type") return market::has_stop(r.type) ? market::order_type_code(r.type) + " " + price_or_blank(r.stop_price) : market::order_type_code(r.type);
    if (col == "Limit") return market::has_limit(r.type) ? price_or_blank(r.limit_price) : QString();
    if (col == "Status") {
        QString s = market::order_state_name(o->state);
        if (o->state == OrderState::Unknown && o->resolved) s += " (resolved)";
        if (o->pending_amend) s += " · amending";
        // QB3: a bracket whose orders don't fit together (decision 0020, "Inconsistent groups") is never changed.
        if (!r.bracket_id.isEmpty() && o->working() && svc_ && !svc_->bracket_problem(r.bracket_id).isEmpty()) s += " · cancel only";
        return s;
    }
    if (col == "Filled") return o->filled() > 0 ? fmt::quantity(o->filled(), fmt::kShareDecimals) : QString();
    if (col == "Avg fill") return o->filled() > 0 ? price_or_blank(o->avg_fill()) : QString();
    if (col == "Commission") {
        const auto c = o->commission();
        return c ? fmt::number(*c, 2) : QString();
    }
    if (col == "Source") return o->app_owned ? "this app" : "outside the app";
    return {};
}

QString OrdersModel::tool_tip(int row, const QString& col) const {
    const auto* o = order(row);
    if (!o) return {};
    // The same on every column: what the order's state means, and why. Source adds what it means itself.
    {
        QStringList lines;
        if (col == "Source" && !o->app_owned) lines << "Placed outside this app (e.g. in TWS): shown read-only.";
        if (!o->broker_status.isEmpty()) lines << "Broker status: " + o->broker_status;
        if (!o->message.isEmpty() && !o->broker_status.simplified().contains(o->message)) lines << o->message;
        if (!o->warning.isEmpty()) lines << "Warning: " + o->warning;
        if (!o->request.bracket_id.isEmpty() && svc_)
            if (const QString p = svc_->bracket_problem(o->request.bracket_id); !p.isEmpty())
                lines << QString("This bracket's orders don't fit together (%1), so the app never changes or re-sends them. Cancel "
                                 "works on each.").arg(p);
        if (o->state == OrderState::Unknown) {
            lines << "The app can't prove whether this order was filled, cancelled or rejected.";
            lines << QString("Recorded in the journal; sent: %1").arg(o->dispatched ? "yes" : o->maybe_sent ? "maybe (the app stopped while sending)" : "no");
            if (!o->checked.isEmpty()) lines << "Checked: " + o->checked.join(", ");
        }
        return lines.join("\n");
    }
}

QVariant OrdersModel::data(const QModelIndex& idx, int role) const {
    if (!idx.isValid() || idx.column() >= int(columns().size())) return {};
    const QString col = columns()[idx.column()];
    if (role == Qt::DisplayRole) return cell_text(idx.row(), col);
    if (role == Qt::ToolTipRole) return tool_tip(idx.row(), col);
    if (role == Qt::TextAlignmentRole) {
        static const QStringList numeric{"Qty", "Limit", "Filled", "Avg fill", "Commission"};
        return int((numeric.contains(col) ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
    }
    if (role == Qt::ForegroundRole) {
        const auto* o = order(idx.row());
        if (!o) return {};
        if (col == "Side") return QColor(o->request.side == market::Side::Sell ? "#c5221f" : "#1e8e3e");
        if (col == "Status" && o->state == OrderState::Unknown && !o->resolved) return QColor("#b06000");
        if (col == "Status" && o->state == OrderState::Rejected) return QColor("#c5221f");
    }
    return {};
}

QVariant OrdersModel::headerData(int section, Qt::Orientation o, int role) const {
    if (o == Qt::Horizontal && role == Qt::DisplayRole && section < int(columns().size())) return columns()[section];
    return {};
}

// ================================================================ panel
OrdersPanel::OrdersPanel(AppContext& ctx, QWidget* parent) : QWidget(parent), ctx_(ctx), svc_(ctx.orders) {
    ask = [this](const QString& title, const QString& text) {
        return QMessageBox::question(this, title, text, QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
    };
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(4, 4, 4, 4);
    auto* top = new QHBoxLayout();
    accounts_ = new QComboBox(this);
    accounts_->setObjectName("orders_account");
    refresh_ = new QPushButton("Refresh", this);
    refresh_->setToolTip("Ask the broker for its open and completed orders and today's executions");
    top->addWidget(new QLabel("Account", this));
    top->addWidget(accounts_, 1);
    top->addWidget(refresh_);
    v->addLayout(top);
    banner_ = new QLabel(this);
    banner_->setObjectName("orders_banner");
    banner_->setWordWrap(true);
    banner_->setStyleSheet("background: #f9ab00; color: black; padding: 4px;");
    banner_->hide();
    v->addWidget(banner_);
    // The close warning (B7, D6): a bracket's Day exits expire at the close, and the position stays open.
    close_banner_ = new QLabel(this);
    close_banner_->setObjectName("orders_close_banner");
    close_banner_->setWordWrap(true);
    close_banner_->setStyleSheet("background: #f5a524; color: black; padding: 4px;");
    close_banner_->hide();
    v->addWidget(close_banner_);
    clock = [] { return QDateTime::currentMSecsSinceEpoch(); };
    session_close = calendar_close(ctx_.calendar);
    close_clock_ = new QTimer(this);
    close_clock_->setInterval(30000);
    connect(close_clock_, &QTimer::timeout, this, &OrdersPanel::refresh_close_banner);
    close_clock_->start();
    tabs_ = new QTabBar(this);
    for (const char* t : {"Working", "Filled", "Cancelled/Rejected", "Unknown", "Positions", "Transactions"}) tabs_->addTab(t);
    // The columns of the Positions or Transactions tab, at the end of the tab bar (the header's right-click menu does
    // the same).
    columns_btn_ = new QToolButton(this);
    columns_btn_->setObjectName("ordersColumns");
    columns_btn_->setText(QString::fromUtf8("\xE2\x9A\x99"));  // ⚙
    columns_btn_->setAutoRaise(true);
    columns_btn_->setToolTip("Choose the columns of this tab");
    auto* tab_row = new QHBoxLayout();
    tab_row->addWidget(tabs_, 1);
    tab_row->addWidget(columns_btn_);
    v->addLayout(tab_row);
    table_ = new QTableView(this);
    model_ = new OrdersModel(svc_, this);
    // Off: the Filled and Closed tabs show today's orders. On: they show every day the journal still has (a restart
    // leaves the earlier finished orders in the journal, so turning this on reads them in).
    earlier_ = new QCheckBox("Show earlier orders", this);
    earlier_->setObjectName("orders_show_earlier");
    earlier_->setToolTip("Also list the Filled and Closed orders from earlier days");
    top->insertWidget(2, earlier_);
    connect(earlier_, &QCheckBox::toggled, this, [this](bool on) {
        if (on && svc_ && !svc_->show_earlier())
            message_->setText("Orders from earlier years couldn't be read from the app's order record.");
        model_->set_show_earlier(on);
        refresh_counts();
    });
    table_->setModel(model_);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setSectionsMovable(true);
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    table_->setContextMenuPolicy(Qt::CustomContextMenu);
    // The broker portfolio's positions and executions, of the account chosen above.
    positions_ = new PositionsTable(ctx_, store::keys::orders_positions_layout.name, this);
    positions_->setObjectName("ordersPositions");
    positions_->set_account(QString());
    connect(positions_, &PositionsTable::open_symbol, this, &OrdersPanel::open_symbol);
    connect(positions_, &PositionsTable::add_to_watchlist, this, &OrdersPanel::add_to_watchlist);
    // The layout the Portfolio panel's Transactions tab kept is kept here.
    transactions_ = new TransactionsTable(ctx_, store::keys::portfolio_transactions_layout.name, this);
    transactions_->setObjectName("ordersTransactions");
    views_ = new QStackedWidget(this);
    views_->addWidget(table_);
    views_->addWidget(positions_);
    views_->addWidget(transactions_);
    v->addWidget(views_, 1);
    connect(columns_btn_, &QToolButton::clicked, this, [this] {
        auto* cols = tabs_->currentIndex() == kTransactionsTab ? transactions_->columns() : positions_->columns();
        cols->show_menu(columns_btn_->mapToGlobal(QPoint(0, columns_btn_->height())));
    });
    message_ = new QLabel(this);
    message_->setObjectName("orders_message");
    message_->setWordWrap(true);
    v->addWidget(message_);
    actions_row_ = new QWidget(this);
    auto* actions = new QHBoxLayout(actions_row_);
    actions->setContentsMargins(0, 0, 0, 0);
    amend_ = new QPushButton("Modify…", actions_row_);
    cancel_ = new QPushButton("Cancel", actions_row_);
    cancel_all_ = new QPushButton("Cancel all working", actions_row_);
    cancel_all_->setToolTip("Cancels this app's working orders in the selected account, one by one");
    check_ = new QPushButton("Check again", actions_row_);
    resolve_ = new QPushButton("Mark resolved…", actions_row_);
    for (auto* b : {amend_, cancel_, cancel_all_, check_, resolve_}) actions->addWidget(b);
    actions->addStretch(1);
    v->addWidget(actions_row_);

    connect(tabs_, &QTabBar::currentChanged, this, [this] {
        apply_view();
        Q_EMIT state_changed();
    });
    connect(accounts_, &QComboBox::currentIndexChanged, this, [this] {
        wanted_account_ = accounts_->currentData().toString();
        apply_view();
        Q_EMIT state_changed();
    });
    connect(refresh_, &QPushButton::clicked, this, [this] {
        if (!svc_) return;
        svc_->reconcile();
        message_->setText("Asked the broker for its orders and executions.");
    });
    connect(check_, &QPushButton::clicked, this, [this] {
        if (!svc_) return;
        const auto* o = svc_->order(selected_ref());
        svc_->reconcile(o ? o->broker : QString());
        message_->setText("Checking with the broker again…");
    });
    connect(amend_, &QPushButton::clicked, this, &OrdersPanel::amend_selected);
    connect(cancel_, &QPushButton::clicked, this, &OrdersPanel::cancel_selected);
    connect(cancel_all_, &QPushButton::clicked, this, &OrdersPanel::cancel_all);
    connect(resolve_, &QPushButton::clicked, this, &OrdersPanel::mark_resolved_selected);
    connect(table_, &QTableView::customContextMenuRequested, this, &OrdersPanel::context_menu);
    connect(table_->selectionModel(), &QItemSelectionModel::selectionChanged, this, &OrdersPanel::update_actions);
    connect(model_, &QAbstractItemModel::modelReset, this, &OrdersPanel::update_actions);
    if (svc_) {
        connect(svc_, &orders::OrderService::orders_changed, this, [this] {
            schedule_counts();
            update_actions();
        });
        connect(svc_, &orders::OrderService::order_changed, this, [this] { schedule_counts(); });  // the close warning too
        connect(svc_, &orders::OrderService::order_changed, model_, &OrdersModel::on_order_changed);
        connect(svc_, &orders::OrderService::accounts_changed, this, &OrdersPanel::refresh_accounts);
        connect(svc_, &orders::OrderService::unknown_changed, this, [this] {
            refresh_banner();
            schedule_counts();
        });
        connect(svc_, &orders::OrderService::dispatch_failed, this, [this](const QString&, const QString& msg) { message_->setText(msg); });
    }
    refresh_accounts();
    apply_view();
}

void OrdersPanel::refresh_accounts() {
    const QString want = wanted_account_;
    QSignalBlocker block(accounts_);
    accounts_->clear();
    accounts_->addItem("All accounts", QString());
    QStringList keys;
    if (svc_) {
        for (const auto& a : svc_->accounts())
            if (a.on_login) {
                accounts_->addItem(QString("%1 · %2").arg(base::mask_account(a.account), paper_text(a.paper)), a.key());
                keys << a.key();
            }
        for (const auto& o : svc_->orders())  // accounts with orders from an earlier login
            if (!keys.contains(key_of(o))) {
                keys << key_of(o);
                accounts_->addItem(base::mask_account(o.account) + " · earlier login", key_of(o));
            }
    }
    const int i = accounts_->findData(want);
    accounts_->setCurrentIndex(i >= 0 ? i : 0);
    block.unblock();
    apply_view();
}

bool OrdersPanel::order_tab() const { return tabs_->currentIndex() < kPositionsTab; }

void OrdersPanel::apply_view() {
    const QString key = accounts_->currentData().toString();
    const int tab = tabs_->currentIndex();
    table_->setColumnHidden(int(OrdersModel::columns().indexOf("Account")), !key.isEmpty());
    if (order_tab()) model_->set_view(OrdersModel::Tab(std::max(0, tab)), key);
    positions_->set_account(key);
    transactions_->set_account(key);
    views_->setCurrentWidget(tab == kPositionsTab ? static_cast<QWidget*>(positions_)
                             : tab == kTransactionsTab ? static_cast<QWidget*>(transactions_)
                                                       : static_cast<QWidget*>(table_));
    actions_row_->setVisible(order_tab());
    earlier_->setEnabled(order_tab());
    columns_btn_->setVisible(!order_tab());
    update_live();
    refresh_counts();
    update_actions();
}

void OrdersPanel::update_live() {
    if (ctx_.portfolio) ctx_.portfolio->hold_live(this, shown_ && tabs_->currentIndex() == kPositionsTab);
}

void OrdersPanel::schedule_counts() {
    if (counts_pending_) return;
    counts_pending_ = true;
    QTimer::singleShot(0, this, [this] {
        counts_pending_ = false;
        refresh_counts();
    });
}

void OrdersPanel::refresh_counts() {
    const QString key = accounts_->currentData().toString();
    static const char* names[] = {"Working", "Filled", "Cancelled/Rejected", "Unknown"};
    const auto n = model_->counts(key);
    for (int t = 0; t < 4; ++t) tabs_->setTabText(t, n[t] > 0 ? QString("%1 (%2)").arg(names[t]).arg(n[t]) : QString(names[t]));
    refresh_banner();
    refresh_close_banner();
}

void OrdersPanel::refresh_close_banner() {
    QStringList lines;
    if (svc_ && clock && session_close) {
        const auto list = expiring_brackets(svc_->orders(), clock(), session_close);
        // With more than one account, each line names its account.
        QSet<QString> accounts;
        for (const auto& e : list) accounts.insert(e.broker + "/" + e.account);
        for (const auto& e : list)
            lines << (accounts.size() > 1 ? QString("%1 %2: ").arg(e.broker, base::mask_account(e.account)) : QString()) + e.text;
    }
    lines.removeDuplicates();
    close_banner_->setText(lines.join("\n"));
    close_banner_->setVisible(!lines.isEmpty());
}

void OrdersPanel::refresh_banner() {
    const int unknown = svc_ ? svc_->unknown_count() : 0;
    banner_->setVisible(unknown > 0);
    if (unknown > 0)
        banner_->setText(QString("%1 order%2 Unknown: the app can't prove whether %3 filled, cancelled or rejected. "
                                 "Nothing is resent automatically. See the Unknown tab.")
                             .arg(unknown).arg(unknown == 1 ? " is" : "s are", unknown == 1 ? "it was" : "they were"));
    tabs_->setTabTextColor(OrdersModel::Unknown, unknown > 0 ? QColor("#b06000") : QColor());
}

void OrdersPanel::show_tab(OrdersModel::Tab tab) { tabs_->setCurrentIndex(int(tab)); }

void OrdersPanel::select_row(int row) { table_->selectRow(row); }

QString OrdersPanel::selected_ref() const {
    const auto rows = table_->selectionModel() ? table_->selectionModel()->selectedRows() : QModelIndexList{};
    if (rows.isEmpty()) return {};
    const auto* o = model_->order(rows.front().row());
    return o ? o->order_ref : QString();
}

void OrdersPanel::update_actions() {
    const auto* o = svc_ ? svc_->order(selected_ref()) : nullptr;
    const bool own_working = o && o->app_owned && o->working() && o->state != OrderState::Unknown;
    // The ticket edits limit and market orders only. A stop or stop-limit is changed from the chart (bracket plan B7)
    // and cancelled here; until then Modify is off for it, so the ticket never shows one as a limit order.
    // QB3: nor a leg of a bracket whose orders don't fit together (OrderService::bracket_problem).
    const bool odd_bracket = o && !o->request.bracket_id.isEmpty() && !svc_->bracket_problem(o->request.bracket_id).isEmpty();
    amend_->setEnabled(own_working && !o->pending_amend && ctx_.open_ticket && !market::has_stop(o->request.type) &&
                       !o->changed_outside && !odd_bracket);  // changed in TWS: only cancelled from here
    amend_->setToolTip(odd_bracket ? QString("This bracket's orders don't fit together: they can only be cancelled.") : QString());
    cancel_->setEnabled(o && o->cancellable());
    const bool unknown_tab = tabs_->currentIndex() == OrdersModel::Unknown;
    check_->setVisible(unknown_tab);
    resolve_->setVisible(unknown_tab);
    // The app's own orders only: one placed outside the app is the broker's to settle (DEF-09).
    resolve_->setEnabled(o && o->app_owned && o->state == OrderState::Unknown && !o->resolved);
    check_->setEnabled(svc_ && svc_->has_router());
    cancel_all_->setEnabled(cancellable_count(svc_, accounts_->currentData().toString()) > 0);
    cancel_all_->setToolTip(accounts_->currentData().toString().isEmpty() ? "Choose an account first"
                                                                           : "Cancels this app's working orders in the selected account, one by one");
}

void OrdersPanel::amend_selected() {
    const QString ref = selected_ref();
    if (ref.isEmpty() || !ctx_.open_ticket) return;
    TicketRequest r;
    r.amend_ref = ref;
    ctx_.open_ticket(r);
}

void OrdersPanel::cancel_selected() {
    if (!svc_) return;
    const QString ref = selected_ref();
    if (ref.isEmpty()) return;
    // A broker that cancels a whole bracket with one of its orders (Alpaca, B4): said, and asked, before it is sent.
    swa::orders::Draft d;
    d.kind = market::OrderOp::Cancel;
    d.target_ref = ref;
    // The questions this cancel raises; asked again while they changed during a question (an exit cancelled in TWS meanwhile).
    auto questions = [&] {
        QStringList q;
        for (const auto& i : svc_->validate(d))
            if (i.code == "bracket.cancel_all" || i.code == "bracket.exit_alone") q << i.code + '\n' + i.text;
        return q;
    };
    for (QStringList asked = questions(), now;; asked = now) {
        for (const auto& q : asked) {
            const QString code = q.section('\n', 0, 0), text = q.section('\n', 1);
            // A broker that cancels the whole bracket (B4); one exit alone (B8): what the position, or the entry, keeps.
            if (!ask(code == "bracket.cancel_all" ? "Cancel the whole bracket" : text.contains("both exits") ? "Cancel both exits" : "Cancel exit",
                     text))
                return;
        }
        now = questions();
        if (now == asked) break;
    }
    const auto res = svc_->cancel(ref);
    // A refusal the router gave at once is in res.message (and was already shown through dispatch_failed): keep it.
    message_->setText(res.sent ? QString("Cancel sent.") : res.message.isEmpty() ? QString("Not cancelled.") : res.message);
}

void OrdersPanel::cancel_all() {
    if (!svc_) return;
    const QString key = accounts_->currentData().toString();
    if (key.isEmpty()) return;
    const QString broker = key.section('/', 0, 0), account = key.section('/', 1);
    const int n = cancellable_count(svc_, key);
    if (n == 0) return;
    // A filled bracket's exits among them: the position they protect stays open with no exit; an Unknown entry (not
    // cancellable) may still fill with none (B8).
    QStringList exposed, unknown_entry;
    for (const auto& o : svc_->orders())
        if (o.broker == broker && o.account == account && o.app_owned && o.cancellable() && market::is_exit(o.request.bracket_role)) {
            const QString& sym = o.request.instrument.code;
            const auto* e = svc_->bracket_leg(o.request.bracket_id, market::BracketRole::Entry);
            if (bracket_position(*svc_, o.request.bracket_id).entry_filled > 1e-9 && !exposed.contains(sym)) exposed << sym;
            if (e && e->state == market::OrderState::Unknown && !unknown_entry.contains(sym)) unknown_entry << sym;
        }
    QString text = QString("Cancel this app's %1 working order%2 in %3? Orders placed outside the app are not touched.")
                       .arg(n).arg(n == 1 ? "" : "s", base::mask_account(account));
    if (!exposed.isEmpty())
        text += QString(" Bracket exits are among them: the %1 position%2 they protect stay%3 open with no exit.")
                    .arg(exposed.join(", "), exposed.size() == 1 ? "" : "s", exposed.size() == 1 ? "s" : "");
    if (!unknown_entry.isEmpty())
        text += QString(" A bracket entry on %1 is Unknown and may still fill: it would then have no exit.").arg(unknown_entry.join(", "));
    if (!ask("Cancel all working orders", text)) return;
    const auto sent = svc_->cancel_all_working(broker, account);
    message_->setText(QString("Cancel sent for %1 order%2.").arg(sent.size()).arg(sent.size() == 1 ? "" : "s"));
}

void OrdersPanel::mark_resolved_selected() {
    if (!svc_) return;
    const QString ref = selected_ref();
    const auto* o = svc_->order(ref);
    if (!o || o->state != OrderState::Unknown) return;
    if (!ask("Mark resolved",
             "Mark this order resolved? The app still can't prove what happened to it; it stays in the journal but no longer "
             "blocks a similar order. Check the broker (e.g. TWS) first."))
        return;
    svc_->mark_resolved(ref);
    message_->setText("Marked resolved.");
}

void OrdersPanel::context_menu(const QPoint& p) {
    const int row = table_->rowAt(p.y());
    if (row < 0) return;
    table_->selectRow(row);
    update_actions();
    QMenu m(this);
    if (amend_->isEnabled()) m.addAction("Modify…", this, &OrdersPanel::amend_selected);
    if (cancel_->isEnabled()) m.addAction("Cancel", this, &OrdersPanel::cancel_selected);
    if (resolve_->isVisible() && resolve_->isEnabled()) {
        m.addAction("Check again", check_, &QPushButton::click);
        m.addAction("Mark resolved…", this, &OrdersPanel::mark_resolved_selected);
    }
    if (m.isEmpty()) return;
    m.exec(table_->viewport()->mapToGlobal(p));
}

void OrdersPanel::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    // reqAllOpenOrders is a one-off snapshot: looking at the panel asks again.
    if (svc_ && svc_->has_router()) svc_->reconcile();
    shown_ = true;
    update_live();
}

void OrdersPanel::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    shown_ = false;  // hidden (a minimised window too) means no demand
    update_live();
}

QJsonObject OrdersPanel::state() const { return QJsonObject{{"account", wanted_account_}, {"tab", tabs_->currentIndex()}}; }

void OrdersPanel::restore(const QJsonObject& o) {
    wanted_account_ = o["account"].toString();
    refresh_accounts();
    tabs_->setCurrentIndex(std::clamp(o["tab"].toInt(0), 0, kTransactionsTab));
}

}  // namespace swa::ui
