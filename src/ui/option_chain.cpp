// SPDX-License-Identifier: Apache-2.0
#include "ui/option_chain.hpp"

#include "base/format.hpp"

#include <QApplication>
#include <QComboBox>
#include <QDateTime>
#include <QEvent>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QPainter>
#include <QPen>
#include <QScrollArea>
#include <QScrollBar>
#include <QTableView>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <utility>

#include "market/market.hpp"
#include "options/options.hpp"
#include "store/setting_keys.hpp"
#include "store/stores.hpp"
#include "ui/column_chooser.hpp"
#include "ui/link_button.hpp"
#include "ui/order_ticket.hpp"
#include "ui/panels.hpp"
#include "ui/quick_trade.hpp"

namespace swa::ui {

namespace {
const QColor kItmCall(38, 166, 154, 34), kItmPut(239, 83, 80, 30);
const QColor kLine(255, 152, 0);
const QColor kMarked(41, 98, 255, 70);  // the contract loaded in Quick Trade

const hub::OptionField* field_of(const hub::OptionTick& t, ChainField f) {
    switch (f) {
    case ChainField::Bid: return &t.bid;
    case ChainField::Ask: return &t.ask;
    case ChainField::Last: return &t.last;
    case ChainField::Volume: return &t.volume;
    case ChainField::OpenInterest: return &t.open_interest;
    case ChainField::IV: return &t.iv;
    case ChainField::Delta: return &t.delta;
    case ChainField::Gamma: return &t.gamma;
    case ChainField::Theta: return &t.theta;
    case ChainField::Vega: return &t.vega;
    default: return nullptr;
    }
}

QString origin_name(hub::FieldOrigin o) {
    switch (o) {
    case hub::FieldOrigin::Stream: return "stream";
    case hub::FieldOrigin::Snapshot: return "snapshot";
    case hub::FieldOrigin::BrokerModel: return "broker model";
    case hub::FieldOrigin::LocalModel: return "model (local)";
    default: return {};
    }
}
}  // namespace

QString chain_field_name(ChainField f) {
    switch (f) {
    case ChainField::Bid: return "Bid";
    case ChainField::Ask: return "Ask";
    case ChainField::Last: return "Last";
    case ChainField::Volume: return "Volume";
    case ChainField::OpenInterest: return "OI";
    case ChainField::IV: return "IV";
    case ChainField::Delta: return "Delta";
    case ChainField::Gamma: return "Gamma";
    case ChainField::Theta: return "Theta";
    case ChainField::Vega: return "Vega";
    case ChainField::Change: return "Change";
    case ChainField::Mid: return "Mid";
    }
    return {};
}

QVector<ChainField> default_chain_fields() {
    return {ChainField::Bid, ChainField::Ask, ChainField::Last, ChainField::Volume, ChainField::OpenInterest, ChainField::IV, ChainField::Delta};
}

QVector<ChainField> all_chain_fields() {
    return {ChainField::Bid,  ChainField::Ask,   ChainField::Last,  ChainField::Volume, ChainField::OpenInterest, ChainField::IV,
            ChainField::Delta, ChainField::Gamma, ChainField::Theta, ChainField::Vega,   ChainField::Change,       ChainField::Mid};
}

// ================================================================ model
OptionChainModel::OptionChainModel(options::OptionChainService& svc, QObject* parent)
    : LiveTableModel(parent), svc_(svc), fields_(default_chain_fields()) {
    connect(&svc_, &options::OptionChainService::rows_changed, this, [this] {
        flush();
        beginResetModel();
        endResetModel();
    });
    connect(&svc_, &options::OptionChainService::row_updated, this, [this](int r) { mark_changed(r); });
    connect(&svc_, &options::OptionChainService::underlying_changed, this, [this] {
        // In-the-money shading and the price line follow the underlying.
        for (int r = 0; r < rowCount(); ++r) mark_changed(r);
    });
}

void OptionChainModel::set_marked(InstrumentId id) {
    if (id == marked_) return;
    marked_ = id;
    for (int r = 0; r < rowCount(); ++r) mark_changed(r);
}

int OptionChainModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : int(svc_.rows().size()); }
int OptionChainModel::columnCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : 2 * int(fields_.size()) + 1; }

