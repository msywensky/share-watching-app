// SPDX-License-Identifier: Apache-2.0
#include "ui/trade_history_panel.hpp"

#include <QButtonGroup>
#include <QColor>
#include <QComboBox>
#include <QDateTime>
#include <QEvent>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QResizeEvent>
#include <QScrollArea>
#include <QSet>
#include <QSplitter>
#include <QTableView>
#include <QTimeZone>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "base/base.hpp"
#include "market/market.hpp"
#include "market/registry.hpp"
#include "trades/trade_history.hpp"
#include "ui/flow_layout.hpp"
#include "ui/pnl_calendar.hpp"
#include "ui/pnl_charts.hpp"

namespace swa::ui {

namespace {

QString kind_name(trades::KindFilter k) {
    switch (k) {
        case trades::KindFilter::Options: return "options";
        case trades::KindFilter::Stocks: return "stocks";
        default: return "all";
    }
}

trades::KindFilter kind_from(const QString& s) {
    if (s == "options") return trades::KindFilter::Options;
    if (s == "stocks") return trades::KindFilter::Stocks;
    return trades::KindFilter::All;
}

QString badge(market::PaperFlag p) {
    switch (p) {
        case market::PaperFlag::Paper: return "PAPER";
        case market::PaperFlag::Live: return "LIVE";
        default: return {};  // listed last, without a badge (0015)
    }
}

const char* kNotRecorded =
    "This page shows the fills this app recorded, live or in a broker's reconcile; fills from before you used it, or from "
    "while it was closed longer than the broker keeps them, aren't included.";

const QLocale& en_us() {
    static const QLocale l(QLocale::English, QLocale::UnitedStates);
    return l;
}

QString plural(int n, const char* one, const char* many) { return QString("%1 %2").arg(en_us().toString(n), n == 1 ? one : many); }

}  // namespace

// ================================================================ the day's trades
DayTradesModel::DayTradesModel(std::function<qint64(Millis)> to_local, QObject* parent)
    : QAbstractTableModel(parent), to_local_(std::move(to_local)) {}

void DayTradesModel::set_trades(QVector<trades::Trade> list, bool week) {
    beginResetModel();
    rows_ = std::move(list);
    week_ = week;
    endResetModel();
}

void DayTradesModel::set_style(const PnlStyle& s) {
    style_ = s;
    if (!rows_.isEmpty()) Q_EMIT dataChanged(index(0, 0), index(rows_.size() - 1, ColumnCount - 1));
}

int DayTradesModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : rows_.size(); }
int DayTradesModel::columnCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : ColumnCount; }

QVariant DayTradesModel::headerData(int section, Qt::Orientation o, int role) const {
    if (o != Qt::Horizontal) return {};
    static const char* names[] = {"Time", "Contract", "Side", "Qty", "Entry / Exit", "Hold", "Fees", "Net P&L"};
    if (role == Qt::DisplayRole && section >= 0 && section < ColumnCount) return QString(names[section]);
    if (role == Qt::TextAlignmentRole) return section >= Qty ? int(Qt::AlignRight | Qt::AlignVCenter) : int(Qt::AlignLeft | Qt::AlignVCenter);
    return {};
}

QString DayTradesModel::cell_text(int row, int col) const {
    const auto& t = rows_[row];
    switch (col) {
        case Time: {
            const auto dt = QDateTime::fromMSecsSinceEpoch(to_local_(t.open_time), QTimeZone::UTC);
            if (t.open_date != t.close_date) return en_us().toString(dt, "d MMM HH:mm");  // opened on an earlier day
            return en_us().toString(dt, week_ ? "ddd HH:mm" : "HH:mm");
        }
        case Contract: {
            QString c = trades::contract_label(t);
            if (t.expired) c += QString::fromUtf8(" · Expired");
            if (t.check != trades::Trade::Check::None) c += QString::fromUtf8(" · Check");
            return c;
        }
        case Side: return trades::side_label(t);
        case Qty: return count(t.qty);
        case EntryExit: return price(t.entry) + " / " + price(t.exit);
        case Hold: return trades::hold_label(t.hold());
        case Fees:
            switch (t.fee_state) {
                case trades::FeeState::Estimated: return QString::fromUtf8("≈") + en_us().toString(t.fees, 'f', 2);
                case trades::FeeState::Pending: return "pending";
                case trades::FeeState::NotReported: return QString::fromUtf8("—");
                default: return en_us().toString(t.fees, 'f', 2);
            }
        case Net: return money(t.net);
        default: return {};
    }
}

QString DayTradesModel::tool_tip(int row, int col) const {
    const auto& t = rows_[row];
    auto when = [this](Millis ms) {
        return en_us().toString(QDateTime::fromMSecsSinceEpoch(to_local_(ms), QTimeZone::UTC), "d MMM yyyy HH:mm");
    };
    switch (col) {
        case Time: return QString("Opened %1, closed %2 (New York)").arg(when(t.open_time), when(t.close_time));
        case Contract: {
            QStringList tip;
            if (t.option) tip << t.symbol;
            if (t.expired) tip << QString("Expired (estimated): closed at %1 at the regular close on %2").arg(price(t.exit), en_us().toString(t.expiry, "d MMM yyyy"));
            if (t.am_settled) tip << "Approximate: AM-settled, so the settlement value comes from the next morning's opening prices";
            if (t.check == trades::Trade::Check::MayBeExercised) tip << "Check: in the money at expiry; it may have been exercised or assigned";
            if (t.check == trades::Trade::Check::CashValueUnknown) tip << "Check: settled in cash, value unknown (no index close in the history cache)";
            if (t.multiplier_assumed) tip << QString("Multiplier %1 assumed").arg(t.multiplier);
            return tip.join("\n");
        }
        case Fees:
            switch (t.fee_state) {
                case trades::FeeState::Estimated: return "Estimated from the fee rate in Settings → Trading";
                case trades::FeeState::Pending: return "The broker hasn't reported this commission yet";
                case trades::FeeState::NotReported:
                    return t.fees > 0 ? QString("Not every fill's fee is known (%1 known)").arg(money_abs(t.fees))
                                      : "The broker doesn't report commissions and no fee rate is set (Settings → Trading)";
                default: return {};
            }
        case Net: return QString("Gross %1 · Fees %2").arg(money(t.gross), money_abs(t.fees));
        default: return {};
    }
}

