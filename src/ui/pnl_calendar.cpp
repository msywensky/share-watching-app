// SPDX-License-Identifier: Apache-2.0
#include "ui/pnl_calendar.hpp"

#include "base/format.hpp"

#include <QApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QTableView>
#include <QToolButton>
#include <QVBoxLayout>

#include <cmath>

namespace swa::ui {

namespace {

QString trades_text(int n) { return fmt::plural(n, "trade", "trades"); }

bool scratch(double net) { return std::abs(net) < 0.005; }

}  // namespace

// ================================================================ model
void PnlCalendarModel::set_grid(trades::MonthGrid g) {
    beginResetModel();
    grid_ = std::move(g);
    endResetModel();
}

void PnlCalendarModel::set_selection(const QDate& from, const QDate& to, bool week) {
    if (from == sel_from_ && to == sel_to_ && week == sel_week_) return;
    sel_from_ = from;
    sel_to_ = to;
    sel_week_ = week;
    if (rowCount() > 0) Q_EMIT dataChanged(index(0, 0), index(rowCount() - 1, kColumns - 1), {SelectedRole});
}

void PnlCalendarModel::set_style(const PnlStyle& s) {
    style_ = s;
    if (rowCount() > 0) Q_EMIT dataChanged(index(0, 0), index(rowCount() - 1, kColumns - 1));
}

QModelIndex PnlCalendarModel::index_of(const QDate& day) const {
    for (int r = 0; r < grid_.rows.size(); ++r)
        for (int c = 0; c < 5; ++c)
            if (grid_.rows[r].days[c].date == day) return index(r, c);
    return {};
}

int PnlCalendarModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : grid_.rows.size(); }
int PnlCalendarModel::columnCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : kColumns; }

QVariant PnlCalendarModel::headerData(int section, Qt::Orientation o, int role) const {
    if (o != Qt::Horizontal) return {};
    static const char* names[] = {"MON", "TUE", "WED", "THU", "FRI", "WEEKLY TOTAL"};
    if (role == Qt::DisplayRole && section >= 0 && section < kColumns) return QString(names[section]);
    if (role == Qt::TextAlignmentRole) return int(Qt::AlignCenter);
    return {};
}

Qt::ItemFlags PnlCalendarModel::flags(const QModelIndex& idx) const {
    if (!idx.isValid() || idx.row() >= grid_.rows.size()) return Qt::NoItemFlags;
    const auto& row = grid_.rows[idx.row()];
    if (idx.column() == kWeekColumn) return row.trades > 0 ? Qt::ItemIsEnabled : Qt::NoItemFlags;
    return row.days[idx.column()].in_month ? Qt::ItemIsEnabled : Qt::NoItemFlags;
}

QVariant PnlCalendarModel::data(const QModelIndex& idx, int role) const {
    if (!idx.isValid() || idx.row() >= grid_.rows.size() || idx.column() >= kColumns) return {};
    const auto& row = grid_.rows[idx.row()];
    if (idx.column() == kWeekColumn) {
        switch (role) {
            case Qt::DisplayRole: return row.trades > 0 ? fmt::money_signed(row.total) : QString();
            case Qt::AccessibleTextRole:
                return row.trades > 0 ? QString("Week of %1: %2, %3")
                                            .arg(fmt::english_dates().toString(row.monday, "MMMM d"), fmt::money_signed(row.total), trades_text(row.trades))
                                      : QString("Week of %1: no trades").arg(fmt::english_dates().toString(row.monday, "MMMM d"));
            case Qt::ToolTipRole:
                return row.trades > 0 ? QString("Week of %1: %2 · list the week's trades")
                                            .arg(fmt::english_dates().toString(row.monday, "MMM d"), trades_text(row.trades))
                                      : QVariant();
            case DateRole: return row.monday;
            case NetRole: return row.total;
            case TradesRole: return row.trades;
            case InMonthRole: return true;
            case WeekRole: return true;
            case SelectedRole: return sel_week_ && sel_from_ >= row.monday && sel_from_ <= row.monday.addDays(4);
            default: return {};
        }
    }
    const auto& cell = row.days[idx.column()];
    switch (role) {
        case Qt::DisplayRole: {
            if (!cell.in_month) return QString();
            QStringList lines{QString::number(cell.date.day())};
            if (cell.holiday) lines << "Holiday";
            else if (cell.trades > 0) lines << fmt::money_signed(cell.net) << trades_text(cell.trades);
            return lines.join('\n');
        }
        case Qt::AccessibleTextRole: {
            if (!cell.in_month) return QString();
            QString t = fmt::english_dates().toString(cell.date, "dddd, MMMM d");
            if (cell.holiday) return t + ": holiday, " + *cell.holiday;
            return cell.trades > 0 ? t + ": " + fmt::money_signed(cell.net) + ", " + trades_text(cell.trades) : t + ": no trades";
        }
        case Qt::ToolTipRole: return cell.in_month && cell.holiday ? QVariant(*cell.holiday) : QVariant();
        case Qt::BackgroundRole:
            // Tinted by sign; neutral for no trades or a scratch day.
            if (!cell.in_month || cell.trades == 0 || scratch(cell.net)) return {};
            return style_.tint(cell.net);
        case DateRole: return cell.date;
        case NetRole: return cell.net;
        case TradesRole: return cell.trades;
        case InMonthRole: return cell.in_month;
        case HolidayRole: return cell.holiday.value_or(QString());
        case WeekRole: return false;
        case SelectedRole: return cell.in_month && !sel_week_ && sel_from_ == cell.date;
        default: return {};
    }
}

