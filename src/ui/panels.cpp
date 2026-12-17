// SPDX-License-Identifier: Apache-2.0
#include "ui/panels.hpp"
#include "ui/link_button.hpp"

#include <QCheckBox>
#include <QIcon>
#include <QPixmap>
#include <QPainterPath>
#include <QPainter>
#include <QComboBox>
#include <QDateTime>
#include <QTimeZone>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopedValueRollback>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableView>

#include <algorithm>
#include <QScrollBar>
#include <QShowEvent>
#include <QTextStream>
#include <QToolButton>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <cmath>
#include <utility>

#include "history/history.hpp"
#include "market/market.hpp"
#include "options/options.hpp"
#include "portfolio/portfolio.hpp"
#include "ui/dialogs.hpp"
#include "ui/order_ticket.hpp"

namespace swa::ui {
namespace {
// Row height from the table's font, kept in step when the interface font changes (Settings -> Display).
class RowHeightFollower final : public QObject {
public:
    explicit RowHeightFollower(QTableView* t) : QObject(t), t_(t) { apply(); }
    bool eventFilter(QObject* o, QEvent* e) override {
        if (o == t_ && e->type() == QEvent::FontChange) apply();
        return false;
    }
    void apply() { t_->verticalHeader()->setDefaultSectionSize(std::max(22, QFontMetrics(t_->font()).height() + 8)); }

private:
    QTableView* t_;
};
}  // namespace

void follow_font_row_height(QTableView* t) { t->installEventFilter(new RowHeightFollower(t)); }


namespace {
QToolButton* tool(const QString& text, const QString& tip, QWidget* parent, bool checkable = false) {
    auto* b = new QToolButton(parent);
    b->setText(text);
    b->setToolTip(tip);
    b->setCheckable(checkable);
    b->setAutoRaise(true);
    return b;
}
QTableWidgetItem* cell(const QString& s, bool right = false) {
    auto* it = new QTableWidgetItem(s);
    if (right) it->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    return it;
}
QString money(double v, int dec = 2) { return std::isfinite(v) ? QLocale::system().toString(v, 'f', dec) : QStringLiteral("—"); }
}  // namespace

// ================================================================ symbol state icons
SymbolState symbol_state(AppContext& ctx, const Instrument& in) {
    if (!in.valid()) return SymbolState::Unknown;
    if (in.synthetic) return SymbolState::Live;  // the demo feed
    if (ctx.calendar && !ctx.calendar->is_open(in.exchange, QDateTime::currentMSecsSinceEpoch()).value_or(true))
        return SymbolState::Closed;
    if (ctx.hub) {
        if (const auto f = ctx.hub->last(hub::FeedStatusTopic{in.id})) {
            if (f->state == "live" || f->state == "demo") return SymbolState::Live;
            if (f->state == "snapshot") return SymbolState::Snapshot;
        }
        if (const auto q = ctx.hub->last(hub::SnapshotTopic{in.id})) {
            if (q->live || q->source == "demo") return SymbolState::Live;
            if (q->source == "snapshot") return SymbolState::Snapshot;
        }
    }
    return SymbolState::Unknown;
}

QIcon symbol_state_icon(SymbolState st) {
    static QHash<int, QIcon> cache;
    if (st == SymbolState::Unknown) return {};
    if (cache.contains(int(st))) return cache.value(int(st));
    QPixmap pm(32, 32);
    pm.setDevicePixelRatio(2.0);  // drawn on a 16 x 16 grid, sharp on high-DPI screens
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    if (st == SymbolState::Live) {
        // Lightning bolt.
        QPolygonF bolt;
        bolt << QPointF(9.6, 0.8) << QPointF(3.2, 9.2) << QPointF(7.4, 9.2) << QPointF(6.0, 15.2) << QPointF(12.8, 6.4)
             << QPointF(8.6, 6.4) << QPointF(10.6, 0.8);
        p.setPen(QPen(QColor(230, 150, 0), 0.8));
        p.setBrush(QColor(255, 196, 0));
        p.drawPolygon(bolt);
    } else if (st == SymbolState::Snapshot) {
        // Snail: body, head with eye stalks, and a spiral shell.
        p.setPen(QPen(QColor(85, 139, 47), 0.8));
        p.setBrush(QColor(156, 204, 101));
        p.drawRoundedRect(QRectF(0.8, 11.0, 14.4, 3.6), 1.8, 1.8);
        p.drawEllipse(QPointF(13.6, 10.4), 1.7, 1.7);
        p.setPen(QPen(QColor(85, 139, 47), 0.9));
        p.drawLine(QPointF(13.0, 9.2), QPointF(12.2, 5.8));
        p.drawLine(QPointF(14.4, 9.2), QPointF(15.2, 6.0));
        p.setBrush(QColor(85, 139, 47));
        p.drawEllipse(QPointF(12.2, 5.6), 0.7, 0.7);
        p.drawEllipse(QPointF(15.2, 5.8), 0.7, 0.7);
        p.setPen(QPen(QColor(109, 76, 65), 0.9));
        p.setBrush(QColor(188, 140, 110));
        p.drawEllipse(QPointF(6.8, 8.0), 4.8, 4.8);
        p.setBrush(Qt::NoBrush);
        QPainterPath spiral;
        spiral.moveTo(6.8, 8.0);
        spiral.arcTo(QRectF(5.6, 6.8, 2.4, 2.4), 0, 270);
        spiral.arcTo(QRectF(4.0, 5.2, 5.6, 5.6), 270, 300);
        p.drawPath(spiral);
    } else {
        // Closed eye: a lowered lid with lashes.
        p.setPen(QPen(QColor(144, 164, 174), 1.6, Qt::SolidLine, Qt::RoundCap));
        p.setBrush(Qt::NoBrush);
        QPainterPath lid;
        lid.moveTo(1.5, 6.5);
        lid.quadTo(8.0, 13.0, 14.5, 6.5);
        p.drawPath(lid);
        p.setPen(QPen(QColor(144, 164, 174), 1.3, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(4.0, 9.0), QPointF(2.8, 11.6));
        p.drawLine(QPointF(8.0, 9.8), QPointF(8.0, 12.8));
        p.drawLine(QPointF(12.0, 9.0), QPointF(13.2, 11.6));
    }
    p.end();
    QIcon icon(pm);
    cache.insert(int(st), icon);
    return icon;
}

QString symbol_state_tip(SymbolState st) {
    switch (st) {
        case SymbolState::Live: return "Live: real-time stream";
        case SymbolState::Snapshot: return "Snapshot: no stream line is free; refreshed by snapshots (about every 15 s)";
        case SymbolState::Closed: return "Closed: the market is not trading now";
        default: return {};
    }
}

// ================================================================ watchlist
void remember_columns(QHeaderView* h, store::UserStore* user, const QString& key) {
    h->setSectionsMovable(true);
    h->setFirstSectionMovable(true);
    if (user) {
        const QByteArray state = QByteArray::fromBase64(user->setting(key).toString().toLatin1());
        if (!state.isEmpty() && h->restoreState(state)) h->setSectionsMovable(true);
    }
    // Widths change often while dragging: save once things settle.
    auto* timer = new QTimer(h);
    timer->setSingleShot(true);
    timer->setInterval(400);
    QObject::connect(timer, &QTimer::timeout, h, [h, user, key] {
        if (user) user->set_setting(key, QString::fromLatin1(h->saveState().toBase64()));
    });
    QObject::connect(h, &QHeaderView::sectionMoved, timer, [timer] { timer->start(); });
    QObject::connect(h, &QHeaderView::sectionResized, timer, [timer] { timer->start(); });
    h->setContextMenuPolicy(Qt::CustomContextMenu);
    QObject::connect(h, &QHeaderView::customContextMenuRequested, h, [h, timer](const QPoint& p) {
        QMenu m(h);
        m.addAction("Reset column order", [h, timer] {
            for (int logical = 0; logical < h->count(); ++logical) h->moveSection(h->visualIndex(logical), logical);
            timer->start();
        });
        m.exec(h->mapToGlobal(p));
    });
}

// ---------------------------------------------------------------- WatchlistModel
WatchlistModel::WatchlistModel(AppContext& ctx, QObject* parent) : LiveTableModel(parent), ctx_(ctx) {}

int WatchlistModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : int(rows_.size()); }
int WatchlistModel::columnCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : int(cols_.size()); }