void OptionChainModel::set_fields(const QVector<ChainField>& fields) {
    flush();
    beginResetModel();
    fields_ = fields;
    endResetModel();
}

ChainField OptionChainModel::field_at(int col) const {
    const int n = int(fields_.size());
    if (col < n) return fields_[n - 1 - col];  // calls mirrored: Bid next to the strike
    return fields_.value(col - n - 1, ChainField::Bid);
}

Instrument OptionChainModel::contract_at(int row, int col) const {
    if (row < 0 || row >= rowCount() || col == strike_column()) return {};
    const auto& r = svc_.rows()[row];
    return is_call_column(col) ? r.call : r.put;
}

double OptionChainModel::underlying_price() const { return svc_.underlying_last(); }

int OptionChainModel::price_row() const {
    const double p = svc_.underlying_last();
    const auto& rows = svc_.rows();
    if (!std::isfinite(p) || rows.size() < 2) return -1;
    for (int i = 0; i + 1 < rows.size(); ++i)
        if (rows[i].strike <= p && p < rows[i + 1].strike) return i;
    return -1;
}

QString OptionChainModel::cell_text(int row, int col) const {
    if (row < 0 || row >= rowCount() || col < 0 || col >= columnCount()) return {};
    const auto& r = svc_.rows()[row];
    if (col == strike_column()) return fmt::strike(r.strike);
    const bool call = is_call_column(col);
    if (!(call ? r.call : r.put).valid()) return {};
    const auto& t = call ? r.call_tick : r.put_tick;
    const ChainField f = field_at(col);
    auto px = [](double v) { return std::isfinite(v) ? fmt::price(v, 2) : QString(); };
    switch (f) {
    case ChainField::Mid:
        return t.bid.valid() && t.ask.valid() ? px((t.bid.value + t.ask.value) / 2) : QString();
    case ChainField::Change:
        return t.last.valid() && t.previous_close.valid()
                   ? fmt::number_signed(t.last.value - t.previous_close.value, 2)
                   : QString();
    default: break;
    }
    const auto* fld = field_of(t, f);
    if (!fld || !fld->valid()) return {};
    const double v = fld->value;
    switch (f) {
    case ChainField::Volume:
    case ChainField::OpenInterest: return fmt::number(v, 0);
    case ChainField::IV: return fmt::percent(v);
    case ChainField::Delta:
    case ChainField::Gamma:
    case ChainField::Theta:
    case ChainField::Vega: return fmt::number(v, f == ChainField::Gamma ? 4 : 3);
    default: return px(v);
    }
}

QVariant OptionChainModel::data(const QModelIndex& idx, int role) const {
    if (!idx.isValid() || idx.row() >= rowCount()) return {};
    const auto& r = svc_.rows()[idx.row()];
    const int col = idx.column();
    const bool strike = col == strike_column();
    const bool call = is_call_column(col);
    const double und = svc_.underlying_last();
    const bool itm = !strike && std::isfinite(und) && (call ? r.strike < und : r.strike > und);
    const bool streaming = call ? r.call_streaming : r.put_streaming;
    switch (role) {
    case Qt::DisplayRole: return cell_text(idx.row(), col);
    case Qt::TextAlignmentRole: return int((strike ? Qt::AlignHCenter : Qt::AlignRight) | Qt::AlignVCenter);
    case Qt::BackgroundRole:
        if (strike) return QApplication::palette().color(QPalette::AlternateBase);
        if (marked_ && (call ? r.call.id : r.put.id) == marked_) return kMarked;
        if (itm) return call ? kItmCall : kItmPut;
        return {};
    case Qt::ForegroundRole:
        // Rows beyond the stream capacity are not streaming: dimmed.
        if (!strike && !streaming) return QApplication::palette().color(QPalette::Disabled, QPalette::Text);
        if (!strike && field_at(col) == ChainField::Change) {
            const auto& t = call ? r.call_tick : r.put_tick;
            if (t.last.valid() && t.previous_close.valid()) return t.last.value >= t.previous_close.value ? QColor(38, 166, 154) : QColor(239, 83, 80);
        }
        return {};
    case Qt::FontRole:
        if (strike) {
            QFont f = QApplication::font();
            f.setBold(true);
            return f;
        }
        if (!streaming) {
            QFont f = QApplication::font();
            f.setItalic(true);  // a value that isn't being refreshed is marked stale
            return f;
        }
        return {};
    case Qt::ToolTipRole: {
        const Instrument in = contract_at(idx.row(), col);
        if (!in.valid()) return {};
        QString tip = in.display_name() + "\n" + in.symbol();
        if (!streaming) tip += "\nNot streaming: beyond the stream capacity; values are not refreshed";
        const auto& t = call ? r.call_tick : r.put_tick;
        if (const auto* f = field_of(t, field_at(col)); f && f->valid()) {
            tip += "\n" + chain_field_name(field_at(col)) + ": " + origin_name(f->origin);
            if (f->time) tip += ", " + QDateTime::fromMSecsSinceEpoch(f->time).toString("HH:mm:ss");
            if (f->origin == hub::FieldOrigin::LocalModel)
                tip += "\nBlack-Scholes from the mid and the underlying (approximate for American options)";
        }
        return tip;
    }
    default: return {};
    }
}