// ================================================================ delegate
QSize PnlCalendarDelegate::sizeHint(const QStyleOptionViewItem& opt, const QModelIndex&) const {
    QFont bold = tabular(opt.font);  // the net is painted bold
    bold.setBold(true);
    const QFontMetrics fm(opt.font), fb(bold);
    return {fb.horizontalAdvance("+$00,000.00") + 16, fm.height() * 2 + fb.height() + 18};
}

void PnlCalendarDelegate::paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& idx) const {
    const auto* model = qobject_cast<const PnlCalendarModel*>(idx.model());
    if (!model) return QStyledItemDelegate::paint(p, opt, idx);
    const PnlStyle& st = model->style();
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    const QRect r = opt.rect;
    const QVariant bg = idx.data(Qt::BackgroundRole);
    if (bg.canConvert<QColor>() && bg.value<QColor>().alpha() > 0) p->fillRect(r, bg.value<QColor>());
    const bool in_month = idx.data(PnlCalendarModel::InMonthRole).toBool();
    const bool week = idx.data(PnlCalendarModel::WeekRole).toBool();
    const int trades = idx.data(PnlCalendarModel::TradesRole).toInt();
    const double net = idx.data(PnlCalendarModel::NetRole).toDouble();
    const QString holiday = idx.data(PnlCalendarModel::HolidayRole).toString();

    QFont base = tabular(opt.font);
    QFont bold = base;
    bold.setBold(true);
    QFont small = base;
    small.setPointSizeF(base.pointSizeF() * 0.85);
    const QFontMetrics fm(base), fmb(bold), fms(small);

    if (week) {
        if (trades > 0) {
            p->setFont(bold);
            p->setPen(st.color(net));
            const int h = fmb.height() + fms.height();
            QRect line(r.left(), r.center().y() - h / 2, r.width(), fmb.height());
            p->drawText(line, Qt::AlignCenter, fmt::money_signed(net));
            p->setFont(small);
            p->setPen(st.muted);
            p->drawText(line.translated(0, fmb.height()), Qt::AlignCenter, trades == 1 ? "1 trade" : QString("%1 trades").arg(trades));
        }
    } else if (in_month) {
        const QDate date = idx.data(PnlCalendarModel::DateRole).toDate();
        const int h = fm.height() + fmb.height() + fms.height();
        int y = r.center().y() - h / 2;
        p->setFont(base);
        p->setPen(trades > 0 || !holiday.isEmpty() ? st.text : st.muted);
        p->drawText(QRect(r.left(), y, r.width(), fm.height()), Qt::AlignCenter, QString::number(date.day()));
        y += fm.height();
        if (!holiday.isEmpty()) {
            p->setFont(small);
            p->setPen(st.muted);
            p->drawText(QRect(r.left(), y, r.width(), fmb.height()), Qt::AlignCenter, "Holiday");
        } else if (trades > 0) {
            p->setFont(bold);
            p->setPen(st.color(net));
            p->drawText(QRect(r.left(), y, r.width(), fmb.height()), Qt::AlignCenter, fmt::money_signed(net));
            y += fmb.height();
            p->setFont(small);
            p->setPen(st.muted);
            p->drawText(QRect(r.left(), y, r.width(), fms.height()), Qt::AlignCenter,
                        trades == 1 ? "1 trade" : QString("%1 trades").arg(trades));
        }
    }
    // The selection ring (the day or week the day table lists), and the keyboard focus.
    if (idx.data(PnlCalendarModel::SelectedRole).toBool()) {
        p->setPen(QPen(st.highlight, 2));
        p->setBrush(Qt::NoBrush);
        p->drawRoundedRect(QRectF(r).adjusted(2, 2, -2, -2), 4, 4);
    } else if (opt.state & QStyle::State_HasFocus) {
        QColor c = st.highlight;
        c.setAlphaF(0.6);
        p->setPen(QPen(c, 1, Qt::DashLine));
        p->setBrush(Qt::NoBrush);
        p->drawRoundedRect(QRectF(r).adjusted(3, 3, -3, -3), 4, 4);
    }
    p->restore();
}

