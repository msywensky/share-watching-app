// SPDX-License-Identifier: Apache-2.0
#include "ui/portfolio_panel.hpp"

#include <QComboBox>
#include <QDateTime>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLocale>
#include <QMenu>
#include <QPainter>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTableView>
#include <QToolButton>
#include <QVBoxLayout>

#include <cmath>

#include "base/base.hpp"
#include "market/market.hpp"
#include "market/symbology.hpp"
#include "portfolio/portfolio.hpp"
#include "ui/column_chooser.hpp"
#include "ui/link_button.hpp"
#include "ui/order_ticket.hpp"
#include "ui/panels.hpp"

namespace swa::ui {

namespace {

const QString kDash = QString::fromUtf8("\xE2\x80\x94");  // —
const QColor kUp{38, 166, 154}, kDown{239, 83, 80}, kLiveDot{41, 98, 255};

QString money(std::optional<double> v, int decimals = 2) {
    if (!v || !std::isfinite(*v)) return kDash;
    return QLocale(QLocale::English).toString(*v, 'f', decimals);
}

// Prices: 2 decimals, up to 4 when the value needs them (option premiums, sub-dollar stocks).
QString price(std::optional<double> v) {
    if (!v || !std::isfinite(*v)) return kDash;
    const double x = *v;
    for (int d = 2; d <= 4; ++d)
        if (std::abs(x * std::pow(10.0, d) - std::round(x * std::pow(10.0, d))) < 1e-6) return QLocale(QLocale::English).toString(x, 'f', d);
    return QLocale(QLocale::English).toString(x, 'f', 4);
}

QString quantity(double q) {
    if (std::abs(q - std::round(q)) < 1e-9) return QLocale(QLocale::English).toString(qint64(std::llround(q)));
    return QLocale(QLocale::English).toString(q, 'f', 4);
}

QString paper_badge(hub::BrokerPaper p) {
    switch (p) {
        case hub::BrokerPaper::Paper: return "PAPER";
        case hub::BrokerPaper::Live: return "LIVE";
        default: return "UNKNOWN";
    }
}

QString age_text(Millis ms) {
    const qint64 s = std::max<qint64>(0, ms / 1000);
    return s < 60 ? QString("%1 s").arg(s) : QString("%1 min").arg(s / 60);
}

// Paints a small blue dot after a value that is a live mark (PositionsModel::kLiveRole).
class LiveDotDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter* p, const QStyleOptionViewItem& option, const QModelIndex& idx) const override {
        if (!idx.data(PositionsModel::kLiveRole).toBool()) {
            QStyledItemDelegate::paint(p, option, idx);
            return;
        }
        QStyleOptionViewItem o = option;
        o.rect.adjust(0, 0, -9, 0);
        QStyledItemDelegate::paint(p, o, idx);
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(Qt::NoPen);
        p->setBrush(kLiveDot);
        const QPointF c(option.rect.right() - 5.0, option.rect.center().y() + 0.5);
        p->drawEllipse(c, 2.5, 2.5);
        p->restore();
    }
};

}  // namespace

// ================================================================ PositionsModel
const QStringList& PositionsModel::all_columns() {
    static const QStringList c = {"Account", "Symbol", "Description", "Type", "Expiry", "Strike", "Qty", "Available", "Avg cost", "Last",
                                  "Mkt value", "Unrealised", "Unrealised %", "Day P&L", "Realised"};
    return c;
}

PositionsModel::PositionsModel(portfolio::BrokerPortfolioService* svc, QObject* parent) : LiveTableModel(parent), svc_(svc) { rebuild(); }

int PositionsModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : int(rows_.size()); }
int PositionsModel::columnCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : int(all_columns().size()); }

QVariant PositionsModel::headerData(int section, Qt::Orientation o, int role) const {
    if (o == Qt::Horizontal && role == Qt::DisplayRole && section >= 0 && section < all_columns().size()) return all_columns()[section];
    return {};
}

void PositionsModel::rebuild() {
    flush();
    beginResetModel();
    rows_.clear();
    if (svc_)
        for (int i = 0; i < int(svc_->rows().size()); ++i) {
            const auto& r = svc_->rows()[size_t(i)];
            if (account_ ? portfolio::BrokerPortfolioService::in_account(r, *account_) : svc_->in_view(r)) rows_.push_back(i);
        }
    endResetModel();
}