QVariant OptionChainModel::headerData(int section, Qt::Orientation o, int role) const {
    if (o != Qt::Horizontal) return {};
    if (section == strike_column()) {
        if (role == Qt::DisplayRole || role == kColumnNameRole) return QString("Strike");
        return {};
    }
    const bool call = is_call_column(section);
    if (role == Qt::DisplayRole) return chain_field_name(field_at(section));
    if (role == Qt::ToolTipRole || role == kColumnNameRole) return QString("%1 %2").arg(call ? "Call" : "Put", chain_field_name(field_at(section)));
    if (role == Qt::ForegroundRole) return call ? QColor(38, 166, 154) : QColor(239, 83, 80);
    return {};
}

// ================================================================ delegate
void ChainPriceDelegate::paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& idx) const {
    QStyledItemDelegate::paint(p, opt, idx);
    // The line sits on the boundary between price_row and the row below. Both rows draw their half of
    // the pill, since each row's background covers whatever the other drew there.
    const int pr = model_->price_row();
    if (pr < 0 || (idx.row() != pr && idx.row() != pr + 1)) return;
    const bool upper = idx.row() == pr;
    const int y = upper ? opt.rect.bottom() : opt.rect.top();
    p->save();
    p->setClipRect(opt.rect);
    if (upper) {  // the line once, on the upper row's bottom edge
        p->setPen(QPen(kLine, 1.5));
        p->drawLine(QPoint(opt.rect.left(), y), QPoint(opt.rect.right(), y));
    }
    if (idx.column() == model_->strike_column()) {
        const QString txt = fmt::price(model_->underlying_price(), 2);
        QFont f = opt.font;
        f.setBold(true);
        if (f.pointSizeF() > 0) f.setPointSizeF(f.pointSizeF() * 0.8);  // small, so the strikes above and below stay readable
        const QFontMetrics fm(f);
        const int w = fm.horizontalAdvance(txt) + 10, h = fm.height();
        QRect pill(0, 0, w, h);
        pill.moveCenter(QPoint(opt.rect.center().x(), y));
        p->setRenderHint(QPainter::Antialiasing, true);
        p->setBrush(kLine);
        p->setPen(Qt::NoPen);
        p->drawRoundedRect(pill, h / 2.0, h / 2.0);
        p->setFont(f);
        p->setPen(Qt::black);
        p->drawText(pill, Qt::AlignCenter, txt);
    }
    p->restore();
}