QVariant WatchlistModel::headerData(int section, Qt::Orientation o, int role) const {
    if (o == Qt::Horizontal && role == Qt::DisplayRole && section >= 0 && section < cols_.size()) return cols_[section];
    return {};
}

void WatchlistModel::set_columns(const QStringList& cols) {
    beginResetModel();
    cols_ = cols;
    endResetModel();
}

void WatchlistModel::reset_rows(std::vector<std::unique_ptr<Row>> rows) {
    flush();
    beginResetModel();
    rows_ = std::move(rows);
    endResetModel();
}

void WatchlistModel::append(std::unique_ptr<Row> row) {
    flush();
    beginInsertRows({}, int(rows_.size()), int(rows_.size()));
    rows_.push_back(std::move(row));
    endInsertRows();
}

void WatchlistModel::remove(int r) {
    if (r < 0 || r >= int(rows_.size())) return;
    flush();
    beginRemoveRows({}, r, r);
    rows_.erase(rows_.begin() + r);
    endRemoveRows();
}

void WatchlistModel::swap(int a, int b) {
    if (a < 0 || b < 0 || a >= int(rows_.size()) || b >= int(rows_.size())) return;
    std::swap(rows_[a], rows_[b]);
    mark_changed(a);
    mark_changed(b);
}

void WatchlistModel::apply_snapshot(InstrumentId id, const hub::QuoteSnapshot& s) {
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    for (int r = 0; r < int(rows_.size()); ++r) {
        auto& row = *rows_[r];
        if (row.in.id != id) continue;
        if (flash_ && std::isfinite(row.last_shown) && std::isfinite(s.last) && s.last != row.last_shown) {
            row.flash_until = now + 450;
            row.flash_up = s.last > row.last_shown;
            const int c = int(cols_.indexOf("Last"));
            if (c >= 0) QTimer::singleShot(460, this, [this, r, c] { mark_changed(r, c); });
        }
        row.last_shown = s.last;
        row.snap = s;
        row.has_snap = true;
        mark_changed(r);
    }
}

void WatchlistModel::apply_option_tick(InstrumentId id, const hub::OptionTick& t) {
    for (int r = 0; r < int(rows_.size()); ++r) {
        auto& row = *rows_[r];
        if (row.in.id != id) continue;
        if (options::merge_tick(row.otick, t) || !row.has_otick) {
            row.has_otick = true;
            mark_changed(r);
        }
    }
}

void WatchlistModel::refresh_all() {
    for (int r = 0; r < int(rows_.size()); ++r) mark_changed(r);
}

QString WatchlistModel::status_text(const Row& row) const {
    const auto& s = row.snap;
    const bool closed = !row.in.synthetic && ctx_.calendar &&
                        !ctx_.calendar->is_open(row.in.exchange, QDateTime::currentMSecsSinceEpoch()).value_or(true);
    if (muted_.contains(row.in.symbol())) return "Live off";
    if (row.in.is_option()) {
        if (!row.has_otick) return "…";
        if (row.in.synthetic) return "Demo";
        if (closed) return "Closed";
        const auto o = row.otick.bid.valid() ? row.otick.bid.origin : row.otick.last.origin;
        return o == hub::FieldOrigin::Stream ? "Live" : o == hub::FieldOrigin::Snapshot ? "Snapshot" : "…";
    }
    if (!row.has_snap) return "…";
    if (s.source == "demo") return "Demo";
    if (closed) return "Closed";
    if (s.live) return "Live";
    if (s.source == "snapshot") return "Snapshot";
    return s.stale ? "Stale" : "Closed";
}