QVariant DayTradesModel::data(const QModelIndex& idx, int role) const {
    if (!idx.isValid() || idx.row() >= rows_.size()) return {};
    const int col = idx.column();
    switch (role) {
        case Qt::DisplayRole: return cell_text(idx.row(), col);
        case Qt::ToolTipRole: {
            const QString tip = tool_tip(idx.row(), col);
            return tip.isEmpty() ? QVariant() : QVariant(tip);
        }
        case Qt::TextAlignmentRole: return col >= Qty ? int(Qt::AlignRight | Qt::AlignVCenter) : int(Qt::AlignLeft | Qt::AlignVCenter);
        case Qt::ForegroundRole:
            if (col == Net) return style_.color(rows_[idx.row()].net);
            if (col == Fees && rows_[idx.row()].fee_state != trades::FeeState::Reported) return style_.muted;
            return {};
        case Qt::FontRole:
            if (col == Time || col >= Qty) return tabular(QFont());
            return {};
        default: return {};
    }
}

// ================================================================ the page

QFrame* TradeHistoryPanel::section(const QString& title, const QString& object_name, QVBoxLayout** body) {
    auto* box = new QFrame;
    box->setObjectName(object_name);
    box->setFrameShape(QFrame::StyledPanel);
    box->setAccessibleName(title);
    auto* v = new QVBoxLayout(box);
    v->setContentsMargins(12, 10, 12, 10);
    auto* t = new QLabel(title, box);
    t->setObjectName(object_name + "_title");
    QFont f = t->font();
    f.setBold(true);
    t->setFont(f);
    v->addWidget(t);
    if (body) *body = v;
    return box;
}