// ================================================================ panel
OptionChainPanel::OptionChainPanel(AppContext& ctx, QWidget* parent) : QWidget(parent), ctx_(ctx), svc_(ctx.chain) {
    setProperty("swaLiveUser", "Option chain");  // named in the Live symbols panel
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(2, 2, 2, 2);
    auto* bar = new QHBoxLayout();
    link_btn_ = new LinkButton(this);
    link_btn_->setToolTip("Symbol-link colour: the chain follows the symbol sent to the charts in this colour "
                          "(choosing a colour loads its symbol). The chain never sends symbols.");
    connect(link_btn_, &LinkButton::group_chosen, this, [this](int g) {
        set_link_group(g);
        Q_EMIT link_group_chosen(g);
        Q_EMIT state_changed();
    });
    symbol_ = new QLineEdit(this);
    symbol_->setPlaceholderText("Underlying");
    symbol_->setMaximumWidth(110);
    symbol_->setToolTip("The underlying stock (an OCC option symbol selects its underlying)");
    expiry_ = new QComboBox(this);
    expiry_->setToolTip("Expiry: M = monthly (third Friday), W = weekly; days to expiry");
    expiry_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    strikes_ = new QComboBox(this);
    strikes_->setToolTip("Strikes shown around the centre");
    class_ = new QComboBox(this);
    class_->setToolTip("Option class (root). The default is the root equal to the ticker with multiplier 100.");
    centre_ = new QToolButton(this);
    centre_->setText("Centre");
    centre_->setToolTip("Centre the strikes on the underlying's last price");
    centre_->setAutoRaise(true);
    columns_ = new QToolButton(this);
    columns_->setText("⚙");
    columns_->setToolTip("Choose columns");
    columns_->setAutoRaise(true);
    if (ctx_.orders) {
        trade_btn_ = new QToolButton(this);
        trade_btn_->setObjectName("chain_trade");
        trade_btn_->setText("Trade");
        trade_btn_->setCheckable(true);
        trade_btn_->setChecked(true);
        trade_btn_->setAutoRaise(true);
        trade_btn_->setToolTip("Show or hide Quick Trade: click a call or a put to load it there");
    }
    und_ = new QLabel(this);
    status_ = new QLabel(this);
    status_->setStyleSheet("color: gray");
    greeks_ = new QLabel(this);
    greeks_->setStyleSheet("color: gray");
    greeks_->setToolTip("Where IV and greeks come from: local = Black-Scholes in this app from the streamed mid and the "
                        "underlying (no dividends; approximate for American options); broker = the broker's model");
    bar->addWidget(link_btn_);
    bar->addWidget(symbol_);
    bar->addWidget(expiry_);
    bar->addWidget(strikes_);
    bar->addWidget(class_);
    bar->addWidget(centre_);
    bar->addWidget(und_);
    bar->addStretch(1);
    bar->addWidget(status_);
    bar->addWidget(greeks_);
    if (trade_btn_) bar->addWidget(trade_btn_);
    bar->addWidget(columns_);
    v->addLayout(bar);
    sides_ = new QLabel(this);
    sides_->setText("<span style='color:#26a69a'><b>CALLS</b></span> &nbsp;·&nbsp; <span style='color:#ef5350'><b>PUTS</b></span>");
    sides_->setAlignment(Qt::AlignHCenter);
    v->addWidget(sides_);
    table_ = new QTableView(this);
    auto* body = new QHBoxLayout();
    body->setSpacing(0);
    body->setContentsMargins(0, 0, 0, 0);
    body->addWidget(table_, 1);
    if (ctx_.orders) {
        // Quick Trade beside the table. A short dock scrolls the panel rather than squeezing its rows (Q4): the dock
        // manager lets a dock shrink below its content's minimum size.
        quick_scroll_ = new QScrollArea(this);
        quick_scroll_->setObjectName("quick-trade-scroll");
        quick_scroll_->setFrameShape(QFrame::NoFrame);
        quick_scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        quick_scroll_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        quick_scroll_->setWidgetResizable(true);
        quick_scroll_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
        quick_ = new QuickTradePanel(ctx_);
        quick_scroll_->setWidget(quick_);
        quick_->installEventFilter(this);
        quick_scroll_->verticalScrollBar()->installEventFilter(this);
        body->addWidget(quick_scroll_, 0);
        fit_quick_trade();
    }
    v->addLayout(body, 1);
    footer_ = new QLabel(this);
    footer_->setStyleSheet("color: gray");
    v->addWidget(footer_);
    if (!svc_) {
        status_->setText("No option chain service");
        return;
    }
    model_ = new OptionChainModel(*svc_, this);
    table_->setModel(model_);
    table_->setItemDelegate(new ChainPriceDelegate(model_, table_));
    table_->setSelectionBehavior(QAbstractItemView::SelectItems);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table_->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    table_->setContextMenuPolicy(Qt::CustomContextMenu);
    follow_font_row_height(table_);
    connect(table_, &QTableView::customContextMenuRequested, this, &OptionChainPanel::context_menu);
    // Quick Trade (decision 0017): a click loads the contract. There is no double-click entry (D1): the full ticket is on
    // the right-click menu.
    connect(table_, &QTableView::clicked, this, &OptionChainPanel::cell_clicked);
    table_->viewport()->installEventFilter(this);
    if (quick_) {
        connect(quick_, &QuickTradePanel::loaded_changed, this, [this](InstrumentId id) {
            model_->set_marked(quick_->isVisible() ? id : 0);
        });
        connect(trade_btn_, &QToolButton::toggled, this, [this](bool on) {
            set_quick_trade_open(on);
            Q_EMIT state_changed();
        });
        // TP / SL's switch and basis are saved with the window (QB3, T3); the levels are not.
        connect(quick_, &QuickTradePanel::tpsl_changed, this, &OptionChainPanel::state_changed);
    }
    set_quick_trade_open(quick_open_);
    connect(table_->selectionModel(), &QItemSelectionModel::currentChanged, this, &OptionChainPanel::update_footer);

    // Fields: remembered per machine; Last or Volume shown means the rows ask for trades too.
    QVector<ChainField> fields;
    for (const auto& n : store::get_setting(ctx_.user, store::keys::chain_fields))
        for (auto f : all_chain_fields())
            if (chain_field_name(f) == n) fields.push_back(f);
    apply_fields(fields.isEmpty() ? default_chain_fields() : fields);
    // Columns are movable and their order is remembered, also for a field that is taken out and put back. Their widths
    // aren't the user's: they stretch, so Strike stays in the middle.
    convert_header_state(table_, ctx_.user, store::keys::chain_columns.name, store::keys::chain_layout.name);
    ColumnChooser::Options columns;
    columns.hiding = false;  // the Columns button chooses the fields
    columns.columns_vary = true;
    cols_ = new ColumnChooser(table_, ctx_.user, store::keys::chain_layout.name, columns);
    connect(columns_, &QToolButton::clicked, this, &OptionChainPanel::columns_menu);

    const int saved = store::get_setting(ctx_.user, store::keys::chain_strikes);
    svc_->set_strike_count(saved);
    rebuild_strike_choices();
    connect(strikes_, &QComboBox::currentIndexChanged, this, [this] {
        if (updating_) return;
        const int n = strikes_->currentData().toInt();
        svc_->set_strike_count(n);
        if (ctx_.user) store::set_setting(*ctx_.user, store::keys::chain_strikes, n);  // the last choice is remembered
    });
    connect(expiry_, &QComboBox::currentIndexChanged, this, [this] {
        if (updating_) return;
        const QDate d = expiry_->currentData().toDate();
        if (d.isValid()) svc_->set_expiry(d);  // debounced in the service
    });
    connect(class_, &QComboBox::currentIndexChanged, this, [this] {
        if (updating_) return;
        svc_->set_root(class_->currentData().toString());
    });
    connect(centre_, &QToolButton::clicked, this, [this] { svc_->centre_now(); });
    connect(symbol_, &QLineEdit::returnPressed, this, [this] {
        if (auto in = ctx_.master->resolve(symbol_->text().trimmed())) {
            follow(*in);
            Q_EMIT state_changed();
        } else {
            status_->setText("Unknown symbol " + symbol_->text().trimmed());
        }
    });
    connect(svc_, &options::OptionChainService::spec_changed, this, [this] {
        rebuild_expiries();
        rebuild_classes();
        if (quick_) quick_->set_chain_expiry(svc_->expiry());
    });
    connect(svc_, &options::OptionChainService::rows_changed, this, [this] {
        rebuild_strike_choices();
        update_status();
        update_footer();
        if (quick_) quick_->set_chain_expiry(svc_->expiry());
        // Keep the centre strike in view, but not under the pointer: a row must not move between aiming and clicking.
        const int r = svc_->rows().isEmpty() ? -1 : int(svc_->rows().size()) / 2;
        if (r >= 0 && !table_->viewport()->underMouse())
            table_->scrollTo(model_->index(r, model_->strike_column()), QAbstractItemView::PositionAtCenter);
    });
    connect(svc_, &options::OptionChainService::status_changed, this, &OptionChainPanel::update_status);
    connect(svc_, &options::OptionChainService::row_updated, this, [this] { update_status(); });
    connect(svc_, &options::OptionChainService::underlying_changed, this, &OptionChainPanel::update_underlying);
    rebuild_expiries();
    rebuild_classes();
    update_underlying();
    update_status();
}