void PositionsModel::set_account(std::optional<QString> key) {
    if (key == account_) return;
    account_ = std::move(key);
    rebuild();
}

bool PositionsModel::all_accounts() const { return account_ ? account_->isEmpty() : svc_ && svc_->all_view(); }

void PositionsModel::on_row_changed(int service_index) {
    for (int r = 0; r < int(rows_.size()); ++r)
        if (rows_[size_t(r)] == service_index) mark_changed(r);
}

const portfolio::PositionRow* PositionsModel::row(int r) const {
    if (!svc_ || r < 0 || r >= int(rows_.size())) return nullptr;
    const int i = rows_[size_t(r)];
    return i < int(svc_->rows().size()) ? &svc_->rows()[size_t(i)] : nullptr;
}

QString PositionsModel::cell_text(int r, const QString& col) const {
    const auto* row = this->row(r);
    if (!row) return {};
    const auto& p = row->pos;
    const auto& in = row->instrument;
    const bool option = p.kind == InstrumentKind::Option;
    if (col == "Account") return base::mask_account(p.account);
    if (col == "Symbol") return option && in ? in->display_name() : p.symbol;
    if (col == "Description") {
        if (!p.kind) return p.description;
        if (in && !option) return in->name;
        return {};
    }
    if (col == "Type") {
        if (!p.kind) return "Other";
        if (option) return in && in->right == 'P' ? "Put" : "Call";
        return in && in->kind == InstrumentKind::Etf ? "ETF" : "Stock";
    }
    if (col == "Expiry") return option && in && in->expiry.isValid() ? in->expiry.toString("yyyy-MM-dd") : QString();
    if (col == "Strike") return option && in ? price(in->strike) : QString();
    if (col == "Qty") return quantity(p.qty);
    if (col == "Available") return p.available ? quantity(*p.available) : kDash;
    if (col == "Avg cost") return price(p.avg_cost);
    if (col == "Last") return price(row->last());
    if (col == "Mkt value") return money(row->market_value());
    if (col == "Unrealised") return money(row->unrealised());
    if (col == "Unrealised %") {
        const auto v = row->unrealised_pct();
        return v ? QLocale(QLocale::English).toString(*v, 'f', 2) + "%" : kDash;
    }
    if (col == "Day P&L") return money(p.day_pnl);
    if (col == "Realised") return money(p.realised);
    return {};
}

QString PositionsModel::tool_tip(int r, const QString& col) const {
    const auto* row = this->row(r);
    if (!row) return {};
    static const QStringList marked = {"Last", "Mkt value", "Unrealised", "Unrealised %"};
    if (marked.contains(col)) {
        if (row->live())
            return QString("Live mark: the %1, %2 old. The broker's own value replaces it when it arrives.")
                .arg(row->mark->basis == "mid" ? "mid of bid and ask" : "last trade", age_text(QDateTime::currentMSecsSinceEpoch() - row->mark->time));
        if (row->delayed) return "The broker's value. No live mark: this symbol's data is delayed.";
        if (!row->pos.kind) return "The broker's value (no live mark for this kind of position).";
        return "The broker's value.";
    }
    if (col == "Day P&L" && !row->pos.day_pnl) return "Not reported by the broker for this position (brokers may report day P&L for a limited number of positions).";
    if (col == "Realised" && !row->pos.realised) return "Not reported by the broker for this position.";
    return {};
}