TradeHistoryPanel::TradeHistoryPanel(AppContext& ctx, QWidget* parent) : QWidget(parent), ctx_(ctx), svc_(ctx.trade_history) {
    setObjectName("trade_history");
    ask = [this](const QString& title, const QString& text) {
        return QMessageBox::question(this, title, text, QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
    };
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(10, 8, 10, 8);
    outer->setSpacing(8);

    // The filter bar ------------------------------------------------------------------------------------------------
    // The filters wrap onto a second row when narrow: their width never holds the page (or, through the main window's
    // stack, the Charts view) wide. The badge and Refresh stay on the right.
    auto* bar = new QHBoxLayout;
    bar->setSpacing(8);
    filters_ = new QWidget(this);
    filters_->setObjectName("filters");
    auto* flow = new FlowLayout(filters_, 8);
    flow->setContentsMargins(0, 0, 0, 0);
    timeframe_bar_ = new QWidget(this);
    timeframe_bar_->setObjectName("timeframes");
    auto* tl = new QHBoxLayout(timeframe_bar_);
    tl->setContentsMargins(0, 0, 0, 0);
    tl->setSpacing(0);
    timeframes_ = new QButtonGroup(this);
    timeframes_->setExclusive(true);
    timeframe_bar_->setToolTip(kNotRecorded);
    flow->addWidget(timeframe_bar_);
    month_ = new QComboBox(this);
    month_->setObjectName("month");
    month_->setAccessibleName("Month");
    month_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    flow->addWidget(month_);
    // The account box and its Clear history (D18) are one item of the flow, so the button always sits beside the account
    // it clears and wraps with it.
    auto* account_group = new QWidget(this);
    account_group->setObjectName("account_group");
    auto* ag = new QHBoxLayout(account_group);
    ag->setContentsMargins(0, 0, 0, 0);
    ag->setSpacing(4);
    account_ = new QComboBox(account_group);
    account_->setObjectName("account");
    account_->setAccessibleName("Account");
    account_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    account_->setMinimumContentsLength(14);
    ag->addWidget(account_);
    // Enabled for a paper account only; the arrow's menu holds Restore.
    clear_ = new QToolButton(account_group);
    clear_->setObjectName("clear_history");
    clear_->setText(QString::fromUtf8("Clear history…"));
    clear_->setPopupMode(QToolButton::MenuButtonPopup);
    auto* clear_menu = new QMenu(clear_);
    restore_ = clear_menu->addAction("Restore cleared history");
    restore_->setObjectName("restore_history");
    clear_->setMenu(clear_menu);
    clear_->setEnabled(false);
    ag->addWidget(clear_);
    flow->addWidget(account_group);
    ticker_ = new QComboBox(this);
    ticker_->setObjectName("ticker");
    ticker_->setAccessibleName("Ticker");
    ticker_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    ticker_->setMinimumContentsLength(10);
    flow->addWidget(ticker_);
    auto* kind_bar = new QWidget(this);
    kind_bar->setObjectName("kinds");
    auto* kl = new QHBoxLayout(kind_bar);
    kl->setContentsMargins(0, 0, 0, 0);
    kl->setSpacing(0);
    kinds_ = new QButtonGroup(this);
    kinds_->setExclusive(true);
    for (auto [label, kind] : {std::pair{"Options", trades::KindFilter::Options}, std::pair{"Stocks", trades::KindFilter::Stocks},
                               std::pair{"All", trades::KindFilter::All}}) {
        auto* b = new QToolButton(kind_bar);
        b->setText(label);
        b->setCheckable(true);
        b->setAutoRaise(false);
        b->setObjectName(QString("kind_") + kind_name(kind));
        kinds_->addButton(b, int(kind));
        kl->addWidget(b);
    }
    kinds_->button(int(trades::KindFilter::All))->setChecked(true);  // D1: All by default
    flow->addWidget(kind_bar);
    bar->addWidget(filters_, 1);
    completeness_ = new QLabel(this);
    completeness_->setObjectName("completeness");
    completeness_->setAccessibleName("Completeness warning");
    completeness_->hide();
    bar->addWidget(completeness_);
    refresh_ = new QToolButton(this);
    refresh_->setObjectName("refresh");
    refresh_->setText(QString::fromUtf8("⟳ Refresh"));
    refresh_->setToolTip("Read every recorded fill again");
    bar->addWidget(refresh_);
    outer->addLayout(bar);

    // The states, then the page ----------------------------------------------------------------------------------------
    message_ = new QLabel(this);
    message_->setObjectName("message");
    message_->setWordWrap(true);
    message_->setAlignment(Qt::AlignCenter);
    message_->setForegroundRole(QPalette::PlaceholderText);
    message_->setMargin(40);
    outer->addWidget(message_);

    scroll_ = new QScrollArea(this);
    scroll_->setObjectName("page");
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);  // a window narrower than the calendar scrolls
    auto* content = new QWidget;
    auto* cv = new QVBoxLayout(content);
    cv->setContentsMargins(0, 0, 0, 0);
    cv->setSpacing(10);
    kpi_row_ = new QWidget(content);
    kpi_row_->setObjectName("kpi_row");
    auto* kr = new QGridLayout(kpi_row_);
    kr->setContentsMargins(0, 0, 0, 0);
    kr->setSpacing(10);
    cards_ = {card("net", "Net P&L", {"won_lost", "win_rate", "profit_factor", "trades", "fees"}),
              card("avg", "Avg day / trade", {"trade", "win_loss", "hold"}), card("med", "Med day / trade", {"trade", "win_loss", "hold"}),
              card("drawdown", "Drawdown", {"win", "loss"}), card("options", "Options volume", {"zero_dte"})};
    place_cards(5);
    cv->addWidget(kpi_row_);

    splitter_ = new QSplitter(Qt::Horizontal, content);
    splitter_->setObjectName("columns");
    splitter_->setChildrenCollapsible(false);
    left_ = new QWidget(splitter_);
    left_->setObjectName("left_column");
    auto* lv = new QVBoxLayout(left_);
    lv->setContentsMargins(0, 0, 0, 0);
    lv->setSpacing(10);
    QVBoxLayout* cal_body = nullptr;
    calendar_box_ = section("P&L calendar", "calendar_section", &cal_body);
    calendar_box_->findChild<QLabel*>("calendar_section_title")->hide();  // the calendar's own title names the month
    calendar_ = new PnlCalendar(calendar_box_);
    cal_body->addWidget(calendar_);
    lv->addWidget(calendar_box_);
    // The day's trades: a header that collapses the table.
    day_box_ = new QFrame(left_);
    day_box_->setObjectName("day_section");
    day_box_->setFrameShape(QFrame::StyledPanel);
    day_box_->setAccessibleName("Trades for the chosen day");
    auto* dv = new QVBoxLayout(day_box_);
    dv->setContentsMargins(12, 8, 12, 10);
    day_header_ = new QToolButton(day_box_);
    day_header_->setObjectName("day_header");
    day_header_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    day_header_->setAutoRaise(true);
    day_header_->setArrowType(Qt::DownArrow);
    day_header_->setText("Trades");
    QFont hf = day_header_->font();
    hf.setBold(true);
    day_header_->setFont(hf);
    dv->addWidget(day_header_);
    day_body_ = new QWidget(day_box_);
    day_body_->setObjectName("day_body");
    auto* db = new QVBoxLayout(day_body_);
    db->setContentsMargins(0, 0, 0, 0);
    day_model_ = new DayTradesModel([this](Millis t) { return to_local(t); }, this);
    day_view_ = new QTableView(day_body_);
    day_view_->setObjectName("day_table");
    day_view_->setAccessibleName("The day's trades");
    day_view_->setModel(day_model_);
    day_view_->setSelectionBehavior(QAbstractItemView::SelectRows);
    day_view_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    day_view_->setAlternatingRowColors(true);
    day_view_->setShowGrid(false);
    day_view_->verticalHeader()->hide();
    day_view_->horizontalHeader()->setStretchLastSection(true);
    day_view_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    day_view_->horizontalHeader()->setSectionResizeMode(DayTradesModel::Contract, QHeaderView::Stretch);
    day_view_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    day_view_->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);
    db->addWidget(day_view_);
    day_empty_ = new QLabel(day_body_);
    day_empty_->setObjectName("day_empty");
    day_empty_->setForegroundRole(QPalette::PlaceholderText);
    db->addWidget(day_empty_);
    dv->addWidget(day_body_);
    lv->addWidget(day_box_);
    lv->addStretch(1);
    right_ = new QWidget(splitter_);
    right_->setObjectName("right_column");
    auto* rv = new QVBoxLayout(right_);
    rv->setContentsMargins(0, 0, 0, 0);
    rv->setSpacing(10);
    QVBoxLayout* body = nullptr;
    rv->addWidget(section("Cumulative P&L", "curve_section", &body));
    curve_ = new CumulativeChart;
    body->addWidget(curve_);
    rv->addWidget(section("Calls vs puts P&L and win rate", "calls_puts_section", &body));
    calls_puts_ = new CallsPutsChart;
    body->addWidget(calls_puts_);
    rv->addWidget(section("Win rate and P&L by ticker", "tickers_section", &body));
    tickers_ = new TickerChart;
    body->addWidget(tickers_);
    rv->addStretch(1);
    splitter_->addWidget(left_);
    splitter_->addWidget(right_);
    splitter_->setStretchFactor(0, 2);
    splitter_->setStretchFactor(1, 1);
    cv->addWidget(splitter_);
    cv->addStretch(1);
    scroll_->setWidget(content);
    outer->addWidget(scroll_, 1);

    // Choices ---------------------------------------------------------------------------------------------------------
    connect(timeframes_, &QButtonGroup::idClicked, this, [this](int) {
        if (auto* b = timeframes_->checkedButton()) wanted_timeframe_ = b->text();
        wanted_month_ = 0;  // a new timeframe starts on Whole year (D10)
        ++building_;
        fill_months();
        fill_tickers();
        --building_;
        emit_changed();
    });
    connect(month_, &QComboBox::currentIndexChanged, this, [this] {
        if (building_) return;
        wanted_month_ = month_->currentData().toInt();
        ++building_;
        fill_tickers();
        --building_;
        emit_changed();
    });
    connect(account_, &QComboBox::currentIndexChanged, this, [this] {
        if (building_) return;
        wanted_account_ = account_->currentData().toString();
        ++building_;
        fill_tickers();
        --building_;
        emit_changed();
    });
    connect(ticker_, &QComboBox::currentIndexChanged, this, [this] {
        if (building_) return;
        wanted_ticker_ = ticker_->currentData().toString();
        emit_changed();
    });
    connect(kinds_, &QButtonGroup::idClicked, this, [this](int) {
        ++building_;
        fill_tickers();
        --building_;
        emit_changed();
    });
    connect(day_header_, &QToolButton::clicked, this, [this] {
        set_day_collapsed(!day_collapsed_);
        Q_EMIT state_changed();
    });
    connect(calendar_, &PnlCalendar::prev_requested, this, [this] { step_month(-1); });
    connect(calendar_, &PnlCalendar::next_requested, this, [this] { step_month(+1); });
    connect(calendar_, &PnlCalendar::day_clicked, this, &TradeHistoryPanel::show_day);
    connect(calendar_, &PnlCalendar::week_clicked, this, &TradeHistoryPanel::show_week);
    connect(splitter_, &QSplitter::splitterMoved, this, [this] {
        if (splitter_->orientation() != Qt::Horizontal) return;
        wide_sizes_ = splitter_->sizes();
        Q_EMIT state_changed();
    });
    if (svc_) {
        connect(refresh_, &QToolButton::clicked, svc_, &trades::TradeHistoryService::refresh);
        connect(clear_, &QToolButton::clicked, this, &TradeHistoryPanel::clear_history);
        connect(restore_, &QAction::triggered, this, &TradeHistoryPanel::restore_history);
        connect(svc_, &trades::TradeHistoryService::changed, this, &TradeHistoryPanel::on_service_changed);
        connect(svc_, &trades::TradeHistoryService::reading_changed, this, [this](bool reading) {
            refresh_->setEnabled(!reading);
            refresh_clear();
            update_message();
        });
        connect(svc_, &trades::TradeHistoryService::completeness_changed, this, &TradeHistoryPanel::refresh_completeness);
    } else {
        refresh_->setEnabled(false);
    }
    fill_timeframes();
    fill_months();
    fill_accounts();
    fill_tickers();
    style_ = PnlStyle::from(palette());
    day_model_->set_style(style_);
    calendar_->set_style(style_);
    for (PnlChart* c : std::initializer_list<PnlChart*>{curve_, calls_puts_, tickers_}) c->set_style(style_);
    apply_style();
    update_message();
    refresh_sections();
}

