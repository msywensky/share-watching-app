// SPDX-License-Identifier: Apache-2.0
#include "ui/chart_bracket.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include <trading/runtime/runner.hpp>
#include <trading/trading.hpp>

#include "base/base.hpp"
#include "market/registry.hpp"
#include "store/stores.hpp"
#include "ui/app_context.hpp"
#include "ui/order_form.hpp"
#include "ui/order_ticket.hpp"

// The chart's ATR goes through the framework's ta::atr, as an indicator's would: a one-plot study run in process.
namespace swa_bracket_detail {
struct AtrLength {
    static inline std::int64_t length = 14;
};
class AtrProbe final : public trading::IStudy {
public:
    trading::Result<void> define(trading::StudyBuilder& b) override {
        TRADING_TRY_ASSIGN(s, b.ta().atr(AtrLength::length));
        TRADING_TRY(b.chart().plot("atr", s, trading::PlotStyle::Line, trading::colors::blue));
        return {};
    }
    trading::Result<void> on_bar(trading::BarContext&) override { return {}; }
};
}  // namespace swa_bracket_detail
TRADING_REGISTER_STUDY(swa_bracket_detail::AtrProbe, "swa.bracket.atr", 1)

namespace swa::ui {

using market::OrderType;
using market::Side;

namespace {

Millis wall_now() { return QDateTime::currentMSecsSinceEpoch(); }
constexpr Millis kConfirmMs = 30000;  // OrderService's confirmation lifetime

double fallback_increment(double v) { return std::abs(v) < 1 ? 0.0001 : 0.01; }

int decimals_for(double v) { return std::abs(v) < 1 ? 4 : 2; }

QString money_signed(double v, const QString& currency) {
    const QString n = QLocale(QLocale::English).toString(std::abs(v), 'f', 2);
    const QString unit = currency.isEmpty() || currency == "USD" ? QString("$") : currency + " ";
    return (v < 0 ? QString::fromUtf8("−") : QString("+")) + unit + n;
}

QString money_plain(double v, const QString& currency) {
    const QString unit = currency.isEmpty() || currency == "USD" ? QString("$") : currency + " ";
    return unit + QLocale(QLocale::English).toString(std::abs(v), 'f', 2);
}

QString r_text(double r) { return QString::number(r, 'f', 1).replace('-', QString::fromUtf8("−")) + "R"; }

}  // namespace

BracketDefaults BracketDefaults::load(store::UserStore* u) {
    BracketDefaults d;
    if (!u) return d;
    bool ok = false;
    const double s = u->setting(kBracketStopAtrKey, d.stop_atr).toDouble(&ok);
    if (ok && std::isfinite(s) && s >= 0.1 && s <= 20) d.stop_atr = s;
    const double t = u->setting(kBracketTargetAtrKey, d.target_atr).toDouble(&ok);
    if (ok && std::isfinite(t) && t >= 0.1 && t <= 50) d.target_atr = t;
    const int k = u->setting(kBracketStopLimitTicksKey, d.stop_limit_ticks).toInt(&ok);
    if (ok && k >= 0 && k <= 100) d.stop_limit_ticks = k;
    return d;
}

std::optional<double> chart_atr(const QVector<BarRec>& bars, int length, const QString& tzdata_dir) {
    // The newest real bars only: a few hundred are plenty for a 14-bar Wilder average to settle.
    std::vector<trading::data::Bar> in;
    const int first = std::max(0, int(bars.size()) - 400);
    for (int i = first; i < bars.size(); ++i) {
        const BarRec& b = bars[i];
        if (is_placeholder(b) || !std::isfinite(b.h) || !std::isfinite(b.l) || !std::isfinite(b.c)) continue;
        trading::data::Bar x;
        x.time_open = b.t;
        x.time_close = b.t_end > b.t ? b.t_end : b.t + 60000;
        x.open = b.o;
        x.high = b.h;
        x.low = b.l;
        x.close = b.c;
        in.push_back(x);
    }
    if (length < 1 || int(in.size()) < length + 1) return std::nullopt;
    for (std::size_t i = 1; i < in.size(); ++i)  // strictly increasing times, as the runtime needs
        if (in[i].time_open <= in[i - 1].time_open) return std::nullopt;
    using namespace trading;
    swa_bracket_detail::AtrLength::length = length;
    runtime::StudyRunner runner([] { return std::unique_ptr<IStudy>(new swa_bracket_detail::AtrProbe()); },
                                std::string(StudyDescriptorOf<swa_bracket_detail::AtrProbe>::id),
                                StudyDescriptorOf<swa_bracket_detail::AtrProbe>::version);
    Json cfg;
    cfg["inputs"] = Json::object();
    data::DataContext ctx;
    ctx.provider_id = "chart";
    ctx.symbol = "ATR";
    ctx.timeframe = Timeframe::parse("1m").value();
    cfg["context"] = ctx.to_json();
    cfg["symbol_info"] = data::SymbolInfo{}.to_json();
    cfg["engine"] = {{"tzdata_path", tzdata_dir.toStdString()}};
    if (!runner.configure(cfg)) return std::nullopt;
    trading::chart::VectorSink sink;
    for (std::size_t i = 0; i < in.size(); ++i) {
        runtime::InputEvent ev;
        ev.type = runtime::InputEventType::BarClose;
        ev.bar = in[i];
        ev.timestamp = in[i].time_open;
        if (i + 1 == in.size()) ev.flags = runtime::kEventLastHistoryBar | runtime::kEventLastDatasetBar;
        if (!runner.on_event(ev, sink)) return std::nullopt;
    }
    trading::chart::OutputModel m;
    for (const auto& e : sink.events) m.apply(e);
    const auto it = m.plots.find(1);
    if (it == m.plots.end() || it->second.values.empty()) return std::nullopt;
    const double v = it->second.values.back();
    if (!std::isfinite(v) || v <= 0) return std::nullopt;
    return v;
}

double bracket_market(const std::optional<market::MarketQuote>& q, Side side, double fallback) {
    if (q) {
        const double exec = side == Side::Buy ? q->ask : q->bid;
        if (market::valid_price(exec)) return exec;
        if (market::valid_price(q->last)) return q->last;
    }
    return fallback;
}

bool entry_marketable(const BracketPlan& p, double market) {
    if (p.entry_type == OrderType::Market) return true;
    if (p.entry_type != OrderType::Limit || !std::isfinite(market) || !std::isfinite(p.entry)) return false;
    return p.side == Side::Buy ? p.entry >= market - 1e-9 : p.entry <= market + 1e-9;
}

OrderType bracket_entry_type(Side side, double price, double market) {
    if (!std::isfinite(price) || !std::isfinite(market)) return OrderType::Limit;
    const bool above = price > market + 1e-9;
    const bool below = price < market - 1e-9;
    if (side == Side::Buy) return above ? OrderType::Stop : OrderType::Limit;
    return below ? OrderType::Stop : OrderType::Limit;
}

double snap_price(double v, const market::TickLadder& ladder) {
    if (!std::isfinite(v)) return v;
    double inc = ladder.tiers.isEmpty() ? 0 : ladder.increment_at(v);
    if (!(inc > 0)) inc = fallback_increment(v);
    const double snapped = std::round(v / inc) * inc;
    // Tiers start on a multiple of their increment for stocks; a ladder that doesn't is walked from below.
    if (!ladder.tiers.isEmpty() && !ladder.on_ladder(snapped)) {
        const double down = ladder.step(snapped, -1), up = ladder.step(down, 1);
        return std::abs(up - v) < std::abs(v - down) ? up : down;
    }
    const int dec = std::max(2, int(std::ceil(-std::log10(inc) - 1e-9)));
    return std::round(snapped * std::pow(10.0, dec)) / std::pow(10.0, dec);
}

double BracketPlan::risk() const {
    const double e = entry_level();
    return side == Side::Buy ? e - stop : stop - e;
}

double BracketPlan::reward() const {
    const double e = entry_level();
    return side == Side::Buy ? target - e : e - target;
}

double stop_limit_price(Side exit_side, double stop, int ticks, const market::TickLadder& ladder) {
    if (!std::isfinite(stop)) return kNaN;
    const int n = exit_side == Side::Sell ? -ticks : ticks;
    if (!ladder.tiers.isEmpty()) return ladder.step(stop, n);
    return snap_price(stop + n * fallback_increment(stop), ladder);
}

void place_exits(BracketPlan& p, std::optional<double> atr, const BracketDefaults& d, const market::TickLadder& ladder) {
    const double e = p.entry_level();
    if (!std::isfinite(e)) return;
    const double unit = atr && *atr > 0 ? *atr : e * 0.01;
    const double dir = p.side == Side::Buy ? 1.0 : -1.0;
    p.target = snap_price(e + dir * d.target_atr * unit, ladder);
    p.stop = snap_price(e - dir * d.stop_atr * unit, ladder);
    // At least one tick from the entry on each side (a tiny ATR on a quiet chart).
    const double inc = ladder.tiers.isEmpty() ? fallback_increment(e) : ladder.increment_at(e);
    if (dir * (p.target - e) < inc - 1e-9) p.target = snap_price(e + dir * inc, ladder);
    if (dir * (e - p.stop) < inc - 1e-9) p.stop = snap_price(e - dir * inc, ladder);
    // Never at or below zero (a cheap stock with a wide range): one tick above it.
    if (p.stop <= 0) p.stop = snap_price(inc, ladder);
    if (p.target <= 0) p.target = snap_price(inc, ladder);
    p.stop_limit = stop_limit_price(p.side == Side::Buy ? Side::Sell : Side::Buy, p.stop, d.stop_limit_ticks, ladder);
}

orders::BracketDraft bracket_draft(const BracketPlan& p, const QString& broker, const QString& account, const Instrument& in,
                                   const std::optional<market::BrokerContract>& contract) {
    orders::BracketDraft d;
    auto& r = d.entry;
    r.broker = broker;
    r.account = account;
    r.instrument = in;
    if (contract) r.contract = *contract;
    r.side = p.side;
    r.quantity = p.quantity;
    r.type = p.entry_type;
    r.tif = market::Tif::Day;
    r.limit_price = p.entry_type == OrderType::Limit ? p.entry : kNaN;
    r.stop_price = p.entry_type == OrderType::Stop ? p.entry : kNaN;
    d.target_price = p.target;
    d.stop_type = p.stop_type;
    d.stop_price = p.stop;
    d.stop_limit_price = p.stop_type == OrderType::StopLimit ? p.stop_limit : kNaN;
    return d;
}

QVector<chart::OrderLine> bracket_draft_lines(const BracketPlan& p, int decimals, const QString& currency) {
    QVector<chart::OrderLine> out;
    const double e = p.entry_level();
    if (!std::isfinite(e)) return out;
    const bool buy = p.side == Side::Buy;
    const QString qty = QString::number(p.quantity, 'f', std::abs(p.quantity - std::round(p.quantity)) < 1e-9 ? 0 : 2);
    auto price = [&](double v) { return QString::number(v, 'f', decimals); };
    const double risk = p.risk();
    chart::OrderLine entry;
    entry.order_ref = kDraftEntryRef;
    entry.role = chart::OrderLineRole::Entry;
    entry.price = e;
    entry.buy = buy;
    entry.colour = buy ? chart::TradeColourRole::Buy : chart::TradeColourRole::Sell;
    entry.draft = entry.grip = true;
    entry.text = QString("ENTRY %1 %2 %3").arg(buy ? "BUY" : "SELL", market::order_type_code(p.entry_type), qty);
    entry.text += p.entry_type == OrderType::Market ? QString::fromUtf8(" ≈ ") + price(e) : " " + price(e);
    entry.state = "DRAFT";
    out << entry;
    auto exit = [&](const char* ref, chart::OrderLineRole role, double level, OrderType type, const QString& head) {
        chart::OrderLine l;
        l.order_ref = ref;
        l.role = role;
        l.price = level;
        l.buy = !buy;
        l.colour = role == chart::OrderLineRole::TakeProfit ? chart::TradeColourRole::Win : chart::TradeColourRole::Loss;
        l.draft = l.grip = true;
        QString at = price(level);
        if (type == OrderType::StopLimit && std::isfinite(p.stop_limit)) at += " / " + price(p.stop_limit);
        l.text = QString("%1 %2 %3 %4 %5").arg(head, buy ? "SELL" : "BUY", market::order_type_code(type), qty, at);
        const double per = (level - e) * (buy ? 1.0 : -1.0);
        if (std::isfinite(per)) {
            l.pnl = money_signed(per * p.quantity, currency);
            if (std::isfinite(risk) && risk > 1e-9) l.pnl += QString::fromUtf8(" · ") + r_text(per / risk);
        }
        l.state = "DRAFT";
        out << l;
    };
    if (std::isfinite(p.target)) exit(kDraftTargetRef, chart::OrderLineRole::TakeProfit, p.target, OrderType::Limit, "TP");
    if (std::isfinite(p.stop)) exit(kDraftStopRef, chart::OrderLineRole::StopLoss, p.stop, p.stop_type, "SL");
    return out;
}

// ================================================================ the draft ticket
BracketTicket::BracketTicket(AppContext& ctx, const QString& broker, const QString& account, const Instrument& in, QWidget* parent)
    : QFrame(parent), ctx_(ctx), svc_(ctx.orders), core_(new OrderFormCore(ctx, this)), broker_(broker), account_(account), in_(in) {
    setObjectName("bracket_ticket");
    setFrameShape(QFrame::StyledPanel);
    setAutoFillBackground(true);
    core_->set_instrument(in_);
    build_ui();
    connect(core_, &OrderFormCore::contract_resolved, this, [this] {
        if (sending()) return;  // the plan stays as confirmed; snapped once the dialog has gone
        snap_all();
        load_boxes();
        revalidate();
        Q_EMIT changed();
    });
    connect(core_, &OrderFormCore::contract_status_changed, this, &BracketTicket::revalidate);
    connect(core_, &OrderFormCore::quote_changed, this, &BracketTicket::quote_moved);
    if (svc_) {
        connect(svc_, &orders::OrderService::accounts_changed, this, &BracketTicket::revalidate);
        connect(svc_, &orders::OrderService::positions_changed, this, &BracketTicket::revalidate);
    }
    core_->watch_quote();
    core_->resolve_contract(broker_);
}

BracketTicket::~BracketTicket() {
    if (dialog_) abandon("The bracket was closed while its confirmation was open. Nothing was transmitted.");
}

void BracketTicket::build_ui() {
    const auto tones = order_tones(palette());
    const QColor win = palette().color(QPalette::Window), text = palette().color(QPalette::WindowText);
    const QColor muted = mix_colour(win, text, 0.62);
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(10, 8, 10, 8);
    v->setSpacing(6);
    const auto paper = svc_ ? svc_->paper_of(broker_, account_) : market::PaperFlag::Unknown;
    const bool live = paper == market::PaperFlag::Live;
    QString broker_name = broker_;
    if (ctx_.brokers)
        if (const auto* e = ctx_.brokers->entry(broker_)) broker_name = e->name;
    account_label_ = new QLabel(QString("<b>Bracket · %1</b> &nbsp;<span style='background:%2;color:white;padding:1px 5px;'>&nbsp;%3&nbsp;</span> %4 %5")
                                    .arg(in_.symbol().toHtmlEscaped(), live ? kLiveColour : kPaperColour, live ? "LIVE" : paper == market::PaperFlag::Paper ? "PAPER" : "?",
                                         broker_name.toHtmlEscaped(), base::mask_account(account_)),
                                this);
    account_label_->setObjectName("bracket_account");
    account_label_->setTextFormat(Qt::RichText);
    v->addWidget(account_label_);
    auto* sides = new QHBoxLayout();
    buy_ = new QPushButton("Buy", this);
    sell_ = new QPushButton("Sell", this);
    for (auto* b : {buy_, sell_}) {
        b->setCheckable(true);
        b->setAutoExclusive(true);
        b->setFocusPolicy(Qt::NoFocus);
        sides->addWidget(b);
    }
    buy_->setObjectName("bracket_buy");
    sell_->setObjectName("bracket_sell");
    buy_->setStyleSheet(QString("QPushButton:checked { background: %1; color: white; font-weight: bold; }").arg(tones.buy.name()));
    sell_->setStyleSheet(QString("QPushButton:checked { background: %1; color: white; font-weight: bold; }").arg(tones.sell.name()));
    v->addLayout(sides);
    auto* g = new QGridLayout();
    g->setHorizontalSpacing(8);
    g->setVerticalSpacing(4);
    auto key = [&](const QString& t) {
        auto* l = new QLabel(t, this);
        l->setStyleSheet(QString("color: %1;").arg(muted.name()));
        return l;
    };
    auto price_box = [&](const char* name) {
        auto* b = new QDoubleSpinBox(this);
        b->setObjectName(name);
        b->setRange(0, 1e7);
        b->setDecimals(2);
        b->setSingleStep(0.01);
        b->setKeyboardTracking(false);
        b->setFocusPolicy(Qt::ClickFocus);
        return b;
    };
    int row = 0;
    qty_ = new QSpinBox(this);
    qty_->setObjectName("bracket_quantity");
    qty_->setRange(0, 1000000);
    qty_->setSuffix(" shares");
    qty_->setKeyboardTracking(false);
    g->addWidget(key("Quantity"), row, 0);
    g->addWidget(qty_, row++, 1, 1, 2);
    entry_type_ = new QComboBox(this);
    entry_type_->setObjectName("bracket_entry_type");
    entry_type_->addItem("Limit", int(OrderType::Limit));
    entry_type_->addItem("Stop", int(OrderType::Stop));
    entry_type_->addItem("Market", int(OrderType::Market));
    // A type the broker doesn't take for a bracket's entry (Alpaca: no stop) is greyed.
    if (const auto* r = svc_ ? svc_->router(broker_) : nullptr)
        if (const auto& allowed = r->capabilities().bracket_entry_types; !allowed.isEmpty())
            if (auto* model = qobject_cast<QStandardItemModel*>(entry_type_->model()))
                for (int k = 0; k < entry_type_->count(); ++k)
                    if (!allowed.contains(OrderType(entry_type_->itemData(k).toInt()))) model->item(k)->setEnabled(false);
    entry_ = price_box("bracket_entry");
    g->addWidget(key("Entry"), row, 0);
    g->addWidget(entry_type_, row, 1);
    g->addWidget(entry_, row++, 2);
    target_ = price_box("bracket_target");
    target_delta_ = new QLabel(this);
    g->addWidget(key("Take profit"), row, 0);
    g->addWidget(target_, row, 2);
    g->addWidget(target_delta_, row++, 3);
    stop_type_ = new QComboBox(this);
    stop_type_->setObjectName("bracket_stop_type");
    stop_type_->addItem("Stop", int(OrderType::Stop));
    stop_type_->addItem("Stop limit", int(OrderType::StopLimit));
    stop_ = price_box("bracket_stop");
    stop_delta_ = new QLabel(this);
    g->addWidget(key("Stop loss"), row, 0);
    g->addWidget(stop_type_, row, 1);
    g->addWidget(stop_, row, 2);
    g->addWidget(stop_delta_, row++, 3);
    stop_limit_ = price_box("bracket_stop_limit");
    stop_limit_label_ = key("Stop's limit");
    g->addWidget(stop_limit_label_, row, 0);
    g->addWidget(stop_limit_, row++, 2);
    g->addWidget(key("Time in force"), row, 0);
    g->addWidget(new QLabel("Day", this), row++, 1, 1, 2);
    v->addLayout(g);
    risk_ = new QLabel(this);
    risk_->setObjectName("bracket_summary");
    v->addWidget(risk_);
    acks_layout_ = new QVBoxLayout();
    v->addLayout(acks_layout_);
    status_ = new QLabel(this);
    status_->setObjectName("bracket_status");
    status_->setWordWrap(true);
    status_->setMaximumWidth(320);
    v->addWidget(status_);
    auto* hint = new QLabel("Drag a line or its tag to move a price. Esc discards the draft.", this);
    hint->setStyleSheet(QString("color: %1;").arg(muted.name()));
    hint->setWordWrap(true);
    hint->setMaximumWidth(320);
    v->addWidget(hint);
    auto* buttons = new QHBoxLayout();
    discard_ = new QPushButton("Discard", this);
    discard_->setObjectName("bracket_discard");
    review_ = new QPushButton(QString::fromUtf8("Review 3 orders…"), this);
    review_->setObjectName("bracket_review");
    review_->setAutoDefault(false);
    buttons->addWidget(discard_);
    buttons->addStretch(1);
    buttons->addWidget(review_);
    v->addLayout(buttons);

    connect(buy_, &QPushButton::toggled, this, [this](bool on) {
        if (!loading_ && !sending() && on) flip_side(Side::Buy);
    });
    connect(sell_, &QPushButton::toggled, this, [this](bool on) {
        if (!loading_ && !sending() && on) flip_side(Side::Sell);
    });
    connect(qty_, &QSpinBox::valueChanged, this, [this] {
        if (loading_ || sending()) return;
        read_boxes();
        revalidate();
        Q_EMIT changed();
    });
    connect(entry_type_, &QComboBox::currentIndexChanged, this, [this] {
        if (loading_ || sending()) return;
        const double before = plan_.entry_level();
        plan_.entry_type = OrderType(entry_type_->currentData().toInt());
        type_chosen_ = true;  // chosen by hand: a new price no longer changes it
        // Market: at the market now; from Market back to a price: the market as the price, the type from where it is.
        if (plan_.entry_type == OrderType::Market) {
            plan_.reference = market();
            plan_.entry = kNaN;
        } else if (!std::isfinite(plan_.entry)) {
            plan_.entry = snap_price(std::isfinite(before) ? before : market(), ladder());
        }
        entry_moved(before);
    });
    connect(entry_, &QDoubleSpinBox::valueChanged, this, [this] {
        if (loading_ || sending() || plan_.entry_type == OrderType::Market) return;
        const double before = plan_.entry_level();
        plan_.entry = snap_price(entry_->value(), ladder());
        // The type follows from where the price is (a typed price, as a dragged one), unless it was chosen by hand.
        if (!type_chosen_) plan_.entry_type = bracket_entry_type(plan_.side, plan_.entry, market());
        entry_moved(before);
    });
    for (auto* b : {target_, stop_, stop_limit_})
        connect(b, &QDoubleSpinBox::valueChanged, this, [this] {
            if (loading_ || sending()) return;
            read_boxes();
            snap_all();
            load_boxes();
            revalidate();
            Q_EMIT changed();
        });
    connect(stop_type_, &QComboBox::currentIndexChanged, this, [this] {
        if (loading_ || sending()) return;
        plan_.stop_type = OrderType(stop_type_->currentData().toInt());
        if (plan_.stop_type == OrderType::StopLimit && !std::isfinite(plan_.stop_limit))
            plan_.stop_limit = stop_limit_price(plan_.side == Side::Buy ? Side::Sell : Side::Buy, plan_.stop, defaults_.stop_limit_ticks, ladder());
        load_boxes();
        revalidate();
        Q_EMIT changed();
    });
    connect(discard_, &QPushButton::clicked, this, [this] { Q_EMIT discarded(); });
    connect(review_, &QPushButton::clicked, this, &BracketTicket::review);
}

const market::TickLadder& BracketTicket::ladder() const {
    static const market::TickLadder empty;
    return core_->contract() ? core_->contract()->ladder : empty;
}

double BracketTicket::market() const { return market_for(plan_.side); }

double BracketTicket::market_for(Side side) const {
    // The side the entry would trade against (a buy the ask, a sell the bid), from the order service's quote (what the
    // checks use), else the form's own; then the last; else the chart's last real close.
    std::optional<market::MarketQuote> q = svc_ ? svc_->quote(in_) : std::nullopt;
    if (!q) q = core_->quote();
    return bracket_market(q, side, chart_price ? chart_price() : kNaN);
}

void BracketTicket::start(Side side, OrderType entry_type, double entry, double market_now, std::optional<double> atr,
                          const BracketDefaults& d) {
    if (sending()) return;
    defaults_ = d;
    atr_ = atr;
    plan_ = {};
    plan_.side = side;
    plan_.entry_type = entry_type;
    plan_.reference = market_now;
    plan_.entry = entry_type == OrderType::Market ? kNaN : snap_price(entry, ladder());
    // The quantity starts on the order ticket's first share button (Settings → Trading, the same values and defaults).
    plan_.quantity = qty_buttons_for(ctx_, false).value(0, 1);
    type_chosen_ = false;
    place_exits(plan_, atr_, defaults_, ladder());
    load_boxes();
    revalidate();
    Q_EMIT changed();
}

orders::BracketDraft BracketTicket::draft() const { return bracket_draft(plan_, broker_, account_, in_, core_->contract()); }

void BracketTicket::quote_moved() {
    // A market entry is drawn, and its risk counted, at the market now.
    if (!sending() && plan_.entry_type == OrderType::Market) {
        const double m = market();
        if (std::isfinite(m) && std::abs(m - plan_.reference) > 1e-12) {
            plan_.reference = m;
            refresh_summary();
            Q_EMIT changed();
        }
    }
    revalidate();
}

void BracketTicket::snap_all() {
    const auto& l = ladder();
    if (plan_.entry_type != OrderType::Market) plan_.entry = snap_price(plan_.entry, l);
    plan_.target = snap_price(plan_.target, l);
    plan_.stop = snap_price(plan_.stop, l);
    plan_.stop_limit = snap_price(plan_.stop_limit, l);
}

void BracketTicket::load_boxes() {
    loading_ = true;
    buy_->setChecked(plan_.side == Side::Buy);
    sell_->setChecked(plan_.side == Side::Sell);
    qty_->setValue(int(std::lround(plan_.quantity)));
    entry_type_->setCurrentIndex(entry_type_->findData(int(plan_.entry_type)));
    const double e = plan_.entry_level();
    const int dec = decimals_for(std::isfinite(e) ? e : 1);
    const double step = std::isfinite(e) && !ladder().tiers.isEmpty() ? ladder().increment_at(e) : fallback_increment(std::isfinite(e) ? e : 1);
    for (auto* b : {entry_, target_, stop_, stop_limit_}) {
        b->setDecimals(dec);
        b->setSingleStep(step);
    }
    entry_->setEnabled(plan_.entry_type != OrderType::Market);
    entry_->setValue(std::isfinite(e) ? e : 0);
    target_->setValue(std::isfinite(plan_.target) ? plan_.target : 0);
    stop_->setValue(std::isfinite(plan_.stop) ? plan_.stop : 0);
    stop_type_->setCurrentIndex(stop_type_->findData(int(plan_.stop_type)));
    const bool sl = plan_.stop_type == OrderType::StopLimit;
    stop_limit_->setVisible(sl);
    stop_limit_label_->setVisible(sl);
    stop_limit_->setValue(std::isfinite(plan_.stop_limit) ? plan_.stop_limit : 0);
    auto delta = [&](double v) {
        if (!std::isfinite(v) || !std::isfinite(e)) return QString();
        const double d = v - e;
        return (d < 0 ? QString::fromUtf8("−") : QString("+")) + QString::number(std::abs(d), 'f', dec);
    };
    target_delta_->setText(delta(plan_.target));
    stop_delta_->setText(delta(plan_.stop));
    loading_ = false;
    refresh_summary();
}

void BracketTicket::read_boxes() {
    plan_.quantity = qty_->value();
    if (plan_.entry_type != OrderType::Market) plan_.entry = entry_->value();
    plan_.target = target_->value();
    plan_.stop = stop_->value();
    if (plan_.stop_type == OrderType::StopLimit) plan_.stop_limit = stop_limit_->value();
}

void BracketTicket::entry_moved(double before) {
    // The exits move with the entry: the distances (and so the risk and reward) stay.
    const double now = plan_.entry_level();
    if (std::isfinite(before) && std::isfinite(now)) {
        const double d = now - before;
        const auto& l = ladder();
        if (std::isfinite(plan_.target)) plan_.target = snap_price(plan_.target + d, l);
        if (std::isfinite(plan_.stop)) plan_.stop = snap_price(plan_.stop + d, l);
        if (std::isfinite(plan_.stop_limit)) plan_.stop_limit = snap_price(plan_.stop_limit + d, l);
    }
    load_boxes();
    revalidate();
    Q_EMIT changed();
}

void BracketTicket::flip_side(Side side) {
    if (plan_.side == side) return;
    // The exits go to the other side of the entry at the same distances; the entry's type follows its new side.
    const double e = plan_.entry_level();
    plan_.side = side;
    const auto& l = ladder();
    if (std::isfinite(e)) {
        if (std::isfinite(plan_.target)) plan_.target = snap_price(2 * e - plan_.target, l);
        if (std::isfinite(plan_.stop)) plan_.stop = snap_price(2 * e - plan_.stop, l);
        plan_.stop_limit = stop_limit_price(side == Side::Buy ? Side::Sell : Side::Buy, plan_.stop, defaults_.stop_limit_ticks, l);
    }
    if (plan_.entry_type != OrderType::Market && !type_chosen_) plan_.entry_type = bracket_entry_type(side, plan_.entry, market_for(side));
    load_boxes();
    revalidate();
    Q_EMIT changed();
}

void BracketTicket::set_line_price(const QString& ref, double price) {
    if (sending() || !std::isfinite(price)) return;
    const double p = snap_price(price, ladder());
    if (ref == kDraftEntryRef) {
        if (plan_.entry_type == OrderType::Market) return;  // a market entry has no price to move
        const double before = plan_.entry_level();
        if (std::abs(p - before) < 1e-12) return;
        plan_.entry = p;
        if (!type_chosen_) plan_.entry_type = bracket_entry_type(plan_.side, p, market());
        entry_moved(before);
        return;
    }
    if (ref == kDraftTargetRef) {
        if (std::abs(p - plan_.target) < 1e-12) return;
        plan_.target = p;
    } else if (ref == kDraftStopRef) {
        if (std::abs(p - plan_.stop) < 1e-12) return;
        // A stop-limit's limit keeps its distance from the stop.
        if (std::isfinite(plan_.stop_limit) && std::isfinite(plan_.stop)) plan_.stop_limit = snap_price(plan_.stop_limit + (p - plan_.stop), ladder());
        plan_.stop = p;
    } else {
        return;
    }
    load_boxes();
    revalidate();
    Q_EMIT changed();
}

void BracketTicket::refresh_summary() {
    const double risk = plan_.risk() * plan_.quantity, reward = plan_.reward() * plan_.quantity;
    if (!std::isfinite(risk) || !std::isfinite(reward)) {
        risk_->setText({});
        return;
    }
    QString t = "Risk " + money_plain(risk, in_.currency) + QString::fromUtf8(" · Reward ") + money_plain(reward, in_.currency);
    if (risk > 1e-9 && reward > 0) t += QString::fromUtf8(" · Ratio 1 : ") + QString::number(reward / risk, 'f', 1);
    risk_->setText(t);
}

void BracketTicket::revalidate() {
    if (sending()) return;
    issues_ = svc_ ? svc_->validate_bracket(draft(), acks_) : QVector<orders::Issue>{};
    // Acknowledgements count only for warnings still shown.
    QSet<QString> warnings;
    for (const auto& i : issues_)
        if (i.level == orders::Issue::Warning) warnings.insert(i.code);
    acks_.intersect(warnings);
    // A box per warning, kept by its code while the warning stays (so a click on it isn't lost to a new quote).
    for (auto it = ack_boxes_.begin(); it != ack_boxes_.end();) {
        if (warnings.contains(it.key())) {
            ++it;
            continue;
        }
        acks_layout_->removeWidget(it.value());
        it.value()->hide();
        it.value()->deleteLater();
        it = ack_boxes_.erase(it);
    }
    for (const auto& i : issues_) {
        if (i.level != orders::Issue::Warning || ack_boxes_.contains(i.code)) continue;
        auto* b = new QCheckBox("I understand", this);
        b->setObjectName("bracket_ack_" + i.code);
        b->setToolTip(i.text);
        b->setChecked(acks_.contains(i.code));
        auto* text = new QLabel(i.text, b);
        text->setWordWrap(true);
        text->setMaximumWidth(300);
        text->setStyleSheet(QString("color: %1;").arg(order_tones(palette()).warn.name()));
        acks_layout_->addWidget(text);
        text->setParent(this);
        connect(b, &QObject::destroyed, text, &QObject::deleteLater);
        connect(b, &QCheckBox::toggled, this, [this, code = i.code](bool on) {
            if (on) acks_.insert(code);
            else acks_.remove(code);
            QMetaObject::invokeMethod(this, &BracketTicket::revalidate, Qt::QueuedConnection);
        });
        acks_layout_->addWidget(b);
        ack_boxes_.insert(i.code, b);
    }
    const bool blocked = !svc_ || orders::blocks(issues_, acks_);
    review_->setEnabled(!blocked);
    if (core_->finding()) status_->setText("Finding the contract at the broker…");
    else if (!core_->contract_message().isEmpty()) status_->setText(core_->contract_message());
    else status_->setText(blocked ? OrderFormCore::not_ready_text(issues_, acks_) : QString("Ready: review the three orders."));
    // The notices as the single order form shows them: below the status, never blocking.
    QStringList notes;
    for (const auto& i : issues_)
        if (i.level == orders::Issue::Notice) notes << QString::fromUtf8("ⓘ ") + i.text;
    if (entry_marketable(plan_, market()) && plan_.entry_type == OrderType::Limit)
        notes << QString::fromUtf8("ⓘ The entry is at or through the market: it fills at once.");
    if (!notes.isEmpty()) status_->setText(status_->text() + "\n" + notes.join("\n"));
}

void BracketTicket::keyPressEvent(QKeyEvent* e) {
    if (e->key() == Qt::Key_Escape) {
        Q_EMIT discarded();
        return;
    }
    QFrame::keyPressEvent(e);
}

void BracketTicket::abandon(const QString& why) {
    if (!dialog_) return;
    abandoned_ = why.isEmpty() ? QString("Nothing was transmitted.") : why;
    dialog_->reject();
}

void BracketTicket::review() {
    if (!svc_ || dialog_) return;
    QVector<orders::Issue> issues;
    const auto c = svc_->confirm_bracket(draft(), acks_, &issues);
    if (!c) {
        issues_ = issues;
        status_->setText(OrderFormCore::not_ready_text(issues, acks_));
        return;
    }
    // What is confirmed is what is sent: `c` is kept as it is; the ticket and the lines may not change it.
    orders::BracketConfirmation shown = *c;
    shown.expires_at = wall_now() + kConfirmMs;
    BracketConfirmDetails details;
    details.broker_name = broker_;
    if (ctx_.brokers)
        if (const auto* e = ctx_.brokers->entry(broker_)) details.broker_name = e->name;
    const auto& legs = c->legs;
    const double qty = legs[0].quantity;
    double entry = legs[0].type == OrderType::Market ? plan_.reference : legs[0].type == OrderType::Stop ? legs[0].stop_price : legs[0].limit_price;
    if (legs[0].type == OrderType::Market)
        if (const auto est = svc_->estimate_price(in_, legs[0].side)) entry = *est;
    const double dir = legs[0].side == Side::Buy ? 1.0 : -1.0;
    if (std::isfinite(entry)) {
        details.cost = (legs[0].type == OrderType::Market ? QString::fromUtf8("≈ ") : QString()) + money_plain(qty * entry, in_.currency);
        details.max_loss = money_signed((legs[2].stop_price - entry) * dir * qty, in_.currency);
        details.gain = money_signed((legs[1].limit_price - entry) * dir * qty, in_.currency);
    }
    if (const auto q = svc_->quote(in_); q && (std::isfinite(q->bid) || std::isfinite(q->ask)))
        details.quote_now = QString("bid %1 · ask %2").arg(fmt::price_text(q->bid), fmt::price_text(q->ask));
    for (const auto& i : issues)
        if (i.level == orders::Issue::Notice && (i.code.endsWith("price.through") || i.code.endsWith("stop.quote") || i.code == "bracket.cancel_all" ||
                                                 (i.code.endsWith("spread") && i.highlight)))
            details.cautions << i.text;
    if (legs[0].type == OrderType::Limit && entry_marketable(plan_, market_for(legs[0].side)))
        details.cautions << QString("The entry at %1 is at or through the market (%2): it fills at once.")
                                .arg(fmt::price_text(legs[0].limit_price), fmt::price_text(market_for(legs[0].side)));
    if (legs[2].type == OrderType::Stop)
        details.cautions << QString("A stop becomes a market order when touched and can fill %1 %2 in a fast market.")
                                .arg(legs[2].side == Side::Sell ? "below" : "above", fmt::price_text(legs[2].stop_price));
    if (legs[2].type == OrderType::StopLimit) {
        details.cautions << "A stop-limit may not fill if the price gaps through its limit. The position then has no stop.";
        if (!details.max_loss.isEmpty()) details.max_loss += " (if it fills at its stop)";
    }
    QPointer<BracketTicket> self(this);
    QPointer<BracketConfirmDialog> dlg(new BracketConfirmDialog(shown, details, wall_now, window()));
    dialog_ = dlg;
    abandoned_.clear();
    if (on_confirm_dialog) on_confirm_dialog(dlg);
    const int answer = abandoned_.isEmpty() && dlg ? dlg->exec() : int(QDialog::Rejected);
    if (!self) {  // the ticket went away while the dialog was open: nothing is sent (`this` is gone)
        if (dlg) dlg->deleteLater();
        return;
    }
    const bool expired = dlg && dlg->expired();
    delete dlg.data();
    dialog_ = nullptr;
    snap_all();    // a contract that resolved while the dialog was open
    load_boxes();  // anything typed while the dialog was open is put back: the plan didn't change
    if (!abandoned_.isEmpty()) {
        const QString why = std::exchange(abandoned_, QString());
        status_->setText(why);
        Q_EMIT message(why);
        return;
    }
    if (answer != QDialog::Accepted) {
        revalidate();
        status_->setText(expired ? "The confirmation expired. Nothing was transmitted." : "Not sent.");
        return;
    }
    const auto sub = svc_->submit_bracket(*c);
    if (!sub.sent) {
        const QString why = sub.message.isEmpty() ? QString("Nothing was transmitted.") : sub.message;
        status_->setText(why);
        // "Partly" only when a leg was handed over or may have been (not refused): those are in the Orders panel. A bracket
        // id alone says only that the three were recorded (B8).
        int out = 0;
        for (const auto& ref : sub.order_refs)
            if (const auto* o = ref.isEmpty() ? nullptr : svc_->order(ref); o && o->state != market::OrderState::Rejected) ++out;
        Q_EMIT message(out == 0 ? "Bracket not sent: " + why : "Bracket partly sent: " + why + " See the Orders panel.");
        return;
    }
    Q_EMIT message("Bracket sent: 3 orders. Follow them on the chart and in the Orders panel.");
    Q_EMIT sent(sub.bracket_id);
}

}  // namespace swa::ui