QString OptionChainPanel::symbol_text() const { return symbol_->text(); }

int OptionChainPanel::link_group() const { return link_btn_->group(); }
void OptionChainPanel::set_link_group(int g) { link_btn_->set_group(g); }

void OptionChainPanel::follow(const Instrument& in) {
    if (!svc_ || !in.valid()) return;
    const InstrumentId before = svc_->underlying().id;
    svc_->set_underlying(in);  // an option resolves to its underlying here
    // A new underlying clears Quick Trade (D2): a loaded contract must not sit beside another symbol's chain.
    if (quick_ && quick_->loaded() && svc_->underlying().id != before)
        quick_->clear(QString("The chain moved to %1, so %2 was cleared.").arg(svc_->underlying().symbol(), quick_->instrument().display_name()));
    // The price comes from QuoteService like every other price. The new hold is taken before the old one
    // is released, so an unchanged underlying never drops out of the store.
    quote_hold_ = ctx_.quotes && svc_->underlying().valid() ? ctx_.quotes->hold(svc_->underlying()) : history::QuoteWatch{};
    symbol_->setText(svc_->underlying().symbol());
}

QJsonObject OptionChainPanel::state() const {
    QJsonObject o;
    o["link"] = link_group();
    if (svc_ && svc_->underlying().valid()) o["symbol"] = svc_->underlying().symbol();
    if (quick_) {
        o["quick_trade"] = quick_open_;
        o["tpsl"] = quick_->tpsl_state();
    }
    return o;
}