TradeHistoryPanel::~TradeHistoryPanel() = default;

QFrame* TradeHistoryPanel::card(const QString& name, const QString& title, const QStringList& lines) {
    auto* box = new QFrame;
    box->setObjectName("kpi_card");
    box->setAccessibleName(title);
    auto* v = new QVBoxLayout(box);
    v->setContentsMargins(14, 10, 14, 12);
    v->setSpacing(3);
    auto* t = new QLabel(title, box);
    t->setObjectName("kpi_" + name + "_title");
    QFont tf = t->font();
    tf.setBold(true);
    t->setFont(tf);
    v->addWidget(t);
    auto* value = new QLabel(box);
    value->setObjectName("kpi_" + name + "_value");
    value->setTextFormat(Qt::RichText);
    value->setFont(value_font());
    v->addWidget(value);
    kpi_.insert(name + "_value", value);
    for (const auto& l : lines) {
        auto* line = new QLabel(box);
        line->setObjectName("kpi_" + name + "_" + l);
        line->setTextFormat(Qt::RichText);
        line->setFont(tabular(font()));
        line->setForegroundRole(QPalette::PlaceholderText);
        line->setWordWrap(true);
        v->addWidget(line);
        kpi_.insert(name + "_" + l, line);
    }
    v->addStretch(1);
    return box;
}

QFont TradeHistoryPanel::value_font() const {
    QFont f = tabular(font());
    f.setPointSizeF(font().pointSizeF() * 1.7);
    f.setBold(true);
    return f;
}

qint64 TradeHistoryPanel::to_local(Millis t) const {
    if (ctx_.calendar)
        if (auto z = ctx_.calendar->zone("America/New_York")) return z->utc_to_local(t);
    return t - 5 * 3600000LL;  // no calendar (some tests): Eastern Standard Time
}

trades::Selection TradeHistoryPanel::selection() const {
    trades::Selection s;
    const auto tfs = svc_ ? svc_->timeframes() : trades::timeframes(QDate::currentDate());
    const int i = timeframes_->checkedId();
    if (i >= 0 && i < tfs.size()) {
        s.from = tfs[i].from;
        s.to = tfs[i].to;
    }
    s.month = month_->currentData().toInt();
    const QString key = account_->currentData().toString();
    const int slash = key.indexOf('/');
    if (slash > 0) {
        s.broker = key.left(slash);
        s.account = key.mid(slash + 1);
    }
    s.underlying = ticker_->currentData().toString();
    s.kind = trades::KindFilter(std::max(0, kinds_->checkedId()));
    return s;
}

void TradeHistoryPanel::fill_timeframes() {
    const auto tfs = svc_ ? svc_->timeframes() : trades::timeframes(QDate::currentDate());
    QStringList labels;
    for (const auto& tf : tfs) labels << tf.label;
    QStringList have;
    for (auto* b : timeframes_->buttons()) have << b->text();
    const QString current = timeframes_->checkedButton() ? timeframes_->checkedButton()->text() : wanted_timeframe_;
    if (have != labels) {
        for (auto* b : timeframes_->buttons()) {
            timeframes_->removeButton(b);
            delete b;
        }
        for (int i = 0; i < tfs.size(); ++i) {
            auto* b = new QToolButton(timeframe_bar_);
            b->setText(tfs[i].label);
            b->setCheckable(true);
            b->setObjectName("timeframe_" + tfs[i].label);
            b->setToolTip(tfs[i].ytd ? QString("This year to today. %1").arg(kNotRecorded) : QString(kNotRecorded));
            timeframes_->addButton(b, i);
            timeframe_bar_->layout()->addWidget(b);
        }
    }
    int pick = labels.indexOf(current);
    if (pick < 0) pick = labels.indexOf(wanted_timeframe_);
    if (pick < 0) pick = 0;  // YTD
    if (auto* b = timeframes_->button(pick)) b->setChecked(true);
}

void TradeHistoryPanel::fill_months() {
    const QSignalBlocker block(month_);
    const QDate today = svc_ ? svc_->through() : QDate::currentDate();  // a Sunday-evening fill's Monday counts (D16)
    const auto tfs = svc_ ? svc_->timeframes() : trades::timeframes(today);
    const int i = timeframes_->checkedId();
    month_->clear();
    month_->addItem("Whole year", 0);
    if (i < 0 || i >= tfs.size()) return;
    const QLocale en(QLocale::English, QLocale::UnitedStates);
    for (int m : trades::months(tfs[i], today)) month_->addItem(QString("%1 %2").arg(en.standaloneMonthName(m)).arg(tfs[i].year), m);
    // A month outside the timeframe restores as Whole year.
    const int at = month_->findData(wanted_month_);
    month_->setCurrentIndex(at >= 0 ? at : 0);
}