QString WatchlistModel::cell_text(int r, const QString& col) const {
    if (r < 0 || r >= int(rows_.size())) return {};
    const Row& row = *rows_[r];
    const auto& s = row.snap;
    const double last = s.last;
    const double ref = std::isfinite(s.previous_close) ? s.previous_close : s.open;
    const double chg = last - ref;
    const double pct = ref != 0 ? 100.0 * chg / ref : kNaN;
    const int dec = row.item.decimals >= 0 ? row.item.decimals : decimals_;
    if (col == "Symbol") return row.item.display_name.isEmpty() ? row.in.display_name() : row.item.display_name;
    if (row.in.is_option()) {
        // An option row: "AAPL 18 Dec 26 250 C", values from its option ticks.
        const auto& o = row.otick;
        auto v = [](const hub::OptionField& f) { return f.valid() ? f.value : kNaN; };
        const int odec = dec >= 0 ? dec : 2;
        const double olast = v(o.last), oprev = v(o.previous_close), ochg = olast - oprev;
        if (col == "Description") return row.in.name.isEmpty() ? row.in.display_name() : row.in.name;
        if (col == "Last") return format_price(olast, odec);
        if (col == "Bid") return format_price(v(o.bid), odec);
        if (col == "Ask") return format_price(v(o.ask), odec);
        if (col == "Chg") return std::isfinite(ochg) ? (ochg >= 0 ? "+" : "") + format_price(ochg, odec) : QStringLiteral("—");
        if (col == "Chg %")
            return std::isfinite(ochg) && oprev != 0 ? QString("%1%2%").arg(ochg >= 0 ? "+" : "").arg(100 * ochg / oprev, 0, 'f', 2)
                                                     : QStringLiteral("—");
        if (col == "Volume") return o.volume.valid() ? QLocale::system().toString(o.volume.value, 'f', 0) : QStringLiteral("—");
        if (col == "IV") return o.iv.valid() ? QString("%1%").arg(o.iv.value * 100, 0, 'f', 1) : QStringLiteral("—");
        if (col == "Delta") return o.delta.valid() ? QString::number(o.delta.value, 'f', 3) : QStringLiteral("—");
        if (col == "Currency") return row.in.currency;
        if (col == "Status") return status_text(row);
        if (col == "Updated") {
            const Millis t = std::max(o.bid.time, o.last.time);
            return t ? QDateTime::fromMSecsSinceEpoch(t).toString("HH:mm:ss") : QString();
        }
        if (col == "Source") {
            const auto& f = o.bid.valid() ? o.bid : o.last;
            if (row.in.synthetic) return "demo";
            if (f.origin == hub::FieldOrigin::Snapshot && f.time)
                return QString("snapshot %1s").arg(std::max<qint64>(0, (QDateTime::currentMSecsSinceEpoch() - f.time) / 1000));
            QString src = f.origin == hub::FieldOrigin::Stream ? "stream" : QString();
            if (ctx_.chain && ctx_.chain->provider() && ctx_.chain->provider()->feed() == "indicative") src += " (indicative, delayed)";
            return src;
        }
        return QStringLiteral("—");
    }
    if (col == "IV" || col == "Delta") return {};
    if (col == "Source") {
        if (!row.has_snap) return {};
        if (s.source == "snapshot" && s.time)
            return QString("snapshot %1s").arg(std::max<qint64>(0, (QDateTime::currentMSecsSinceEpoch() - s.time) / 1000));
        return s.source;
    }
    if (col == "Description") return row.in.name;
    if (col == "Last") return format_price(last, dec);
    if (col == "Chg") return std::isfinite(chg) ? (chg >= 0 ? "+" : "") + format_price(chg, dec) : QStringLiteral("—");
    if (col == "Chg %") return std::isfinite(pct) ? QString("%1%2%").arg(pct >= 0 ? "+" : "").arg(pct, 0, 'f', 2) : QStringLiteral("—");
    if (col == "Bid") return format_price(s.bid, dec);
    if (col == "Ask") return format_price(s.ask, dec);
    if (col == "Currency") return row.in.currency;
    if (col == "Status") return status_text(row);
    if (col == "Updated") return s.time ? QDateTime::fromMSecsSinceEpoch(s.time).toString("HH:mm:ss") : QString();
    if (col == "Open") return format_price(s.open, dec);
    if (col == "High") return format_price(s.high, dec);
    if (col == "Low") return format_price(s.low, dec);
    if (col == "Volume") return std::isfinite(s.volume) ? QLocale::system().toString(s.volume, 'f', 0) : QStringLiteral("—");
    if (col == "Prev close") return format_price(s.previous_close, dec);
    return {};
}

QVariant WatchlistModel::data(const QModelIndex& idx, int role) const {
    if (!idx.isValid() || idx.row() >= int(rows_.size()) || idx.column() >= cols_.size()) return {};
    const Row& row = *rows_[idx.row()];
    const QString& col = cols_[idx.column()];
    switch (role) {
        case Qt::DisplayRole: return cell_text(idx.row(), col);
        case Qt::TextAlignmentRole: {
            static const QStringList left = {"Symbol", "Description", "Currency", "Status"};
            return int(left.contains(col) ? Qt::AlignLeft | Qt::AlignVCenter : Qt::AlignRight | Qt::AlignVCenter);
        }
        case Qt::ForegroundRole: {
            if (col == "Chg" || col == "Chg %") {
                const double ref = std::isfinite(row.snap.previous_close) ? row.snap.previous_close : row.snap.open;
                const double chg = row.snap.last - ref;
                if (std::isfinite(chg)) return chg >= 0 ? up_ : down_;
            }
            if (col == "Status") {
                const QString st = status_text(row);
                if (st == "Snapshot" || st == "Stale" || st == "Live off") return QColor(255, 152, 0);
            }
            return {};
        }
        case Qt::BackgroundRole:
            if (col == "Last" && row.flash_until > QDateTime::currentMSecsSinceEpoch()) {
                QColor bg = row.flash_up ? up_ : down_;
                bg.setAlpha(90);
                return bg;
            }
            return {};
        case Qt::DecorationRole:
        case Qt::ToolTipRole:
            if (col == "Symbol") {
                const QString st = status_text(row);
                const SymbolState s = st == "Live" || st == "Demo" ? SymbolState::Live
                                      : st == "Snapshot"           ? SymbolState::Snapshot
                                      : st == "Closed"             ? SymbolState::Closed
                                                                   : SymbolState::Unknown;
                if (role == Qt::DecorationRole) return symbol_state_icon(s);
                // An option row shows its OCC code in the tooltip.
                return row.in.is_option() ? row.in.symbol() + "\n" + symbol_state_tip(s) : symbol_state_tip(s);
            }
            return {};
        default: return {};
    }
}