void OptionChainPanel::restore(const QJsonObject& o) {
    set_link_group(o.value("link").toInt(0));
    if (o.contains("quick_trade")) set_quick_trade_open(o.value("quick_trade").toBool(true));
    if (quick_ && o.contains("tpsl")) quick_->restore_tpsl(o.value("tpsl").toObject());
    const QString sym = o.value("symbol").toString();
    if (!sym.isEmpty())
        if (auto in = ctx_.master->resolve(sym)) follow(*in);
}

void OptionChainPanel::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    update_activity();
}

void OptionChainPanel::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    if (svc_) svc_->hold_recentre(false);
    update_activity();  // hidden (another tab, closed, minimised): the chain releases its demand
}

bool OptionChainPanel::eventFilter(QObject* o, QEvent* e) {
    if (quick_scroll_ && (o == quick_ || o == quick_scroll_->verticalScrollBar()) &&
        (e->type() == QEvent::Resize || e->type() == QEvent::Show || e->type() == QEvent::Hide))
        fit_quick_trade();
    if (svc_ && table_ && o == table_->viewport()) {
        if (e->type() == QEvent::Enter) svc_->hold_recentre(true);
        else if (e->type() == QEvent::Leave) svc_->hold_recentre(false);
        else if (e->type() == QEvent::Resize) fit_columns();
    }
    return QWidget::eventFilter(o, e);
}

void OptionChainPanel::fit_quick_trade() {
    if (!quick_ || !quick_scroll_) return;
    auto* bar = quick_scroll_->verticalScrollBar();
    const int w = quick_->width() + (bar->isVisibleTo(quick_scroll_) ? bar->sizeHint().width() : 0);
    if (quick_scroll_->minimumWidth() != w || quick_scroll_->maximumWidth() != w) quick_scroll_->setFixedWidth(w);
}

// The columns stretch to fill a wide window, but never below the width of their usual text: a narrow window (Quick Trade
// open beside the chain, or a small screen) scrolls the table sideways instead of squeezing every column until it can't be
// read. The layout is symmetric about Strike, so the middle of the scroll range puts Strike in the middle.
void OptionChainPanel::fit_columns() {
    if (!table_ || !model_) return;
    auto* hh = table_->horizontalHeader();
    const QFontMetrics cells(table_->font()), heads(hh->font());
    const int w = std::max({heads.horizontalAdvance("Volume"), cells.horizontalAdvance("-0.000"), cells.horizontalAdvance("00,000"),
                            cells.horizontalAdvance("100.0%")}) +
                  16;
    if (hh->minimumSectionSize() != w) hh->setMinimumSectionSize(w);
    if (auto* bar = table_->horizontalScrollBar(); bar->maximum() > 0) bar->setValue(bar->maximum() / 2);
}