void TradeHistoryPanel::fill_accounts() {
    const QSignalBlocker block(account_);
    account_->clear();
    if (!svc_) return;
    const auto& list = svc_->accounts();
    QSet<QString> brokers;
    for (const auto& a : list) brokers.insert(a.broker);
    for (const auto& a : list) {
        QString text = base::mask_account(a.account);
        if (brokers.size() > 1) {
            QString name = a.broker;
            if (ctx_.brokers)
                if (const auto* e = ctx_.brokers->entry(a.broker)) name = e->name;
            text = name + QString::fromUtf8(" · ") + text;
        }
        const QString b = badge(a.paper);
        if (!b.isEmpty()) text += "  " + b;
        account_->addItem(text, a.key());
        if (a.paper == market::PaperFlag::Paper) account_->setItemData(account_->count() - 1, QColor(41, 98, 255), Qt::ForegroundRole);
        else if (a.paper == market::PaperFlag::Live) account_->setItemData(account_->count() - 1, QColor(242, 54, 69), Qt::ForegroundRole);
    }
    if (auto a = trades::default_account(list, wanted_account_)) account_->setCurrentIndex(account_->findData(a->key()));
    account_->setEnabled(!list.isEmpty());
}

void TradeHistoryPanel::fill_tickers() {
    const QSignalBlocker block(ticker_);
    ticker_->clear();
    ticker_->addItem("All tickers", QString());
    if (!svc_ || !svc_->loaded()) return;
    trades::Selection s = selection();
    s.underlying.clear();
    for (const auto& u : svc_->results(s).underlyings) ticker_->addItem(u, u);
    const int at = ticker_->findData(wanted_ticker_);
    ticker_->setCurrentIndex(at >= 0 ? at : 0);
}

void TradeHistoryPanel::on_service_changed() {
    const auto before = selection();
    ++building_;
    fill_timeframes();  // the date may have moved on (YTD)
    fill_accounts();
    fill_months();
    fill_tickers();
    --building_;
    if (selection() != before) {
        // The refill changed the selection (a new year, an account gone): it starts again on its latest month and day.
        day_chosen_ = false;
        cal_override_ = 0;
    }
    update_message();
    refresh_sections();
    Q_EMIT selection_changed();
}

void TradeHistoryPanel::update_message() {
    QString text;
    if (!svc_) {
        text = "The trade history isn't available in this run.";
    } else if (!svc_->loaded()) {
        text = QString::fromUtf8("Reading fills…");
    } else if (svc_->accounts().isEmpty()) {
        text = QString("No fills recorded yet. %1").arg(kNotRecorded);
    } else {
        const auto s = selection();
        // A chosen month without trades keeps the page: its calendar and cards show the empty month, and Prev and Next
        // stay at hand. The message is for a timeframe, ticker or kind with none.
        trades::Selection year = s;
        year.month = 0;
        if (svc_->results(s).summary.trades == 0 && (s.month == 0 || svc_->results(year).summary.trades == 0)) {
            QString when;
            if (s.month > 0) {
                when = QLocale(QLocale::English, QLocale::UnitedStates).standaloneMonthName(s.month) + " " + QString::number(s.from.year());
            } else if (auto* b = timeframes_->checkedButton(); b && b->text() == "YTD") {
                when = QString::number(s.from.year()) + " so far";
            } else {
                when = QString::number(s.from.year());
            }
            if (const auto start = selected_start())
                text = QString("No closed trades in %1 since this paper account's history was cleared on %2 (New York). Restore "
                               "cleared history, in the Clear history menu, shows the earlier ones again.")
                           .arg(when, time_label(*start));
            else
                text = QString("No closed trades in %1. %2").arg(when, kNotRecorded);
        }
    }
    message_->setText(text);
    message_->setVisible(!text.isEmpty());
    scroll_->setVisible(text.isEmpty());
}

std::optional<trades::Account> TradeHistoryPanel::selected_account() const {
    if (!svc_) return std::nullopt;
    const QString key = account_->currentData().toString();
    for (const auto& a : svc_->accounts())
        if (a.key() == key) return a;
    return std::nullopt;
}

std::optional<Millis> TradeHistoryPanel::selected_start() const {
    const auto a = selected_account();
    if (!a || a->paper != market::PaperFlag::Paper) return std::nullopt;
    return svc_->history_start(a->broker, a->account);
}

QString TradeHistoryPanel::time_label(Millis t) const {
    return en_us().toString(QDateTime::fromMSecsSinceEpoch(to_local(t), QTimeZone::UTC), "d MMM yyyy HH:mm");
}

void TradeHistoryPanel::refresh_clear() {
    // D18: shown whenever the page reads the journal (never for the synthetic fills: nothing to clear), and enabled for a
    // paper account only, never a live or unknown one.
    const bool journal = svc_ && ctx_.user && !svc_->synthetic();
    clear_->setVisible(journal);
    if (!journal) return;
    const auto a = selected_account();
    const bool paper = a && a->paper == market::PaperFlag::Paper;
    clear_->setEnabled(paper && !svc_->reading());
    const auto start = selected_start();
    restore_->setEnabled(start.has_value());
    if (!a)
        clear_->setToolTip("Clears a paper account's trade history once its fills are read.");
    else if (!paper)
        clear_->setToolTip(QString("Only a paper account's history can be cleared. This account is %1.")
                               .arg(a->paper == market::PaperFlag::Live ? QString("live") : QString("not known to be paper")));
    else if (start)
        clear_->setToolTip(QString("This paper account's history starts on %1 (New York). Clear history starts it from now; "
                                   "Restore cleared history, in the arrow's menu, shows the earlier fills again.")
                               .arg(time_label(*start)));
    else
        clear_->setToolTip("Start this paper account's trade history from now, after a reset at the broker. The journal keeps "
                           "every fill: Restore cleared history, in the arrow's menu, shows them again.");
}