QVariant PositionsModel::data(const QModelIndex& idx, int role) const {
    if (!idx.isValid() || idx.column() >= all_columns().size()) return {};
    const QString& col = all_columns()[idx.column()];
    const auto* row = this->row(idx.row());
    if (!row) return {};
    switch (role) {
        case Qt::DisplayRole: return cell_text(idx.row(), col);
        case Qt::ToolTipRole: {
            const QString t = tool_tip(idx.row(), col);
            return t.isEmpty() ? QVariant() : QVariant(t);
        }
        case Qt::TextAlignmentRole: {
            static const QStringList left = {"Account", "Symbol", "Description", "Type", "Expiry"};
            return int(left.contains(col) ? Qt::AlignLeft | Qt::AlignVCenter : Qt::AlignRight | Qt::AlignVCenter);
        }
        case Qt::ForegroundRole: {
            std::optional<double> v;
            if (col == "Unrealised" || col == "Unrealised %") v = row->unrealised();
            else if (col == "Day P&L") v = row->pos.day_pnl;
            else if (col == "Realised") v = row->pos.realised;
            if (v && std::isfinite(*v) && *v != 0) return *v > 0 ? kUp : kDown;
            return {};
        }
        case kLiveRole: return (col == "Last" || col == "Mkt value" || col == "Unrealised" || col == "Unrealised %") && row->live();
        default: return {};
    }
}

// ================================================================ TransactionsModel
const QStringList& TransactionsModel::all_columns() {
    static const QStringList c = {"Time", "Account", "Symbol", "Side", "Qty", "Price", "Commission"};
    return c;
}

int TransactionsModel::columnCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : int(all_columns().size()); }

QVariant TransactionsModel::headerData(int section, Qt::Orientation o, int role) const {
    if (o == Qt::Horizontal && role == Qt::DisplayRole && section >= 0 && section < all_columns().size()) return all_columns()[section];
    return {};
}

void TransactionsModel::set_executions(const QVector<market::Execution>& list) {
    beginResetModel();
    rows_ = list;
    endResetModel();
}

QString TransactionsModel::cell_text(int r, const QString& col) const {
    if (r < 0 || r >= int(rows_.size())) return {};
    const auto& e = rows_[r];
    if (col == "Time") return QDateTime::fromMSecsSinceEpoch(e.time).toString("yyyy-MM-dd HH:mm:ss");
    if (col == "Account") return base::mask_account(e.account);
    if (col == "Symbol") {
        if (auto occ = market::symbology::parse_occ(e.symbol)) return market::symbology::occ_display(*occ);
        return e.symbol;
    }
    if (col == "Side") return e.side == market::Side::Buy ? "Buy" : "Sell";
    if (col == "Qty") return quantity(e.qty);
    if (col == "Price") return price(e.price);
    if (col == "Commission") return e.commission ? money(e.commission) : kDash;
    return {};
}