void OptionChainPanel::set_quick_trade_open(bool open) {
    quick_open_ = open;
    if (!quick_) return;
    const bool available = trading_available(ctx_) && svc_;
    if (trade_btn_) {
        const QSignalBlocker block(trade_btn_);
        trade_btn_->setChecked(open);
        trade_btn_->setVisible(available);
    }
    quick_->setVisible(open && available);
    quick_scroll_->setVisible(open && available);
    // The tint says "this row is in the panel": only while the panel is on show. The contract stays loaded behind it.
    model_->set_marked(quick_->isVisible() && quick_->loaded() ? quick_->instrument().id : 0);
}

void OptionChainPanel::cell_clicked(const QModelIndex& idx) {
    if (!quick_ || !quick_->isVisible() || !trading_available(ctx_) || !idx.isValid() || idx.column() == model_->strike_column() ||
        idx.row() >= int(svc_->rows().size()))
        return;  // the Strike column loads nothing
    const Instrument in = model_->contract_at(idx.row(), idx.column());
    if (!in.valid()) return;
    const auto f = model_->field_at(idx.column());
    quick_->load(in, f == ChainField::Bid ? Follow::Bid : f == ChainField::Ask ? Follow::Ask : Follow::Mid);
}

void OptionChainPanel::update_activity() {
    if (svc_) svc_->set_active(isVisible());
    update_status();
}

void OptionChainPanel::apply_fields(const QVector<ChainField>& fields) {
    model_->set_fields(fields);
    std::uint8_t ch = hub::QuotesChannel;
    if (fields.contains(ChainField::Last) || fields.contains(ChainField::Volume) || fields.contains(ChainField::Change))
        ch |= hub::TradesChannel;
    svc_->set_row_channels(ch);
}

void OptionChainPanel::columns_menu() {
    QMenu m(this);
    const auto cur = model_->fields();
    for (auto f : all_chain_fields()) {
        auto* a = m.addAction(chain_field_name(f));
        a->setCheckable(true);
        a->setChecked(cur.contains(f));
        a->setData(int(f));
    }
    m.addSeparator();
    auto* defaults = m.addAction("Default columns");
    auto* chosen = m.exec(columns_->mapToGlobal(QPoint(0, columns_->height())));
    if (!chosen) return;
    QVector<ChainField> next;
    if (chosen == defaults) {
        next = default_chain_fields();
    } else {
        const auto f = ChainField(chosen->data().toInt());
        for (auto x : all_chain_fields())
            if ((x == f) ? chosen->isChecked() : cur.contains(x)) next.push_back(x);
        if (next.isEmpty()) return;
    }
    apply_fields(next);
    QStringList names;
    for (auto x : next) names << chain_field_name(x);
    if (ctx_.user) store::set_setting(*ctx_.user, store::keys::chain_fields, names);
}

void OptionChainPanel::rebuild_expiries() {
    updating_ = true;
    expiry_->clear();
    const QDate today = svc_->today();
    for (const auto& d : svc_->expiries()) expiry_->addItem(options::expiry_label(d, today), d);
    const int i = expiry_->findData(svc_->expiry());
    if (i >= 0) expiry_->setCurrentIndex(i);
    expiry_->setEnabled(expiry_->count() > 0);
    updating_ = false;
}

void OptionChainPanel::rebuild_classes() {
    updating_ = true;
    class_->clear();
    for (const auto& r : svc_->spec().roots)
        class_->addItem(QString("%1 ×%2%3").arg(r.root).arg(r.multiplier).arg(r.standard ? "" : " (adjusted)"), r.root);
    const int i = class_->findData(svc_->root());
    if (i >= 0) class_->setCurrentIndex(i);
    class_->setVisible(class_->count() > 1);  // only when there is a choice
    updating_ = false;
}

