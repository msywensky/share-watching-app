// SPDX-License-Identifier: Apache-2.0
#include "ui/trade_history_panel.hpp"

#include <QButtonGroup>
#include <QColor>
#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLocale>
#include <QResizeEvent>
#include <QScrollArea>
#include <QSet>
#include <QSplitter>
#include <QToolButton>
#include <QVBoxLayout>

#include "base/base.hpp"
#include "market/registry.hpp"
#include "trades/trade_history.hpp"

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

}  // namespace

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
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(10, 8, 10, 8);
    outer->setSpacing(8);

    // The filter bar ------------------------------------------------------------------------------------------------
    auto* bar = new QHBoxLayout;
    bar->setSpacing(8);
    timeframe_bar_ = new QWidget(this);
    timeframe_bar_->setObjectName("timeframes");
    auto* tl = new QHBoxLayout(timeframe_bar_);
    tl->setContentsMargins(0, 0, 0, 0);
    tl->setSpacing(0);
    timeframes_ = new QButtonGroup(this);
    timeframes_->setExclusive(true);
    timeframe_bar_->setToolTip(kNotRecorded);
    bar->addWidget(timeframe_bar_);
    month_ = new QComboBox(this);
    month_->setObjectName("month");
    month_->setAccessibleName("Month");
    month_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    bar->addWidget(month_);
    account_ = new QComboBox(this);
    account_->setObjectName("account");
    account_->setAccessibleName("Account");
    account_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    account_->setMinimumContentsLength(14);
    bar->addWidget(account_);
    ticker_ = new QComboBox(this);
    ticker_->setObjectName("ticker");
    ticker_->setAccessibleName("Ticker");
    ticker_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    ticker_->setMinimumContentsLength(10);
    bar->addWidget(ticker_);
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
    bar->addWidget(kind_bar);
    bar->addStretch(1);
    completeness_ = new QLabel(this);
    completeness_->setObjectName("completeness");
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
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* content = new QWidget;
    auto* cv = new QVBoxLayout(content);
    cv->setContentsMargins(0, 0, 0, 0);
    cv->setSpacing(10);
    kpi_row_ = new QWidget(content);
    kpi_row_->setObjectName("kpi_row");
    auto* kr = new QHBoxLayout(kpi_row_);
    kr->setContentsMargins(0, 0, 0, 0);
    kr->setSpacing(10);
    cv->addWidget(kpi_row_);

    splitter_ = new QSplitter(Qt::Horizontal, content);
    splitter_->setObjectName("columns");
    splitter_->setChildrenCollapsible(false);
    left_ = new QWidget(splitter_);
    left_->setObjectName("left_column");
    auto* lv = new QVBoxLayout(left_);
    lv->setContentsMargins(0, 0, 0, 0);
    lv->setSpacing(10);
    calendar_box_ = section("P&L calendar", "calendar_section", nullptr);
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
    dv->addWidget(day_body_);
    lv->addWidget(day_box_);
    lv->addStretch(1);
    right_ = new QWidget(splitter_);
    right_->setObjectName("right_column");
    auto* rv = new QVBoxLayout(right_);
    rv->setContentsMargins(0, 0, 0, 0);
    rv->setSpacing(10);
    rv->addWidget(section("Cumulative P&L", "curve_section", nullptr));
    rv->addWidget(section("Calls vs puts P&L and win rate", "calls_puts_section", nullptr));
    rv->addWidget(section("Win rate and P&L by ticker", "tickers_section", nullptr));
    rv->addStretch(1);
    splitter_->addWidget(left_);
    splitter_->addWidget(right_);
    splitter_->setStretchFactor(0, 2);
    splitter_->setStretchFactor(1, 1);
    cv->addWidget(splitter_, 1);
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
    connect(splitter_, &QSplitter::splitterMoved, this, [this] {
        if (splitter_->orientation() != Qt::Horizontal) return;
        wide_sizes_ = splitter_->sizes();
        Q_EMIT state_changed();
    });
    if (svc_) {
        connect(refresh_, &QToolButton::clicked, svc_, &trades::TradeHistoryService::refresh);
        connect(svc_, &trades::TradeHistoryService::changed, this, &TradeHistoryPanel::on_service_changed);
        connect(svc_, &trades::TradeHistoryService::reading_changed, this, [this](bool reading) {
            refresh_->setEnabled(!reading);
            update_message();
        });
    } else {
        refresh_->setEnabled(false);
    }
    fill_timeframes();
    fill_months();
    fill_accounts();
    fill_tickers();
    update_message();
}

TradeHistoryPanel::~TradeHistoryPanel() = default;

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
    ++building_;
    fill_timeframes();  // the date may have moved on (YTD)
    fill_accounts();
    fill_months();
    fill_tickers();
    --building_;
    update_message();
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
        if (svc_->results(s).summary.trades == 0) {
            QString when;
            if (s.month > 0) {
                when = QLocale(QLocale::English, QLocale::UnitedStates).standaloneMonthName(s.month) + " " + QString::number(s.from.year());
            } else if (auto* b = timeframes_->checkedButton(); b && b->text() == "YTD") {
                when = QString::number(s.from.year()) + " so far";
            } else {
                when = QString::number(s.from.year());
            }
            text = QString("No closed trades in %1. %2").arg(when, kNotRecorded);
        }
    }
    message_->setText(text);
    message_->setVisible(!text.isEmpty());
    scroll_->setVisible(text.isEmpty());
}

void TradeHistoryPanel::set_day_collapsed(bool on) {
    day_collapsed_ = on;
    day_body_->setVisible(!on);
    day_header_->setArrowType(on ? Qt::RightArrow : Qt::DownArrow);
}

void TradeHistoryPanel::emit_changed() {
    if (building_) return;
    update_message();
    Q_EMIT selection_changed();
    Q_EMIT state_changed();
}

void TradeHistoryPanel::apply_orientation() {
    const bool narrow = width() < kNarrowWidth;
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
    Q_EMIT selection_changed();
}

}  // namespace swa::ui