// ---------------------------------------------------------------- WatchlistPanel
WatchlistPanel::WatchlistPanel(AppContext& ctx, QWidget* parent) : QWidget(parent), ctx_(ctx) {
    model_ = new WatchlistModel(ctx_, this);
    // Status icons follow markets opening and closing.
    auto* clock = new QTimer(this);
    clock->setInterval(30000);
    connect(clock, &QTimer::timeout, model_, &WatchlistModel::refresh_all);
    clock->start();
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(2, 2, 2, 2);
    auto* bar = new QHBoxLayout();
    live_ = tool("Live", "Live Update: on = stream where a line is free, else snapshots; off = no live updates", this, true);
    live_->setChecked(ctx_.user->setting("watchlist_live", true).toBool());
    display_ = tool("Hide", "Display/Hide the watchlist", this, true);
    auto* add = tool("+ Add", "Add a symbol to the watchlist", this);
    auto* settings = tool("⚙", "Watchlist settings", this);
    link_btn_ = new LinkButton(this);
    link_btn_->setToolTip("Symbol-link group: clicked symbols go to the charts in this colour "
                          "(No link: the chart that last had focus)");
    connect(link_btn_, &LinkButton::group_chosen, this, [this](int g) { set_link_group(g); });
    bar->addWidget(link_btn_);
    bar->addWidget(live_);
    bar->addWidget(display_);
    bar->addStretch(1);
    bar->addWidget(add);
    bar->addWidget(settings);
    v->addLayout(bar);
    table_ = new QTableView(this);
    table_->setModel(model_);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->verticalHeader()->hide();
    follow_font_row_height(table_);
    table_->setContextMenuPolicy(Qt::CustomContextMenu);
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->horizontalHeader()->setSectionsMovable(true);
    table_->horizontalHeader()->setFirstSectionMovable(true);
    // Column widths: the user's are kept by column name; the others fit their contents (fit_columns).
    const auto saved_widths = QJsonDocument::fromJson(ctx_.user->setting("watchlist_widths").toString().toUtf8()).object();
    for (auto it = saved_widths.begin(); it != saved_widths.end(); ++it)
        if (it.value().toInt() > 0) widths_[it.key()] = it.value().toInt();
    widths_timer_.setSingleShot(true);
    widths_timer_.setInterval(400);  // dragging an edge changes the width often: save once it settles
    connect(&widths_timer_, &QTimer::timeout, this, &WatchlistPanel::save_widths);
    fit_timer_.setSingleShot(true);
    fit_timer_.setInterval(500);  // not restarted by later ticks: a streaming list fits at most twice a second
    connect(&fit_timer_, &QTimer::timeout, this, [this] {
        const bool full = std::exchange(fit_full_, false);
        fit_columns(!full);
    });
    connect(table_->horizontalHeader(), &QHeaderView::sectionResized, this, [this](int logical, int, int size) {
        auto* h = table_->horizontalHeader();
        // Not the user's: our own fitting, and the last column, which stretches to the panel's edge.
        if (sizing_ || size <= 0 || (h->stretchLastSection() && h->visualIndex(logical) == h->count() - 1)) return;
        const QString name = model_->columns().value(logical);
        if (name.isEmpty()) return;
        widths_[name] = size;
        widths_timer_.start();
    });
    // Dragging a column header reorders the chosen columns (Settings shows the same order).
    connect(table_->horizontalHeader(), &QHeaderView::sectionMoved, this, [this] {
        auto* h = table_->horizontalHeader();
        QStringList order;
        for (int vis = 0; vis < h->count(); ++vis) order << model_->columns().value(h->logicalIndex(vis));
        if (order.size() != model_->columns().size() || order == model_->columns()) return;
        ctx_.user->set_setting("watchlist_columns", order);
        QTimer::singleShot(0, this, [this, order] {
            auto* hh = table_->horizontalHeader();
            {
                const QSignalBlocker quiet(hh);
                for (int logical = 0; logical < hh->count(); ++logical)
                    if (hh->visualIndex(logical) != logical) hh->moveSection(hh->visualIndex(logical), logical);
            }
            show_columns(order);
        });
    });
    table_->horizontalHeader()->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(table_->horizontalHeader(), &QHeaderView::customContextMenuRequested, this, [this](const QPoint& p) {
        QMenu m(this);
        m.addAction("Choose and order columns…", [this] { settings_dialog(); });
        m.addAction("Fit columns to contents", [this] { fit_columns_to_contents(); });
        m.exec(table_->horizontalHeader()->mapToGlobal(p));
    });
    v->addWidget(table_, 1);
    live_on_ = live_->isChecked();
    show_columns(ctx_.user->setting("watchlist_columns", QStringList{"Symbol", "Last", "Chg", "Chg %", "Currency", "Status"}).toStringList());
    // New values (and rows) can be wider than their column; the interface font changes every width.
    connect(model_, &QAbstractItemModel::dataChanged, this, [this] { fit_soon(false); });
    connect(model_, &QAbstractItemModel::rowsInserted, this, [this] { fit_soon(false); });
    table_->installEventFilter(this);
    model_->set_decimals(ctx_.user->setting("watchlist_decimals", -1).toInt());
    model_->set_flash(ctx_.user->setting("watchlist_flash", true).toBool());
    // Visibility drives demand: only rows on screen, while the panel is shown and Live is on.
    demand_timer_.setSingleShot(true);
    demand_timer_.setInterval(100);
    connect(&demand_timer_, &QTimer::timeout, this, &WatchlistPanel::update_demand);
    connect(table_->verticalScrollBar(), &QScrollBar::valueChanged, &demand_timer_, [this] { demand_timer_.start(); });
    table_->viewport()->installEventFilter(this);
    connect(live_, &QToolButton::toggled, this, [this](bool on) {
        live_on_ = on;
        ctx_.user->set_setting("watchlist_live", on);
        update_demand();
    });
    setProperty("swaLiveUser", "Watchlist");  // named in the Live symbols panel
    if (ctx_.hub)
        muted_sub_ = ctx_.hub->subscribe(hub::LiveMutedTopic{}, this, [this](const QStringList& names) {
            model_->set_muted(names);
            model_->refresh_all();
        });
    connect(display_, &QToolButton::toggled, this, [this](bool hidden) {
        table_->setVisible(!hidden);
        display_->setText(hidden ? "Show" : "Hide");
        update_demand();
    });
    connect(add, &QToolButton::clicked, this, &WatchlistPanel::add_dialog);
    connect(settings, &QToolButton::clicked, this, &WatchlistPanel::settings_dialog);
    connect(table_, &QTableView::doubleClicked, this, [this](const QModelIndex& i) {
        auto& rows = model_->rows();
        if (i.row() >= 0 && i.row() < int(rows.size())) Q_EMIT open_symbol(chart_target(rows[i.row()]->in), false);
    });
    connect(table_, &QTableView::customContextMenuRequested, this, &WatchlistPanel::context_menu);
    reload();
}