void OptionChainPanel::rebuild_strike_choices() {
    updating_ = true;
    strikes_->clear();
    const int cap = ctx_.option_capacity ? ctx_.option_capacity() : -1;
    const int all = int(svc_->strikes().size());
    for (int n : kStrikeChoices) {
        const int rows = 2 * (n > 0 ? n : all);
        const bool over = cap >= 0 && rows > cap;
        QString label = n > 0 ? QString::number(n) : QString("All");
        if (over) label += "  ⚠";
        strikes_->addItem(label, n);
        if (over)
            strikes_->setItemData(strikes_->count() - 1, QString("%1 contracts: more than the %2 that can stream; the rest show as not streaming")
                                                            .arg(rows).arg(cap), Qt::ToolTipRole);
    }
    const int i = strikes_->findData(svc_->strike_count());
    strikes_->setCurrentIndex(i >= 0 ? i : 1);
    updating_ = false;
}

void OptionChainPanel::update_underlying() {
    const auto& u = svc_->underlying();
    if (!u.valid()) {
        und_->clear();
        return;
    }
    const double last = svc_->underlying_last(), prev = svc_->underlying_previous_close();
    QString txt = QString("<b>%1</b> %2").arg(u.symbol(), fmt::price(last, 2));
    if (std::isfinite(last) && std::isfinite(prev) && prev != 0) {
        const double chg = last - prev;
        txt += QString(" <span style='color:%1'>%2 (%3%)</span>")
                   .arg(chg >= 0 ? "#26a69a" : "#ef5350", fmt::number_signed(chg, 2), fmt::number_signed(100 * chg / prev, 2));
    }
    und_->setText(txt);
    if (symbol_->text() != u.symbol() && !symbol_->hasFocus()) symbol_->setText(u.symbol());
}

void OptionChainPanel::update_status() {
    if (!svc_) return;
    if (!svc_->status().isEmpty()) {
        status_->setText(svc_->status());
    } else if (svc_->rows().isEmpty()) {
        status_->setText(svc_->underlying().valid() ? QString() : QString("Choose an underlying"));
    } else {
        status_->setText(QString("streaming %1 · not streaming %2").arg(svc_->streaming()).arg(svc_->not_streaming()));
    }
    const QString g = svc_->greeks_source();
    greeks_->setText(g.isEmpty() ? QString() : "IV/greeks: " + g);
}

void OptionChainPanel::update_footer() {
    const auto idx = table_->currentIndex();
    const Instrument in = idx.isValid() ? model_->contract_at(idx.row(), idx.column()) : Instrument{};
    if (!in.valid()) {
        footer_->clear();
        return;
    }
    footer_->setText(QString("%1 · ×%2").arg(in.display_name(), fmt::quantity(in.multiplier)));
}

void OptionChainPanel::context_menu(const QPoint& p) {
    const auto idx = table_->indexAt(p);
    if (!idx.isValid() || idx.row() >= int(svc_->rows().size())) return;
    const auto& r = svc_->rows()[idx.row()];
    QMenu m(this);
    QVector<Instrument> targets;
    if (idx.column() == model_->strike_column()) {
        if (r.call.valid()) targets << r.call;
        if (r.put.valid()) targets << r.put;
    } else if (auto in = model_->contract_at(idx.row(), idx.column()); in.valid()) {
        targets << in;
    }
    if (trading_available(ctx_)) {
        for (const auto& in : targets)
            for (const auto side : {TicketRequest::Side::Buy, TicketRequest::Side::Sell}) {
                auto* a = m.addAction(QString(side == TicketRequest::Side::Buy ? "Buy %1…" : "Sell %1…").arg(in.display_name()));
                connect(a, &QAction::triggered, this, [this, in, side] {
                    TicketRequest t;
                    t.instrument = in;
                    t.side = side;
                    ctx_.open_ticket(t);
                });
            }
        if (!targets.isEmpty()) m.addSeparator();
    }
    for (const auto& in : targets) {
        auto* a = m.addAction("Add " + in.display_name() + " to watchlist");
        connect(a, &QAction::triggered, this, [this, in] { Q_EMIT add_to_watchlist(in); });
    }
    if (m.isEmpty()) return;
    m.exec(table_->viewport()->mapToGlobal(p));
}

}  // namespace swa::ui