QVariant TransactionsModel::data(const QModelIndex& idx, int role) const {
    if (!idx.isValid() || idx.row() >= int(rows_.size()) || idx.column() >= all_columns().size()) return {};
    const QString& col = all_columns()[idx.column()];
    switch (role) {
        case Qt::DisplayRole: return cell_text(idx.row(), col);
        case Qt::TextAlignmentRole:
            return int((col == "Qty" || col == "Price" || col == "Commission" ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
        case Qt::ForegroundRole:
            if (col == "Side") return rows_[idx.row()].side == market::Side::Buy ? kUp : kDown;
            return {};
        case Qt::ToolTipRole:
            if (col == "Commission" && !rows_[idx.row()].commission) return "Not reported by the broker";
            return {};
        default: return {};
    }
}

// ================================================================ PositionsTable
PositionsTable::PositionsTable(AppContext& ctx, const QString& layout_key, QWidget* parent) : QTableView(parent), ctx_(ctx) {
    auto* svc = ctx_.portfolio;
    model_ = new PositionsModel(svc, this);
    setModel(model_);
    setItemDelegate(new LiveDotDelegate(this));
    setSelectionBehavior(QAbstractItemView::SelectRows);
    setSelectionMode(QAbstractItemView::SingleSelection);
    verticalHeader()->hide();
    setWordWrap(false);
    setContextMenuPolicy(Qt::CustomContextMenu);
    ColumnChooser::Options options;
    options.view_dependent = {{"Account", "All view only"}};
    cols_ = new ColumnChooser(this, ctx_.user, layout_key, options);
    connect(this, &QTableView::customContextMenuRequested, this, &PositionsTable::context_menu);
    connect(this, &QTableView::doubleClicked, this, [this](const QModelIndex& i) {
        if (const auto* r = model_->row(i.row()); r && r->instrument) {
            const Instrument t = chart_target(*r->instrument);
            if (t.valid()) Q_EMIT open_symbol(t, false);
        }
    });
    if (svc) {
        // The service's selected view changing (the Portfolio panel's account choice) rebuilds too.
        connect(svc, &portfolio::BrokerPortfolioService::positions_changed, this, &PositionsTable::rebuild);
        connect(svc, &portfolio::BrokerPortfolioService::row_changed, model_, &PositionsModel::on_row_changed);
    }
    rebuild();
}

void PositionsTable::rebuild() {
    model_->rebuild();
    // The Account column only when every account's rows show (the user's choice of columns is kept apart from this).
    cols_->set_forced_hidden("Account", !model_->all_accounts());
}

void PositionsTable::set_account(std::optional<QString> key) {
    if (key == model_->account()) return;
    model_->set_account(std::move(key));
    rebuild();
}

Instrument PositionsTable::chart_target(const Instrument& in) const {
    if (!in.is_option()) return in;
    if (in.underlying)
        if (auto u = ctx_.master->by_id(in.underlying)) return *u;
    // Else the stock its root names by the shared rule (0016 C2), as the chart and the trade markers do: DEMO1's options
    // under DEMO1, SPXW's under SPX, AAPL1's under AAPL.
    if (!in.option_root.isEmpty())
        if (auto u = ctx_.master->resolve(ctx_.master->underlying_of_root(in.option_root))) return *u;
    return {};
}

void PositionsTable::context_menu(const QPoint& p) {
    const auto* r = model_->row(rowAt(p.y()));
    if (!r || !r->instrument) return;  // other kinds of position: no chart, no watchlist
    const Instrument in = *r->instrument;
    const Instrument target = chart_target(in);
    QMenu m(this);
    auto* open = m.addAction(in.is_option() ? "Chart the underlying" : "Open in active window");
    auto* open_new = m.addAction(in.is_option() ? "Chart the underlying in a new window" : "Open in new window");
    open->setEnabled(target.valid());
    open_new->setEnabled(target.valid());
    m.addSeparator();
    auto* watch = m.addAction("Add to watchlist");
    QAction* trade = nullptr;
    QAction* close = nullptr;
    if (trading_available(ctx_)) {
        m.addSeparator();
        trade = m.addAction("Trade…");
        close = m.addAction("Close position…");
        close->setEnabled(r->pos.qty != 0);
    }
    const QString broker = r->broker, account = r->pos.account;
    const double qty = r->pos.qty;
    auto* chosen = m.exec(viewport()->mapToGlobal(p));
    if (!chosen) return;
    if (chosen == open) Q_EMIT open_symbol(target, false);
    else if (chosen == open_new) Q_EMIT open_symbol(target, true);
    else if (chosen == watch) Q_EMIT add_to_watchlist(in);
    else if (chosen == trade || chosen == close) {
        TicketRequest t;
        t.instrument = in;
        t.broker = broker;
        t.account = account;
        if (chosen == close) {
            t.side = qty > 0 ? TicketRequest::Side::Sell : TicketRequest::Side::Buy;
            t.quantity = std::fabs(qty);
        }
        ctx_.open_ticket(t);
    }
}

// ================================================================ TransactionsTable
TransactionsTable::TransactionsTable(AppContext& ctx, const QString& layout_key, QWidget* parent)
    : QTableView(parent), svc_(ctx.portfolio) {
    model_ = new TransactionsModel(this);
    setModel(model_);
    setSelectionBehavior(QAbstractItemView::SelectRows);
    verticalHeader()->hide();
    setWordWrap(false);
    setToolTip("The executions the broker reports (how many days back depends on the broker)");
    ColumnChooser::Options options;
    options.view_dependent = {{"Account", "All view only"}};
    options.fit_to_contents = true;
    cols_ = new ColumnChooser(this, ctx.user, layout_key, options);
    if (svc_) connect(svc_, &portfolio::BrokerPortfolioService::executions_changed, this, &TransactionsTable::refresh);
    refresh();
}

void TransactionsTable::set_account(const QString& key) {
    if (key == account_) return;
    account_ = key;
    refresh();
}

void TransactionsTable::refresh() {
    model_->set_executions(svc_ ? svc_->executions_in(account_) : QVector<market::Execution>());
    cols_->set_forced_hidden("Account", !account_.isEmpty());
    cols_->refit();
}

// ================================================================ PortfolioPanel
PortfolioPanel::PortfolioPanel(AppContext& ctx, QWidget* parent) : QWidget(parent), ctx_(ctx), svc_(ctx.portfolio) {
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(2, 2, 2, 12);
    auto* bar = new QHBoxLayout();
    link_btn_ = new LinkButton(this);
    connect(link_btn_, &LinkButton::group_chosen, this, [this](int g) {
        set_link_group(g);
        Q_EMIT state_changed();
    });
    bar->addWidget(link_btn_);
    accounts_ = new QComboBox(this);
    accounts_->setObjectName("portfolioAccounts");
    accounts_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    accounts_->setToolTip("The account to show: all of the current broker login's accounts, or one");
    bar->addWidget(accounts_);
    bar->addStretch(1);
    v->addLayout(bar);

    pages_ = new QStackedWidget(this);
    v->addWidget(pages_, 1);
    // Page 0: no broker.
    placeholder_ = new QLabel(portfolio::no_broker_text(svc_ ? svc_->connect_hints() : QStringList{}), this);
    placeholder_->setObjectName("portfolioPlaceholder");
    placeholder_->setWordWrap(true);
    placeholder_->setAlignment(Qt::AlignCenter);
    pages_->addWidget(placeholder_);
    // Page 1: the portfolio.
    auto* page = new QWidget(this);
    auto* pv = new QVBoxLayout(page);
    pv->setContentsMargins(0, 0, 0, 0);
    auto* grid = new QGridLayout();
    grid->setHorizontalSpacing(14);
    const QStringList fields = {"Net liq", "Cash", "Buying power", "Maint. margin", "Day P&L", "Unrealised", "Realised"};
    for (int i = 0; i < fields.size(); ++i) {
        auto* name = new QLabel(fields[i], page);
        name->setStyleSheet("color: gray;");
        auto* value = new QLabel(kDash, page);
        value->setObjectName("portfolioSummary_" + fields[i]);
        value->setTextInteractionFlags(Qt::TextSelectableByMouse);
        grid->addWidget(name, (i / 4) * 2, i % 4);
        grid->addWidget(value, (i / 4) * 2 + 1, i % 4);
        summary_.push_back({fields[i], value});
    }
    pv->addLayout(grid);
    tabs_ = new QTabWidget(page);
    table_ = new PositionsTable(ctx_, "portfolio_positions_layout", page);
    table_->setObjectName("portfolioPositions");
    connect(table_, &PositionsTable::open_symbol, this, &PortfolioPanel::open_symbol);
    connect(table_, &PositionsTable::add_to_watchlist, this, &PortfolioPanel::add_to_watchlist);
    tabs_->addTab(table_, "Positions");
    // The table's columns, from the end of the tab bar (the header's right-click menu does the same).
    columns_btn_ = new QToolButton(tabs_);
    columns_btn_->setObjectName("portfolioColumns");
    columns_btn_->setText(QString::fromUtf8("\xE2\x9A\x99"));  // ⚙
    columns_btn_->setAutoRaise(true);
    columns_btn_->setToolTip("Choose the columns of this tab");
    tabs_->setCornerWidget(columns_btn_, Qt::TopRightCorner);
    connect(columns_btn_, &QToolButton::clicked, this,
            [this] { table_->columns()->show_menu(columns_btn_->mapToGlobal(QPoint(0, columns_btn_->height()))); });
    pv->addWidget(tabs_, 1);
    pages_->addWidget(page);

    connect(accounts_, &QComboBox::activated, this, [this](int i) {
        if (!svc_) return;
        wanted_account_ = accounts_->itemData(i).toString();
        svc_->set_selected(wanted_account_);
        Q_EMIT state_changed();
    });
    if (svc_) {
        connect(svc_, &portfolio::BrokerPortfolioService::accounts_changed, this, [this] {
            refresh_accounts();
            refresh_page();
        });
        connect(svc_, &portfolio::BrokerPortfolioService::summary_changed, this, [this] { refresh_summary(); });
    }
    set_link_group(0);
    refresh_accounts();
    refresh_summary();
    refresh_page();
}

void PortfolioPanel::refresh_page() {
    const bool any = svc_ && svc_->has_broker();
    if (!any) placeholder_->setText(portfolio::no_broker_text(svc_ ? svc_->connect_hints() : QStringList{}));
    else if (!svc_->connected())
        placeholder_->setText("Not connected to the broker.\nPositions, balances and P&L appear once it is connected.");
    const bool show = any && svc_->connected();
    pages_->setCurrentIndex(show ? 1 : 0);
    accounts_->setVisible(show);
}

void PortfolioPanel::refresh_accounts() {
    const QSignalBlocker block(accounts_);
    accounts_->clear();
    if (!svc_) return;
    const auto list = svc_->accounts();
    accounts_->addItem(list.size() == 1 ? "All (1 account)" : QString("All (%1 accounts)").arg(list.size()), QString());
    for (const auto& a : list) {
        accounts_->addItem(QString("%1  %2").arg(base::mask_account(a.account), paper_badge(a.paper)), a.key());
        accounts_->setItemData(accounts_->count() - 1,
                               a.paper == hub::BrokerPaper::Paper  ? QColor(41, 98, 255)
                               : a.paper == hub::BrokerPaper::Live ? kDown
                                                                   : QColor(255, 152, 0),
                               Qt::ForegroundRole);
    }
    // A restored or earlier choice comes back when its account is on this login.
    const int want = accounts_->findData(wanted_account_);
    if (want > 0 && svc_->selected() != wanted_account_) svc_->set_selected(wanted_account_);
    const int cur = accounts_->findData(svc_->selected());
    accounts_->setCurrentIndex(cur >= 0 ? cur : 0);
}

QString PortfolioPanel::summary_text(const QString& field) const {
    for (const auto& [name, label] : summary_)
        if (name == field) return label->text();
    return {};
}

void PortfolioPanel::refresh_summary() {
    if (!svc_) return;
    const auto v = svc_->summary();
    auto value = [&](const QString& field) -> std::optional<double> {
        if (field == "Net liq") return v.net_liquidation;
        if (field == "Cash") return v.cash;
        if (field == "Buying power") return v.buying_power;
        if (field == "Maint. margin") return v.maintenance_margin;
        if (field == "Day P&L") return v.day_pnl;
        if (field == "Unrealised") return v.unrealised;
        if (field == "Realised") return v.realised;
        return std::nullopt;
    };
    for (auto& [name, label] : summary_) {
        if (v.mixed_currencies) {
            label->setText("mixed currencies");
            label->setToolTip("The accounts in this view report different currencies: no total without conversion.");
            label->setStyleSheet({});
            continue;
        }
        const auto x = value(name);
        label->setText(x ? money(x) + (v.currency.isEmpty() ? QString() : " " + v.currency) : kDash);
        label->setToolTip(x ? QString() : "Not reported by the broker");
        const bool signed_field = name == "Day P&L" || name == "Unrealised" || name == "Realised";
        if (signed_field && x && *x != 0) label->setStyleSheet(QString("color: %1;").arg((*x > 0 ? kUp : kDown).name()));
        else label->setStyleSheet({});
    }
}

void PortfolioPanel::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    if (svc_) svc_->hold_live(this, true);
}

void PortfolioPanel::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    if (svc_) svc_->hold_live(this, false);  // hidden means no demand
}

int PortfolioPanel::link_group() const { return link_btn_->group(); }

void PortfolioPanel::set_link_group(int g) {
    link_btn_->set_group(g);
    link_btn_->setToolTip(QString("Symbol-link group: %1. ").arg(link_name(link_btn_->group())) +
                          (link_btn_->group() == 0 ? "Clicked positions go to the chart that last had focus."
                                                   : "Clicked positions go to the charts in this colour."));
}

QJsonObject PortfolioPanel::state() const {
    return QJsonObject{{"link", link_btn_->group()}, {"account", svc_ ? svc_->selected() : wanted_account_}};
}

void PortfolioPanel::restore(const QJsonObject& o) {
    set_link_group(o["link"].toInt(0));
    wanted_account_ = o["account"].toString();
    refresh_accounts();
}

}  // namespace swa::ui