void WatchlistPanel::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    demand_timer_.start();
}

void WatchlistPanel::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    update_demand();  // hidden: release demand at once
}

bool WatchlistPanel::eventFilter(QObject* o, QEvent* e) {
    if (o == table_->viewport() && e->type() == QEvent::Resize) demand_timer_.start();
    if (o == table_ && e->type() == QEvent::FontChange) fit_soon(true);  // the interface font comes after the first fit
    return QWidget::eventFilter(o, e);
}

void WatchlistPanel::show_columns(const QStringList& cols) {
    {
        const QScopedValueRollback<bool> ours(sizing_, true);
        model_->set_columns(cols);
    }
    fit_columns(false);
}

void WatchlistPanel::fit_columns(bool grow_only) {
    auto* h = table_->horizontalHeader();
    const QStringList& cols = model_->columns();
    const QScopedValueRollback<bool> ours(sizing_, true);
    if (!grow_only) fitted_.clear();
    for (int i = 0; i < cols.size() && i < h->count(); ++i) {
        const QString& name = cols[i];
        if (const auto it = widths_.constFind(name); it != widths_.cend()) {
            if (!grow_only && h->sectionSize(i) != *it) h->resizeSection(i, *it);
            continue;
        }
        // As QTableView::resizeColumnToContents: the widest cell, or the header's text. (Public on the base class.)
        const int want = std::max(static_cast<const QAbstractItemView*>(table_)->sizeHintForColumn(i), h->sectionSizeHint(i));
        if (want <= 0 || (grow_only && want <= fitted_.value(name))) continue;
        fitted_[name] = want;
        h->resizeSection(i, want);
    }
}

void WatchlistPanel::fit_soon(bool full) {
    fit_full_ = fit_full_ || full;
    if (!fit_timer_.isActive()) fit_timer_.start();
}