void TradeHistoryPanel::clear_history() {
    const auto a = selected_account();
    // Paper accounts only (D18): the page never clears a live or unknown account's history, whatever asked.
    if (!a || a->paper != market::PaperFlag::Paper || !ctx_.user || !svc_ || svc_->synthetic()) return;
    QStringList open;
    for (const auto& t : svc_->trades().open)
        if (t.broker == a->broker && t.account == a->account) open << trades::contract_label(t);
    open.removeDuplicates();
    QString text = QString("Clear the trade history of paper account %1?\n\nThis page and the charts' Trades layers will show "
                           "only the fills from now on. The journal keeps every fill: Restore cleared history, in this "
                           "button's menu, shows them again.")
                       .arg(base::mask_account(a->account));
    if (!open.isEmpty())
        text += QString("\n\nThe journal shows %1 open in this account: %2. Close %3 first: a closing fill after this point "
                        "would show as a new trade.")
                    .arg(open.size() == 1 ? QString("a position") : QString("%1 positions").arg(open.size()),
                         open.mid(0, 8).join(", ") + (open.size() > 8 ? QString::fromUtf8(", …") : QString()),
                         open.size() == 1 ? QString("it") : QString("them"));
    if (!ask("Clear trade history", text)) return;
    const Millis now = svc_->env().now ? svc_->env().now() : now_ms();
    ctx_.user->set_setting(trades::history_start_key(a->broker, a->account), QString::number(now));
    qInfo().noquote() << "Trade history: cleared paper account" << a->broker << base::mask_account(a->account) << "from" << now
                      << "(D18; the journal keeps its fills)";
    svc_->reload_settings();
}

void TradeHistoryPanel::restore_history() {
    const auto a = selected_account();
    if (!a || !ctx_.user || !svc_ || !selected_start()) return;
    ctx_.user->set_setting(trades::history_start_key(a->broker, a->account), QString());
    qInfo().noquote() << "Trade history: restored the cleared history of paper account" << a->broker << base::mask_account(a->account);
    svc_->reload_settings();
}

void TradeHistoryPanel::set_day_collapsed(bool on) {
    day_collapsed_ = on;
    day_body_->setVisible(!on);
    day_header_->setArrowType(on ? Qt::RightArrow : Qt::DownArrow);
}

void TradeHistoryPanel::emit_changed() {
    if (building_) return;
    day_chosen_ = false;  // a new selection starts on its latest day
    cal_override_ = 0;    // and the calendar on its month
    update_message();
    refresh_sections();
    Q_EMIT selection_changed();
    Q_EMIT state_changed();
}

void TradeHistoryPanel::refresh_sections() {
    refresh_clear();
    if (!svc_ || !svc_->loaded()) {
        completeness_->hide();
        return;
    }
    const auto s = selection();
    const auto res = svc_->results(s);
    refresh_cards(res.summary, s.kind);
    refresh_charts(s, res);
    refresh_completeness();
    // The calendar's month (D10): the chosen month; with Whole year, where Prev and Next moved it, else the latest with
    // trades, else the timeframe's last.
    const auto months = timeframe_months();
    cal_year_ = s.from.year();
    if (s.month > 0) cal_month_ = s.month;
    else if (cal_override_ > 0 && months.contains(cal_override_)) cal_month_ = cal_override_;
    else if (res.latest_month) cal_month_ = *res.latest_month;
    else cal_month_ = months.isEmpty() ? 0 : months.back();
    if (cal_month_ == 0) cal_year_ = 0;
    refresh_calendar(s);
    refresh_day();
}

void TradeHistoryPanel::refresh_charts(const trades::Selection& s, const trades::TradeHistoryService::Results& res) {
    // The curve's range (D11): the timeframe, or the chosen month (through today in the current one).
    curve_->set_data(res.curve, s.first(), s.last(), s.month > 0);
    calls_puts_->set_data(res.calls_puts, s.kind != trades::KindFilter::Stocks);
    tickers_->set_data(res.tickers, s.underlying);
}

QVector<int> TradeHistoryPanel::timeframe_months() const {
    if (!svc_) return {};
    const auto tfs = svc_->timeframes();
    const int i = timeframes_->checkedId();
    if (i < 0 || i >= tfs.size()) return {};
    return trades::months(tfs[i], svc_->through());
}

void TradeHistoryPanel::refresh_calendar(const trades::Selection& s) {
    if (cal_month_ <= 0) {
        calendar_->set_month({}, false, false);
        return;
    }
    const auto months = timeframe_months();
    const bool can_prev = !months.isEmpty() && cal_month_ > months.front();
    const bool can_next = !months.isEmpty() && cal_month_ < months.back();
    calendar_->set_month(svc_->month_grid(s, cal_year_, cal_month_), can_prev, can_next);
}

void TradeHistoryPanel::step_month(int delta) {
    if (month_->currentData().toInt() > 0) {
        // A month is chosen: the month box moves, and with it the whole page.
        const int i = month_->currentIndex() + delta;
        if (i >= 1 && i < month_->count()) month_->setCurrentIndex(i);
        return;
    }
    // Whole year: only the calendar (and the day table under it) moves; the cards keep the year.
    const auto months = timeframe_months();
    const int m = cal_month_ + delta;
    if (!months.contains(m)) return;
    cal_override_ = m;
    cal_month_ = m;
    refresh_calendar(selection());
    refresh_day();
}