// ================================================================ widget
PnlCalendar::PnlCalendar(QWidget* parent) : QWidget(parent) {
    setObjectName("pnl_calendar");
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(6);
    auto* head = new QHBoxLayout;
    head->setContentsMargins(0, 0, 0, 0);
    title_ = new QLabel(this);
    title_->setObjectName("calendar_title");
    QFont tf = title_->font();
    tf.setBold(true);
    title_->setFont(tf);
    head->addWidget(title_);
    head->addStretch(1);
    prev_ = new QToolButton(this);
    prev_->setObjectName("calendar_prev");
    prev_->setText(QString::fromUtf8("‹ Prev month"));
    prev_->setAccessibleName("Previous month");
    next_ = new QToolButton(this);
    next_->setObjectName("calendar_next");
    next_->setText(QString::fromUtf8("Next month ›"));
    next_->setAccessibleName("Next month");
    month_ = new QLabel(this);
    month_->setObjectName("calendar_month");
    month_->setAlignment(Qt::AlignCenter);
    month_->setMinimumWidth(QFontMetrics(month_->font()).horizontalAdvance("September 2026") + 16);
    head->addWidget(prev_);
    head->addWidget(month_);
    head->addWidget(next_);
    v->addLayout(head);

    model_ = new PnlCalendarModel(this);
    view_ = new QTableView(this);
    view_->setObjectName("calendar_table");
    view_->setAccessibleName("P&L calendar");
    view_->setModel(model_);
    view_->setItemDelegate(new PnlCalendarDelegate(view_));
    view_->setSelectionMode(QAbstractItemView::NoSelection);
    view_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    view_->setFocusPolicy(Qt::StrongFocus);
    view_->verticalHeader()->hide();
    view_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    view_->horizontalHeader()->setHighlightSections(false);
    view_->verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    view_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    view_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    view_->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);
    view_->setMouseTracking(true);
    v->addWidget(view_);

    summary_ = new QLabel(this);
    summary_->setObjectName("calendar_summary");
    summary_->setTextFormat(Qt::RichText);
    summary_->setWordWrap(true);
    v->addWidget(summary_);

    connect(prev_, &QToolButton::clicked, this, &PnlCalendar::prev_requested);
    connect(next_, &QToolButton::clicked, this, &PnlCalendar::next_requested);
    connect(view_, &QTableView::clicked, this, &PnlCalendar::activate);
    // Return, Enter or Space on the current cell chooses it: handled here, as macOS's item views don't activate on Enter.
    view_->installEventFilter(this);
}

bool PnlCalendar::eventFilter(QObject* obj, QEvent* e) {
    if (obj == view_ && e->type() == QEvent::KeyPress) {
        const int key = static_cast<QKeyEvent*>(e)->key();
        if ((key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Space) && view_->currentIndex().isValid()) {
            activate(view_->currentIndex());
            return true;
        }
    }
    return QWidget::eventFilter(obj, e);
}

void PnlCalendar::changeEvent(QEvent* e) {
    QWidget::changeEvent(e);
    if (e->type() == QEvent::FontChange)
        month_->setMinimumWidth(QFontMetrics(month_->font()).horizontalAdvance("September 2026") + 16);
}

void PnlCalendar::set_month(trades::MonthGrid g, bool can_prev, bool can_next) {
    const QString name = g.month > 0 ? fmt::english_dates().toString(QDate(g.year, g.month, 1), "MMMM yyyy") : QString();
    title_->setText(name.isEmpty() ? QString("P&L calendar") : QString::fromUtf8("P&L calendar — ") + name);
    month_->setText(name);
    prev_->setEnabled(can_prev);
    next_->setEnabled(can_next);
    model_->set_grid(std::move(g));
    update_summary();
    view_->updateGeometry();
}

void PnlCalendar::set_selection(const QDate& from, const QDate& to, bool week) { model_->set_selection(from, to, week); }

void PnlCalendar::set_style(const PnlStyle& s) {
    model_->set_style(s);
    update_summary();
}

QString PnlCalendar::summary_text(const trades::MonthGrid& g) {
    if (g.month <= 0) return {};
    const QString name = fmt::english_dates().toString(QDate(g.year, g.month, 1), "MMMM yyyy");
    const QString ratio = g.win_ratio ? fmt::percent(*g.win_ratio) : QString::fromUtf8("—");
    return QString("%1 summary: Net P&L %2 | %3 green %4 / %5 red %6 | Win ratio %7")
        .arg(name, fmt::money_signed(g.net))
        .arg(g.green)
        .arg(g.green == 1 ? "day" : "days")
        .arg(g.red)
        .arg(g.red == 1 ? "day" : "days", ratio);
}

void PnlCalendar::update_summary() {
    const auto& g = model_->grid();
    if (g.month <= 0) {
        summary_->clear();
        return;
    }
    // The same text, with the net in its colour.
    const QString plain = summary_text(g).toHtmlEscaped();
    const QString net = fmt::money_signed(g.net).toHtmlEscaped();
    QString html = plain;
    html.replace(net, coloured(fmt::money_signed(g.net), g.net, model_->style()));
    summary_->setText(html);
    summary_->setAccessibleName(summary_text(g));
}

void PnlCalendar::activate(const QModelIndex& idx) {
    if (!idx.isValid() || !(model_->flags(idx) & Qt::ItemIsEnabled)) return;
    const QDate d = idx.data(PnlCalendarModel::DateRole).toDate();
    if (!d.isValid()) return;
    if (idx.data(PnlCalendarModel::WeekRole).toBool()) Q_EMIT week_clicked(d);
    else Q_EMIT day_clicked(d);
}

}  // namespace swa::ui