void WatchlistPanel::save_widths() {
    widths_timer_.stop();
    QJsonObject o;
    for (auto it = widths_.cbegin(); it != widths_.cend(); ++it) o[it.key()] = it.value();
    ctx_.user->set_setting("watchlist_widths", QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
}

void WatchlistPanel::fit_columns_to_contents() {
    widths_.clear();
    save_widths();
    fit_columns(false);
}

Instrument WatchlistPanel::chart_target(const Instrument& in) const {
    if (!in.is_option()) return in;
    if (in.underlying)
        if (auto u = ctx_.master->by_id(in.underlying)) return *u;
    // Else the stock its root names by the shared rule (0016 C2), as the chart and the trade markers do: DEMO1's options
    // under DEMO1, SPXW's under SPX, AAPL1's under AAPL.
    if (!in.option_root.isEmpty())
        if (auto u = ctx_.master->resolve(ctx_.master->underlying_of_root(in.option_root))) return *u;
    return {};
}

QSet<InstrumentId> WatchlistPanel::demanded() const {
    QSet<InstrumentId> out;
    for (const auto& r : model_->rows())
        if (r->demand.active()) out.insert(r->in.id);
    return out;
}

void WatchlistPanel::update_demand() {
    auto& rows = model_->rows();
    const bool shown = isVisible() && table_->isVisible() && live_on_;
    int first = 0, last = -1;
    if (shown && !rows.empty()) {
        const int h = table_->viewport()->height();
        first = std::max(0, table_->rowAt(0));
        last = table_->rowAt(std::max(0, h - 1));
        if (last < 0) last = int(rows.size()) - 1;  // the table ends above the bottom edge
    }
    // Bid and Ask columns need the Quotes channel too.
    const bool quotes = model_->columns().contains("Bid") || model_->columns().contains("Ask");
    const int channels = hub::default_channels(hub::WatchlistDemand) | (quotes ? hub::QuotesChannel : 0);
    for (int r = 0; r < int(rows.size()); ++r) {
        auto& row = *rows[r];
        const bool want = shown && r >= first && r <= last;
        if (want && !row.demand.active() && row.in.is_option())  // options: quotes and trades, same live path
            row.demand = ctx_.hub->subscribe(hub::OptionTickTopic{row.in.id}, this, [](const hub::OptionTick&) {}, hub::Throttle::latest(1000),
                                             hub::WatchlistDemand, hub::QuotesChannel | hub::TradesChannel);
        else if (want && !row.demand.active())
            row.demand = ctx_.hub->subscribe(hub::TradeTopic{row.in.id}, this, [](const hub::TradeEvent&) {}, hub::Throttle::latest(1000),
                                             hub::WatchlistDemand, channels);
        else if (!want && row.demand.active())
            row.demand.reset();
    }
}

void WatchlistPanel::reload() {
    auto lists = ctx_.user->watchlists();
    if (lists.isEmpty()) {
        list_id_ = ctx_.user->add_watchlist("Watchlist");
        // First run: seed the list.
        const QStringList seed = ctx_.demo ? QStringList{"DEMO1", "DEMO2", "DEMOETF"} : QStringList{"AAPL", "MSFT", "SPY", "QQQ"};
        for (const auto& s : seed) {
            store::WatchItem it;
            it.list_id = list_id_;
            it.symbol = s;
            if (auto in = ctx_.master->resolve(s)) it.instrument = in->id;
            else if (!ctx_.demo) {
                Instrument in;
                in.code = s;
                it.instrument = ctx_.master->ensure(in);
            } else continue;
            ctx_.user->add_watch_item(it);
        }
    } else {
        list_id_ = lists.front().id;
    }
    std::vector<std::unique_ptr<WatchlistModel::Row>> rows;
    for (const auto& it : ctx_.user->watch_items(list_id_)) {
        auto row = std::make_unique<WatchlistModel::Row>();
        row->item = it;
        if (auto in = ctx_.master->resolve(it.symbol)) row->in = *in;
        else continue;
        row->hold = ctx_.quotes->hold(row->in);  // released with the row
        rows.push_back(std::move(row));
    }
    {
        const QScopedValueRollback<bool> ours(sizing_, true);
        model_->reset_rows(std::move(rows));
    }
    for (auto& r : model_->rows()) subscribe_row(*r);
    fit_columns(false);  // then wider as the prices and status icons come in
    demand_timer_.start();
}

void WatchlistPanel::subscribe_row(WatchlistModel::Row& row) {
    const InstrumentId id = row.in.id;
    // Display only: latest value, at most 10 a second (the model coalesces repaints too).
    if (row.in.is_option())
        row.snap_sub = ctx_.hub->subscribe(hub::OptionTickTopic{id}, this, [this, id](const hub::OptionTick& t) { model_->apply_option_tick(id, t); },
                                           hub::Throttle::latest(100));
    else
        row.snap_sub = ctx_.hub->subscribe(hub::SnapshotTopic{id}, this, [this, id](const hub::QuoteSnapshot& s) { model_->apply_snapshot(id, s); },
                                           hub::Throttle::latest(100));
}

void WatchlistPanel::add_symbol(const Instrument& in) {
    for (const auto& r : model_->rows())
        if (r->in.id == in.id) return;
    store::WatchItem it;
    it.list_id = list_id_;
    it.symbol = in.symbol();
    it.instrument = in.id;
    it.id = ctx_.user->add_watch_item(it);
    if (it.id <= 0) {
        QMessageBox::warning(this, "Watchlist", "Could not add " + in.symbol() + " to the watchlist (see the log for the database error).");
        return;
    }
    auto row = std::make_unique<WatchlistModel::Row>();
    row->item = it;
    row->in = in;
    row->hold = ctx_.quotes->hold(in);
    subscribe_row(*row);
    model_->append(std::move(row));
    demand_timer_.start();
}

void WatchlistPanel::add_dialog() {
    SymbolSearchDialog d(ctx_, this);
    if (d.exec() != QDialog::Accepted || !d.selected()) return;
    auto in = *d.selected();
    if (!in.id) in.id = ctx_.master->ensure(in);
    add_symbol(in);
}

void WatchlistPanel::persist_order() {
    QVector<qint64> ids;
    for (const auto& r : model_->rows()) ids << r->item.id;
    ctx_.user->reorder_watch_items(list_id_, ids);
}

void WatchlistPanel::context_menu(const QPoint& p) {
    const int r = table_->rowAt(p.y());
    auto& rows = model_->rows();
    if (r < 0 || r >= int(rows.size())) return;
    QMenu m(this);
    auto* open = m.addAction("Open in active window");
    auto* open_new = m.addAction("Open in new window");
    QAction* trade = nullptr;
    if (trading_available(ctx_)) trade = m.addAction("Trade…");
    auto* rename = m.addAction("Display name…");
    auto* dec = m.addAction("Decimals…");
    auto* up = m.addAction("Move up");
    auto* down = m.addAction("Move down");
    m.addSeparator();
    auto* remove = m.addAction("Remove");
    auto* chosen = m.exec(table_->viewport()->mapToGlobal(p));
    if (!chosen) return;
    auto& row = *rows[r];
    if (chosen == open) Q_EMIT open_symbol(chart_target(row.in), false);
    else if (chosen == open_new) Q_EMIT open_symbol(chart_target(row.in), true);
    else if (trade && chosen == trade) {
        TicketRequest t;
        t.instrument = row.in;
        ctx_.open_ticket(t);
    } else if (chosen == rename) {
        bool ok = false;
        const QString n = QInputDialog::getText(this, "Display name", "Display name (empty = symbol)", QLineEdit::Normal, row.item.display_name, &ok);
        if (ok) {
            row.item.display_name = n;
            ctx_.user->update_watch_item(row.item);
            model_->mark_changed(r);
        }
    } else if (chosen == dec) {
        bool ok = false;
        const int d = QInputDialog::getInt(this, "Decimals", "Decimals (-1 = automatic)", row.item.decimals, -1, 10, 1, &ok);
        if (ok) {
            row.item.decimals = d;
            ctx_.user->update_watch_item(row.item);
            model_->mark_changed(r);
        }
    } else if (chosen == up || chosen == down) {
        const int to = chosen == up ? r - 1 : r + 1;
        if (to < 0 || to >= int(rows.size())) return;
        model_->swap(r, to);
        persist_order();
        demand_timer_.start();
    } else if (chosen == remove) {
        ctx_.user->remove_watch_item(row.item.id);
        model_->remove(r);  // destroying the row releases its quote hold
        demand_timer_.start();
    }
}

void WatchlistPanel::settings_dialog() {
    QDialog d(this);
    d.setWindowTitle("Watchlist settings");
    auto* f = new QFormLayout(&d);
    auto* cols = new QListWidget(&d);
    const QStringList all = {"Symbol", "Description", "Last", "Chg", "Chg %", "Bid", "Ask", "Currency", "Status", "Updated",
                             "Open", "High", "Low", "Volume", "Prev close", "IV", "Delta", "Source"};
    for (const auto& c : model_->columns()) {
        auto* it = new QListWidgetItem(c, cols);
        it->setCheckState(Qt::Checked);
    }
    for (const auto& c : all)
        if (!model_->columns().contains(c)) {
            auto* it = new QListWidgetItem(c, cols);
            it->setCheckState(Qt::Unchecked);
        }
    cols->setDragDropMode(QAbstractItemView::InternalMove);
    f->addRow("Columns (drag to reorder)", cols);
    auto* dec = new QSpinBox(&d);
    dec->setRange(-1, 10);
    dec->setValue(ctx_.user->setting("watchlist_decimals", -1).toInt());
    dec->setSpecialValueText("auto");
    f->addRow("Decimals", dec);
    auto* flash = new QCheckBox("Flash on change", &d);
    flash->setChecked(ctx_.user->setting("watchlist_flash", true).toBool());
    f->addRow(flash);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    f->addRow(bb);
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    if (d.exec() != QDialog::Accepted) return;
    QStringList chosen;
    for (int i = 0; i < cols->count(); ++i)
        if (cols->item(i)->checkState() == Qt::Checked) chosen << cols->item(i)->text();
    if (chosen.isEmpty()) chosen = {"Symbol", "Last"};
    ctx_.user->set_setting("watchlist_columns", chosen);
    ctx_.user->set_setting("watchlist_decimals", dec->value());
    ctx_.user->set_setting("watchlist_flash", flash->isChecked());
    model_->set_decimals(dec->value());
    model_->set_flash(flash->isChecked());
    show_columns(chosen);
    for (auto& r : model_->rows()) r->demand.reset();  // channels may have changed (Bid/Ask)
    update_demand();
}

QJsonObject WatchlistPanel::state() const {
    return QJsonObject{{"live", live_on_}, {"hidden", display_->isChecked()}, {"link", link_btn_->group()}};
}

void WatchlistPanel::restore(const QJsonObject& o) {
    if (o.isEmpty()) return;
    live_->setChecked(o["live"].toBool(true));
    display_->setChecked(o["hidden"].toBool(false));
    set_link_group(o["link"].toInt(0));  // workspaces saved before the button: No link
}

int WatchlistPanel::link_group() const { return link_btn_->group(); }

void WatchlistPanel::set_link_group(int g) {
    link_btn_->set_group(g);
    link_btn_->setToolTip(QString("Symbol-link group: %1. ").arg(link_name(link_btn_->group())) +
                          (link_btn_->group() == 0 ? "Clicked symbols go to the chart that last had focus."
                                                   : "Clicked symbols go to the charts in this colour."));
}


// ================================================================ trigger events
// ================================================================ live symbols
LiveSymbolsPanel::LiveSymbolsPanel(AppContext& ctx, QWidget* parent) : QWidget(parent), ctx_(ctx) {
    auto* clock = new QTimer(this);  // status icons follow markets opening and closing
    clock->setInterval(30000);
    connect(clock, &QTimer::timeout, this, &LiveSymbolsPanel::refresh_feeds);
    clock->start();
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(2, 2, 2, 2);
    summary_ = new QLabel(this);
    summary_->setWordWrap(true);
    v->addWidget(summary_);
    tree_ = new QTreeWidget(this);
    tree_->setColumnCount(4);
    tree_->setHeaderLabels({"Symbol", "Live", "Feed", "Used by"});
    tree_->setRootIsDecorated(false);
    remember_columns(tree_->header(), ctx_.user, "live_symbols_columns");
    tree_->setToolTip("Every symbol something wants live. Symbols beyond the provider's stream lines are refreshed by "
                      "snapshots. Switch one off to free its line: it then gets no live data anywhere.");
    v->addWidget(tree_);
    if (!ctx_.hub) return;
    muted_sub_ = ctx_.hub->subscribe(hub::LiveMutedTopic{}, this, [this](const QStringList& names) {
        muted_ = names;
        rebuild(rows_);
    });
    rows_sub_ = ctx_.hub->subscribe(hub::LiveSymbolsTopic{}, this, [this](const QVector<hub::LiveSymbol>& rows) { rebuild(rows); });
    rebuild({});
}

void LiveSymbolsPanel::set_muted(const QString& name, bool muted) {
    QStringList list = ctx_.hub ? ctx_.hub->last(hub::LiveMutedTopic{}).value_or(QStringList()) : muted_;
    if (muted == list.contains(name)) return;
    if (muted) list << name;
    else list.removeAll(name);
    list.sort();
    if (ctx_.hub) ctx_.hub->publish(hub::LiveMutedTopic{}, list);
}

QString LiveSymbolsPanel::feed_text(const hub::LiveSymbol& s) const {
    if (s.muted || muted_.contains(s.name)) return "Off (chosen)";
    if (s.state == "streaming") {
        const auto it = feeds_.find(s.instrument);
        if (it != feeds_.end() && it->state == "demo") return "Demo feed";
        if (it != feeds_.end() && it->state == "connecting") return "Connecting…";
        return "Stream";
    }
    if (s.state == "snapshot") return "Snapshots (no stream line free)";
    if (s.state == "not streaming") return "Not streaming (option chain row beyond the stream limit)";
    return s.state.isEmpty() ? QString("…") : s.state;
}

void LiveSymbolsPanel::rebuild(const QVector<hub::LiveSymbol>& rows) {
    rows_ = rows;
    // Feed state of each instrument row (watching it creates no demand).
    QSet<InstrumentId> ids;
    for (const auto& r : rows_)
        if (r.instrument) ids.insert(r.instrument);
    for (auto it = feed_subs_.begin(); it != feed_subs_.end();)
        if (!ids.contains(it->first)) {
            feeds_.remove(it->first);
            it = feed_subs_.erase(it);
        } else {
            ++it;
        }
    for (const InstrumentId id : ids)
        if (!feed_subs_.count(id))
            feed_subs_.emplace(id, ctx_.hub->subscribe(hub::FeedStatusTopic{id}, this, [this, id](const hub::FeedStatus& f) {
                feeds_[id] = f;
                refresh_feeds();
            }));
    tree_->clear();
    for (const auto& r : rows_) {
        const bool off = r.muted || muted_.contains(r.name);
        auto* it = new QTreeWidgetItem({r.name, QString(), feed_text(r),
                                        r.users.isEmpty() ? QString("(nothing now)") : r.users.join(", ")});
        it->setData(0, Qt::UserRole, r.name);
        it->setToolTip(3, r.users.join("\n"));
        tree_->addTopLevelItem(it);
        auto* b = tool(off ? "Off" : "Live", QString(), tree_, true);
        b->setChecked(!off);
        b->setToolTip(off ? r.name + " gets no live data anywhere. Click to switch it back on."
                          : "Switch " + r.name + " off everywhere: frees its stream line; windows keep their last prices");
        const QString name = r.name;
        connect(b, &QToolButton::toggled, this, [this, name](bool on) { set_muted(name, !on); });
        tree_->setItemWidget(it, 1, b);
    }
    for (int c = 0; c < 3; ++c) tree_->resizeColumnToContents(c);
    refresh_feeds();
}

void LiveSymbolsPanel::refresh_feeds() {
    int streamed = 0, polled = 0, chosen = 0;
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        auto* it = tree_->topLevelItem(i);
        const QString name = it->data(0, Qt::UserRole).toString();
        for (const auto& r : rows_)
            if (r.name == name) {
                const QString f = feed_text(r);
                it->setText(2, f);
                SymbolState st = SymbolState::Unknown;
                if (r.instrument)
                    if (const auto in = ctx_.master ? ctx_.master->by_id(r.instrument) : std::nullopt) st = symbol_state(ctx_, *in);
                if (st != SymbolState::Closed) {
                    if (r.state == "streaming") st = SymbolState::Live;
                    else if (r.state == "snapshot") st = SymbolState::Snapshot;
                }
                it->setIcon(0, symbol_state_icon(st));
                it->setToolTip(0, symbol_state_tip(st));
                if (r.muted || muted_.contains(r.name)) ++chosen;
                else if (r.state == "streaming") ++streamed;
                else ++polled;
                break;
            }
    }
    summary_->setText(rows_.isEmpty() ? QString("Nothing is live. Charts and the watchlist ask for live prices; they are listed here.")
                                      : QString("Streaming %1 · %2 by snapshot or not streaming · %3 switched off")
                                            .arg(streamed).arg(polled).arg(chosen));
}