void TradeHistoryPanel::refresh_cards(const trades::Summary& sum, trades::KindFilter kind) {
    auto m = [this](double v) { return coloured(money(v), v, style_); };
    auto om = [&](const std::optional<double>& v) { return v ? m(*v) : QString::fromUtf8("—"); };
    auto hold = [](const std::optional<Millis>& h) { return h ? trades::hold_label(*h) : QString::fromUtf8("—"); };
    auto set = [this](const QString& k, const QString& text) {
        if (auto* l = kpi_.value(k)) l->setText(text);
    };
    const QString dash = QString::fromUtf8("—"), dot = QString::fromUtf8(" · ");
    // Net P&L, with Trades and Fees (D13: they follow every filter).
    set("net_value", m(sum.net));
    set("net_won_lost", "Won " + m(sum.won) + dot + "Lost " + m(sum.lost));
    QString rate = "Win rate " + (sum.win_rate ? percent(*sum.win_rate) : dash) + QString(" (%1W / %2L)").arg(sum.wins).arg(sum.losses);
    if (sum.scratches > 0) rate += dot + plural(sum.scratches, "scratch", "scratches");
    set("net_win_rate", rate);
    set("net_profit_factor", "Profit factor " + (sum.profit_factor ? QString::number(*sum.profit_factor, 'f', 2) : dash));
    set("net_trades", "Trades " + en_us().toString(sum.trades));
    QString fees;
    if (!sum.any_fee) {
        if (sum.fees_complete) fees = "Fees " + money_abs(0);
        else if (sum.fees_pending) fees = "Fees pending";  // IB's commissions come after the fill (D14)
        else fees = "Fees " + dash + " (not reported)";
    } else if (sum.fees_estimated > 0.005 && std::abs(sum.fees_estimated - sum.fees) < 0.005) {
        fees = "Fees " + QString::fromUtf8("≈") + money_abs(sum.fees) + " (estimated)";
    } else {
        fees = "Fees " + money_abs(sum.fees);
        if (sum.fees_estimated > 0.005) fees += QString::fromUtf8(" (≈") + money_abs(sum.fees_estimated) + " estimated)";
    }
    if (sum.any_fee && !sum.fees_complete) fees += dot + "some not reported or pending";
    set("net_fees", fees);
    // Averages and medians (D8: days with a closed trade).
    set("avg_value", sum.avg_day ? m(*sum.avg_day) + " / day" : dash);
    set("avg_trade", "Avg trade " + om(sum.avg_trade));
    set("avg_win_loss", "Avg win " + om(sum.avg_win) + dot + "Avg loss " + om(sum.avg_loss));
    set("avg_hold", "Avg hold " + hold(sum.avg_hold));
    set("med_value", sum.med_day ? m(*sum.med_day) + " / day" : dash);
    set("med_trade", "Med trade " + om(sum.med_trade));
    set("med_win_loss", "Med win " + om(sum.med_win) + dot + "Med loss " + om(sum.med_loss));
    set("med_hold", "Med hold " + hold(sum.med_hold));
    // Drawdown (D12).
    set("drawdown_value", m(sum.max_drawdown));
    if (auto* l = kpi_.value("drawdown_value")) {
        l->setToolTip(sum.dd_trough.isValid()
                          ? QString("From the peak %1 to %2, by closed trades per day")
                                .arg(sum.dd_peak.isValid() ? en_us().toString(sum.dd_peak, "d MMM yyyy") : QString("at the start"),
                                     en_us().toString(sum.dd_trough, "d MMM yyyy"))
                          : QString("No drawdown, by closed trades per day"));
    }
    // The largest win and loss: the amount, with the contract and the day in the tooltip.
    auto extreme = [&](const char* key, const char* label, const std::optional<trades::Extreme>& e) {
        set(key, QString(label) + " " + (e ? m(e->net) : dash));
        if (auto* l = kpi_.value(key))
            l->setToolTip(e ? QString("%1, closed %2").arg(e->contract, en_us().toString(e->date, "ddd d MMM yyyy")) : QString());
    };
    extreme("drawdown_win", "Largest win", sum.largest_win);
    extreme("drawdown_loss", "Largest loss", sum.largest_loss);
    // Options volume: options only (D13).
    if (kind == trades::KindFilter::Stocks || sum.option_trades == 0) {
        set("options_value", "No option trades");
        set("options_zero_dte", QString());
        if (auto* l = kpi_.value("options_zero_dte")) l->setToolTip(QString());
    } else {
        set("options_value", count(sum.contracts) + (std::abs(sum.contracts - 1) < 1e-9 ? " contract" : " contracts"));
        set("options_zero_dte", "0DTE " + percent(double(sum.zero_dte) / sum.option_trades, 0) +
                                    QString(" (%1 of %2)").arg(sum.zero_dte).arg(plural(sum.option_trades, "trade", "trades")));
        if (auto* l = kpi_.value("options_zero_dte"))
            l->setToolTip(QString("By contracts: %1 (%2 of %3 contracts)")
                              .arg(percent(sum.contracts > 0 ? sum.zero_dte_contracts / sum.contracts : 0, 0), count(sum.zero_dte_contracts),
                                   count(sum.contracts)));
    }
}

void TradeHistoryPanel::refresh_completeness() {
    const auto s = selection();
    if (!svc_ || !svc_->loaded() || s.account.isEmpty()) {
        completeness_->hide();
        return;
    }
    const auto c = svc_->completeness(s.broker, s.account);
    if (!c.differs() && c.skipped == 0) {
        completeness_->hide();
        return;
    }
    QStringList tip;
    if (c.differs()) {
        completeness_->setText(QString::fromUtf8("⚠ Positions differ"));
        tip << "The recorded fills leave open positions that the broker's list doesn't match, so some fills may be missing:";
        for (const auto& d : c.differences)
            tip << QString("%1: recorded %2, broker %3").arg(d.symbol, count(d.journal), count(d.broker_qty));
    } else {
        completeness_->setText(QString::fromUtf8("⚠ ") + plural(c.skipped, "fill skipped", "fills skipped"));
    }
    if (c.skipped > 0)
        tip << QString("%1 of instruments other than US stocks, ETFs and options (futures, FX, bonds, crypto) not counted.")
                   .arg(plural(c.skipped, "fill", "fills"));
    tip << kNotRecorded;
    completeness_->setToolTip(tip.join("\n"));
    completeness_->show();
}

void TradeHistoryPanel::show_day(const QDate& day) {
    day_from_ = day_to_ = day;
    week_ = false;
    day_chosen_ = true;
    refresh_day();
}

void TradeHistoryPanel::show_week(const QDate& monday) {
    // The calendar's weekly total counts only the days in its month: the list matches it.
    day_from_ = monday;
    day_to_ = monday.addDays(4);
    if (cal_month_ > 0) {
        const QDate first(cal_year_, cal_month_, 1), last = first.addMonths(1).addDays(-1);
        day_from_ = std::max(day_from_, first);
        day_to_ = std::min(day_to_, last);
    }
    week_of_ = monday;
    week_ = true;
    day_chosen_ = true;
    refresh_day();
}

void TradeHistoryPanel::refresh_day() {
    QVector<trades::Trade> list;
    const auto s = selection();
    if (svc_ && svc_->loaded() && cal_month_ > 0) {
        const QDate first(cal_year_, cal_month_, 1), last = first.addMonths(1).addDays(-1);
        const bool inside = day_from_.isValid() && day_to_ >= first && day_from_ <= last;
        if (!day_chosen_ || !inside) {
            // The latest day with trades in the calendar's month.
            const auto month = svc_->closing_between(s, first, last);
            QDate latest;
            for (const auto& t : month) latest = std::max(latest, t.close_date);
            day_from_ = day_to_ = latest;
            week_ = false;
            day_chosen_ = false;
        }
        if (day_from_.isValid()) list = svc_->closing_between(s, day_from_, day_to_);
    } else {
        day_from_ = day_to_ = QDate();
        week_ = false;
    }
    double net = 0;
    for (const auto& t : list) net += t.net;
    QString title = "Trades";
    if (day_from_.isValid()) {
        if (!week_ || day_from_ == day_to_) title = "Trades for " + en_us().toString(day_from_, "dddd, MMM d, yyyy");
        else if (day_from_ == week_of_ && day_to_ == week_of_.addDays(4)) title = "Trades for the week of " + en_us().toString(day_from_, "MMM d, yyyy");
        else title = "Trades for " + en_us().toString(day_from_, "MMM d") + QString::fromUtf8(" – ") + en_us().toString(day_to_, "MMM d, yyyy");
        title += list.isEmpty() ? QString(" (no trades)")
                                : QString(" (%1%2%3)").arg(plural(list.size(), "trade", "trades"), QString::fromUtf8(" · "), money(net));
    }
    day_header_->setText(title);
    day_model_->set_trades(list, week_);
    calendar_->set_selection(day_from_, day_to_, week_);
    day_view_->setVisible(!list.isEmpty());
    day_empty_->setText(list.isEmpty() ? QString("No closed trades to list.") : QString());
    day_empty_->setVisible(list.isEmpty());
}