TriggerEventsPanel::TriggerEventsPanel(AppContext* ctx, QWidget* parent) : QWidget(parent), ctx_(ctx) {
    auto* clock = new QTimer(this);  // status icons follow markets opening and closing
    clock->setInterval(30000);
    connect(clock, &QTimer::timeout, this, &TriggerEventsPanel::refresh_states);
    clock->start();
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(2, 2, 2, 2);
    tree_ = new QTreeWidget(this);
    tree_->setColumnCount(5);
    tree_->setHeaderLabels({"Time", "Symbol", "Window", "Layer", "Message"});
    tree_->setRootIsDecorated(false);
    remember_columns(tree_->header(), ctx ? ctx->user : nullptr, "trigger_event_columns");
    v->addWidget(tree_);
    connect(tree_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* it) {
        Q_EMIT activate(it->data(0, Qt::UserRole).toString(), it->data(1, Qt::UserRole).toLongLong());
    });
}

void TriggerEventsPanel::refresh_states() {
    if (!ctx_ || !ctx_->master) return;
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        auto* it = tree_->topLevelItem(i);
        const qint64 id = it->data(1, Qt::UserRole + 1).toLongLong();
        if (id <= 0) continue;
        if (const auto in = ctx_->master->by_id(id)) {
            const SymbolState st = symbol_state(*ctx_, *in);
            it->setIcon(1, symbol_state_icon(st));
            it->setToolTip(1, symbol_state_tip(st));
        }
    }
}

void TriggerEventsPanel::add(const TriggerEvent& e) {
    auto* it = new QTreeWidgetItem({QDateTime::fromMSecsSinceEpoch(e.time).toString("yyyy-MM-dd HH:mm"), e.symbol, e.window_title, e.layer, e.message});
    if (ctx_ && ctx_->master)
        if (const auto in = ctx_->master->resolve(e.symbol)) {
            it->setData(1, Qt::UserRole + 1, QVariant::fromValue<qint64>(in->id));
            const SymbolState st = symbol_state(*ctx_, *in);
            it->setIcon(1, symbol_state_icon(st));
            it->setToolTip(1, symbol_state_tip(st));
        }
    it->setData(0, Qt::UserRole, e.window_id);
    it->setData(1, Qt::UserRole, e.time);
    tree_->insertTopLevelItem(0, it);
    while (tree_->topLevelItemCount() > 500) delete tree_->takeTopLevelItem(tree_->topLevelItemCount() - 1);
}

}  // namespace swa::ui