void TradeHistoryPanel::apply_style() {
    const QPalette p = palette();
    const QColor b = p.color(QPalette::Base), t = p.color(QPalette::Text);
    auto mix = [&](double k) {
        return QColor::fromRgbF(b.redF() + (t.redF() - b.redF()) * k, b.greenF() + (t.greenF() - b.greenF()) * k,
                                b.blueF() + (t.blueF() - b.blueF()) * k);
    };
    const QString base = b.name(), border = mix(0.16).name(),
                  button = p.color(QPalette::Button).name(), hl = p.color(QPalette::Highlight).name(),
                  hl_text = p.color(QPalette::HighlightedText).name();
    const QString sheet = QString(
                              "QFrame#kpi_card, QFrame#calendar_section, QFrame#day_section, QFrame#curve_section, "
                              "QFrame#calls_puts_section, QFrame#tickers_section { background: %1; border: 1px solid %2; "
                              "border-radius: 6px; }"
                              "QWidget#timeframes QToolButton, QWidget#kinds QToolButton { padding: 3px 10px; border: 1px solid %2; "
                              "background: %3; }"
                              "QWidget#timeframes QToolButton:checked, QWidget#kinds QToolButton:checked { background: %4; "
                              "color: %5; border-color: %4; }"
                              "QLabel#completeness { color: %6; }")
                              .arg(base, border, button, hl, hl_text, style_.dark ? "#f9ab00" : "#b06000");
    if (styleSheet() != sheet) setStyleSheet(sheet);
}

void TradeHistoryPanel::changeEvent(QEvent* e) {
    QWidget::changeEvent(e);
    if (e->type() == QEvent::FontChange) {
        // The card labels set their own fonts, so they don't follow the page's: set them again.
        for (auto it = kpi_.cbegin(); it != kpi_.cend(); ++it) it.value()->setFont(it.key().endsWith("_value") ? value_font() : tabular(font()));
        return;
    }
    if (e->type() != QEvent::PaletteChange) return;
    style_ = PnlStyle::from(palette());
    day_model_->set_style(style_);
    calendar_->set_style(style_);
    for (PnlChart* c : std::initializer_list<PnlChart*>{curve_, calls_puts_, tickers_}) c->set_style(style_);
    apply_style();
    refresh_sections();
}

void TradeHistoryPanel::place_cards(int columns) {
    auto* grid = static_cast<QGridLayout*>(kpi_row_->layout());
    if (placed_columns_ == columns && grid->count() == cards_.size()) return;
    for (auto* c : cards_) grid->removeWidget(c);
    for (int i = 0; i < cards_.size(); ++i) grid->addWidget(cards_[i], i / columns, i % columns);
    for (int c = 0; c < 5; ++c) grid->setColumnStretch(c, c < columns ? 1 : 0);
    placed_columns_ = columns;
}

void TradeHistoryPanel::apply_orientation() {
    const bool narrow = width() < kNarrowWidth;
    place_cards(narrow ? 3 : 5);
    if (narrow && splitter_->orientation() == Qt::Horizontal) {
        splitter_->setOrientation(Qt::Vertical);
    } else if (!narrow && splitter_->orientation() == Qt::Vertical) {
        splitter_->setOrientation(Qt::Horizontal);
        if (wide_sizes_.size() == 2) splitter_->setSizes(wide_sizes_);
    }
}

void TradeHistoryPanel::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    apply_orientation();
    if (svc_ && !lease_.held()) lease_ = svc_->lease();
}

void TradeHistoryPanel::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    lease_.release();  // the page reads nothing while hidden (a chart's Trades layer may still hold the service, 0016)
}

void TradeHistoryPanel::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    apply_orientation();
}

QJsonObject TradeHistoryPanel::state() const {
    QJsonArray sizes;
    for (int v : wide_sizes_) sizes.append(v);
    const auto* tf = timeframes_->checkedButton();
    return QJsonObject{{"timeframe", tf ? tf->text() : wanted_timeframe_},
                       {"month", month_->currentData().toInt()},
                       {"account", account_->count() ? account_->currentData().toString() : wanted_account_},
                       {"ticker", ticker_->count() > 1 ? ticker_->currentData().toString() : wanted_ticker_},
                       {"kind", kind_name(trades::KindFilter(std::max(0, kinds_->checkedId())))},
                       {"splitter", sizes},
                       {"day_collapsed", day_collapsed_}};
}

void TradeHistoryPanel::restore(const QJsonObject& o) {
    wanted_timeframe_ = o["timeframe"].toString();
    wanted_month_ = o["month"].toInt();
    wanted_account_ = o["account"].toString();
    wanted_ticker_ = o["ticker"].toString();
    if (auto* b = kinds_->button(int(kind_from(o["kind"].toString())))) b->setChecked(true);
    wide_sizes_.clear();
    for (const auto& v : o["splitter"].toArray()) wide_sizes_ << v.toInt();
    if (wide_sizes_.size() == 2 && splitter_->orientation() == Qt::Horizontal) splitter_->setSizes(wide_sizes_);
    set_day_collapsed(o["day_collapsed"].toBool(false));
    day_chosen_ = false;
    cal_override_ = 0;
    ++building_;
    if (auto* b = timeframes_->checkedButton()) {
        // fill_timeframes keeps the checked button: clear it so the restored one wins.
        timeframes_->setExclusive(false);
        b->setChecked(false);
        timeframes_->setExclusive(true);
    }
    fill_timeframes();
    fill_months();
    fill_accounts();
    fill_tickers();
    --building_;
    update_message();
    refresh_sections();
    Q_EMIT selection_changed();
}

}  // namespace swa::ui
