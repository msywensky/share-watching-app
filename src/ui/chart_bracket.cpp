// SPDX-License-Identifier: Apache-2.0
#include "ui/chart_bracket.hpp"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include <trading/runtime/runner.hpp>
#include <trading/trading.hpp>

#include "base/base.hpp"
#include "market/black_scholes.hpp"
#include "market/market.hpp"
#include "market/registry.hpp"
#include "options/options.hpp"
#include "store/stores.hpp"
#include "ui/app_context.hpp"
#include "ui/chart_working.hpp"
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


double fallback_increment(double v) { return std::abs(v) < 1 ? 0.0001 : 0.01; }

int decimals_for(double v) { return std::abs(v) < 1 ? 4 : 2; }

QString r_text(double r) { return fmt::number(r, 1) + "R"; }

// `take` also when what was typed is the value already there: valueChanged says nothing then, but it is the owner's now.
constexpr const char* kRetyped = "swa_retyped";
template <class F>
void on_retyped(QDoubleSpinBox* b, F take) {
    if (auto* e = b->findChild<QLineEdit*>())
        QObject::connect(e, &QLineEdit::textEdited, b, [b](const QString& t) { b->setProperty(kRetyped, !t.isEmpty()); });
    QObject::connect(b, &QDoubleSpinBox::editingFinished, b, [b, take] {
        if (!b->property(kRetyped).toBool()) return;
        b->setProperty(kRetyped, false);
        take();
    });
}

}  // namespace

BracketDefaults BracketDefaults::load(store::UserStore* u) {
    BracketDefaults d;
    if (!u) return d;
    d.stop_atr = store::get_setting(*u, store::keys::bracket_stop_atr);
    d.target_atr = store::get_setting(*u, store::keys::bracket_target_atr);
    d.stop_limit_ticks = store::get_setting(*u, store::keys::bracket_stop_limit_ticks);
    // B10: an unknown method keeps the last trade; anything but a clear "off" keeps regular hours only (the safer choice).
    if (const auto m = market::trigger_method_from_key(store::get_setting(*u, store::keys::bracket_trigger_method))) d.trigger_method = *m;
    d.trigger_rth = store::get_setting(*u, store::keys::bracket_trigger_rth);
    return d;
}

void BracketDefaults::save(store::UserStore& u) const {
    store::set_setting(u, store::keys::bracket_stop_atr, stop_atr);
    store::set_setting(u, store::keys::bracket_target_atr, target_atr);
    store::set_setting(u, store::keys::bracket_stop_limit_ticks, stop_limit_ticks);
    store::set_setting(u, store::keys::bracket_trigger_method, market::trigger_method_key(trigger_method));
    store::set_setting(u, store::keys::bracket_trigger_rth, trigger_rth);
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
    if (option) return option_entry_price() - stop_estimate;  // the option bought, sold at the stop's estimate
    const double e = entry_level();
    return side == Side::Buy ? e - stop : stop - e;
}

double BracketPlan::reward() const {
    if (option) return target_estimate - option_entry_price();
    const double e = entry_level();
    return side == Side::Buy ? target - e : e - target;
}

QDate default_bracket_expiry(const QVector<QDate>& expiries, const QDate& today) {
    QDate first;
    for (const auto& e : expiries) {
        if (!e.isValid() || e < today) continue;
        if (!first.isValid() || e < first) first = e;
    }
    QDate later;
    for (const auto& e : expiries)
        if (e.isValid() && e > today && (!later.isValid() || e < later)) later = e;
    return later.isValid() ? later : first;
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
                                   const std::optional<market::BrokerContract>& contract,
                                   const std::optional<market::BrokerContract>& option_contract) {
    orders::BracketDraft d;
    auto& r = d.entry;
    r.broker = broker;
    r.account = account;
    if (p.option) {
        // B10: the option bought to open at its limit, or at the market; the exits watch the chart's stock by its broker
        // identity. The draft is the one Quick Trade builds (option_bracket_draft).
        OptionBracketEntry e{broker, account, p.contract, option_contract, p.quantity, p.option_entry_type, p.option_limit};
        UnderlyingExits x{in, contract, p.method, p.regular_hours_only, p.target, p.stop, p.exit_type, p.target_exit_limit, p.stop_exit_limit};
        return option_bracket_draft(e, x);
    }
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

namespace {
// B10: an option plan's lines, in the underlying's prices.
QVector<chart::OrderLine> option_draft_lines(const BracketPlan& p, int decimals, const QString& currency, const QString& symbol) {
    QVector<chart::OrderLine> out;
    const double e = p.reference;
    const bool up = p.side == Side::Buy;  // a call gains as the underlying rises
    const QString qty = fmt::quantity(p.quantity);
    const QString sym = symbol.isEmpty() ? QString("UND") : symbol;
    auto price = [&](double v) { return fmt::price(v, decimals); };
    const QString what = p.contract.valid() ? p.contract.display_name() : QString(up ? "call" : "put");
    const QString short_name = p.contract.valid() && std::isfinite(p.contract.strike)
                                   ? fmt::strike(p.contract.strike) + p.contract.right
                                   : QString(up ? "call" : "put");
    if (std::isfinite(e)) {
        chart::OrderLine entry;
        entry.order_ref = kDraftEntryRef;
        entry.role = chart::OrderLineRole::Entry;
        entry.price = e;
        entry.buy = up;
        entry.colour = up ? chart::TradeColourRole::Buy : chart::TradeColourRole::Sell;
        entry.draft = true;
        entry.grip = false;  // its price is the option's: the ticket sets it
        entry.text = p.option_entry_type == OrderType::Market ? QString("BUY %1 %2 · MKT").arg(qty, what)
                                                              : QString("BUY %1 %2 · LMT %3").arg(qty, what, fmt::price(p.option_limit));
        entry.pnl = QString("%1 now %2").arg(sym, price(e));
        entry.state = "DRAFT";
        out << entry;
    }
    auto exit = [&](const char* ref, chart::OrderLineRole role, double level, double estimate, bool tp) {
        chart::OrderLine l;
        l.order_ref = ref;
        l.role = role;
        l.price = level;
        l.buy = false;
        l.colour = tp ? chart::TradeColourRole::Win : chart::TradeColourRole::Loss;
        l.draft = l.grip = true;
        const bool above = tp == up;
        const QString exit_order = p.exit_type == OrderType::Limit
                                       ? QString("LMT ") + fmt::price(tp ? p.target_exit_limit : p.stop_exit_limit)
                                       : QString("MKT");
        l.text = QString("%1 %2 %3 %4 ").arg(tp ? "TP" : "SL", sym, above ? QString::fromUtf8("≥") : QString::fromUtf8("≤"), price(level)) +
                 QString::fromUtf8("→ SELL ") + qty + " " + short_name + " " + exit_order;
        if (std::isfinite(estimate)) {
            l.pnl = QString::fromUtf8("≈ ") + fmt::price(estimate, 2);
            if (std::isfinite(p.option_entry_price()))
                l.pnl += QString::fromUtf8(" · ≈ ") + fmt::money_signed((estimate - p.option_entry_price()) * p.quantity * p.multiplier, currency);
        }
        l.state = "DRAFT";
        out << l;
    };
    if (std::isfinite(p.target)) exit(kDraftTargetRef, chart::OrderLineRole::TakeProfit, p.target, p.target_estimate, true);
    if (std::isfinite(p.stop)) exit(kDraftStopRef, chart::OrderLineRole::StopLoss, p.stop, p.stop_estimate, false);
    return out;
}
}  // namespace

QVector<chart::OrderLine> bracket_draft_lines(const BracketPlan& p, int decimals, const QString& currency, const QString& symbol) {
    if (p.option) return option_draft_lines(p, decimals, currency, symbol);
    QVector<chart::OrderLine> out;
    const double e = p.entry_level();
    if (!std::isfinite(e)) return out;
    const bool buy = p.side == Side::Buy;
    const QString qty = fmt::quantity(p.quantity);
    auto price = [&](double v) { return fmt::price(v, decimals); };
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
            l.pnl = fmt::money_signed(per * p.quantity, currency);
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
bool option_brackets_offered(const AppContext& ctx, const QString& broker, const Instrument& in, QString* why) {
    auto no = [why](const QString& w) {
        if (why) *why = w;
        return false;
    };
    const auto* r = ctx.orders ? ctx.orders->router(broker) : nullptr;
    if (!r || !r->capabilities().conditional_exits) return no("This broker can't hold an option bracket's exits.");
    if (!r->capabilities().options) return no("This broker doesn't take option orders here.");
    if (!in.valid() || (in.kind != InstrumentKind::Stock && in.kind != InstrumentKind::Etf)) return no("Option brackets are on a stock's chart.");
    if (!ctx.chain || !ctx.chain->provider() || !ctx.hub || !ctx.master || !ctx.calendar) return no("No option chain is available.");
    return true;
}

BracketTicket::BracketTicket(AppContext& ctx, const QString& broker, const QString& account, const Instrument& in, QWidget* parent)
    : QFrame(parent), ctx_(ctx), svc_(ctx.orders), core_(new OrderFormCore(ctx, this)), option_core_(new OrderFormCore(ctx, this)),
      broker_(broker), account_(account), in_(in) {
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
    // B10: the option's own contract (its tick ladder) and quote (the entry's limit, the "≈" prices).
    connect(option_core_, &OrderFormCore::contract_resolved, this, [this] {
        if (sending() || !plan_.option) return;
        snap_all();
        load_boxes();
        revalidate();
        Q_EMIT changed();
    });
    connect(option_core_, &OrderFormCore::contract_status_changed, this, &BracketTicket::revalidate);
    connect(option_core_, &OrderFormCore::quote_changed, this, &BracketTicket::option_quote_moved);
    estimate_timer_.setInterval(1000);
    connect(&estimate_timer_, &QTimer::timeout, this, &BracketTicket::estimate_tick);
    estimate_timer_.start();
    if (svc_) {
        connect(svc_, &orders::OrderService::accounts_changed, this, &BracketTicket::revalidate);
        connect(svc_, &orders::OrderService::positions_changed, this, &BracketTicket::revalidate);
    }
    core_->watch_quote();
    core_->resolve_contract(broker_);
    show_mode();
}

BracketTicket::~BracketTicket() {
    if (dialog_) abandon("The bracket was closed while its confirmation was open. Nothing was transmitted.");
}

void BracketTicket::build_ui() {
    const auto tones = order_tones(palette());
    const QColor win = palette().color(QPalette::Window), text = palette().color(QPalette::WindowText);
    const QColor muted = mix_colour(win, text, 0.62);
    auto* frame = new QVBoxLayout(this);
    frame->setContentsMargins(0, 0, 0, 0);
    frame->setSpacing(0);
    auto* scroll = new QScrollArea(this);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setFocusPolicy(Qt::NoFocus);
    body_ = new QWidget(scroll);
    scroll->setWidget(body_);
    body_->setAutoFillBackground(false);
    scroll->viewport()->setAutoFillBackground(false);
    frame->addWidget(scroll, 1);
    body_->installEventFilter(this);
    if (parentWidget()) parentWidget()->installEventFilter(this);
    auto* v = new QVBoxLayout(body_);
    v->setContentsMargins(10, 8, 10, 0);
    v->setSpacing(6);
    account_label_ = new QLabel(this);
    account_label_->setObjectName("bracket_account");
    account_label_->setTextFormat(Qt::RichText);
    v->addWidget(account_label_);
    // B10: shares or options (where the broker holds an option bracket's exits).
    mode_row_ = new QWidget(this);
    auto* modes = new QHBoxLayout(mode_row_);
    modes->setContentsMargins(0, 0, 0, 0);
    shares_ = new QPushButton("Shares", mode_row_);
    options_ = new QPushButton("Options", mode_row_);
    shares_->setObjectName("bracket_shares");
    options_->setObjectName("bracket_options");
    for (auto* b : {shares_, options_}) {
        b->setCheckable(true);
        b->setAutoExclusive(true);
        b->setFocusPolicy(Qt::NoFocus);
        // The theme's highlight, not the buy or sell colours: this isn't a direction.
        b->setStyleSheet("QPushButton:checked { background: palette(highlight); color: palette(highlighted-text); font-weight: bold; }");
        modes->addWidget(b);
    }
    shares_->setChecked(true);
    v->addWidget(mode_row_);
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
    auto* g = rows_ = new QGridLayout();
    g->setHorizontalSpacing(8);
    g->setVerticalSpacing(4);
    auto key = [&](const QString& t) {
        auto* l = new QLabel(t, this);
        l->setStyleSheet(QString("color: %1;").arg(muted.name()));
        return l;
    };
    auto set_up_box = [](QDoubleSpinBox* b, const char* name) {
        b->setObjectName(name);
        b->setRange(0, 1e7);
        b->setDecimals(2);
        b->setSingleStep(0.01);
        b->setKeyboardTracking(false);
        b->setFocusPolicy(Qt::ClickFocus);
        return b;
    };
    auto price_box = [&](const char* name) { return set_up_box(new QDoubleSpinBox(this), name); };
    // Empty, not 0.00, until there is an estimate or a typed limit.
    auto exit_limit_box = [&](const char* name) {
        auto* b = new LadderSpinBox(this);
        set_up_box(b, name);
        b->set_blank_at_minimum(true);
        return b;
    };
    int row = 0;
    // B10: the option (expiry and strike from the chain; the right follows the side).
    contract_label_ = key("Contract");
    contract_row_ = new QWidget(this);
    auto* ch = new QHBoxLayout(contract_row_);
    ch->setContentsMargins(0, 0, 0, 0);
    expiry_ = new QComboBox(contract_row_);
    expiry_->setObjectName("bracket_expiry");
    strike_ = new QComboBox(contract_row_);
    strike_->setObjectName("bracket_strike");
    strike_->setMaxVisibleItems(2 * kStrikesEachSide + 1);  // all of them, and a chosen one outside the range
    right_ = new QLabel(contract_row_);
    right_->setObjectName("bracket_right");
    ch->addWidget(expiry_, 1);
    ch->addWidget(strike_);
    ch->addWidget(right_);
    g->addWidget(contract_label_, row, 0);
    g->addWidget(contract_row_, row++, 1, 1, 3);
    qty_ = new QSpinBox(this);
    qty_->setObjectName("bracket_quantity");
    qty_->setRange(0, 1000000);
    qty_->setKeyboardTracking(false);
    // The unit beside the box, not in it: a suffix in the box was in the way of typing the number.
    qty_unit_ = key("shares");
    qty_unit_->setObjectName("bracket_quantity_unit");
    g->addWidget(key("Quantity"), row, 0);
    g->addWidget(qty_, row, 1, 1, 2);
    g->addWidget(qty_unit_, row++, 3);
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
    entry_label_ = key("Entry");
    // B10: an option's entry is a limit on the option, or a market order, with its bid and ask.
    option_entry_type_ = new QComboBox(this);
    option_entry_type_->setObjectName("bracket_option_entry_type");
    option_entry_type_->addItem("Limit", int(OrderType::Limit));
    option_entry_type_->addItem("Market", int(OrderType::Market));
    option_limit_ = price_box("bracket_option_limit");
    option_quote_ = new QLabel(this);
    option_quote_->setObjectName("bracket_option_quote");
    option_quote_->setStyleSheet(QString("color: %1;").arg(muted.name()));
    g->addWidget(entry_label_, row, 0);
    g->addWidget(entry_type_, row, 1);
    g->addWidget(option_entry_type_, row, 1);
    g->addWidget(entry_, row, 2);
    g->addWidget(option_limit_, row, 2);
    g->addWidget(option_quote_, row++, 3);
    target_ = price_box("bracket_target");
    target_delta_ = new QLabel(this);
    target_delta_->setObjectName("bracket_target_note");
    target_label_ = new QLabel(this);  // B10: "SPY ≥"
    target_label_->setObjectName("bracket_target_side");
    g->addWidget(key("Take profit"), row, 0);
    g->addWidget(target_label_, row, 1);
    g->addWidget(target_, row, 2);
    g->addWidget(target_delta_, row++, 3);
    stop_type_ = new QComboBox(this);
    stop_type_->setObjectName("bracket_stop_type");
    stop_type_->addItem("Stop", int(OrderType::Stop));
    stop_type_->addItem("Stop limit", int(OrderType::StopLimit));
    stop_ = price_box("bracket_stop");
    stop_delta_ = new QLabel(this);
    stop_delta_->setObjectName("bracket_stop_note");
    stop_label_ = new QLabel(this);  // B10: "SPY ≤"
    stop_label_->setObjectName("bracket_stop_side");
    g->addWidget(key("Stop loss"), row, 0);
    g->addWidget(stop_type_, row, 1);
    g->addWidget(stop_label_, row, 1);
    g->addWidget(stop_, row, 2);
    g->addWidget(stop_delta_, row++, 3);
    stop_limit_ = price_box("bracket_stop_limit");
    stop_limit_label_ = key("Stop's limit");
    g->addWidget(stop_limit_label_, row, 0);
    g->addWidget(stop_limit_, row++, 2);
    // B10: what the exits watch, and the order each becomes.
    method_label_ = key("Watch");
    watch_row_ = new QWidget(this);
    auto* wh = new QHBoxLayout(watch_row_);
    wh->setContentsMargins(0, 0, 0, 0);
    method_ = new QComboBox(watch_row_);
    method_->setObjectName("bracket_trigger_method");
    method_->addItem("Last trade", int(market::TriggerMethod::Last));
    method_->addItem("Midpoint", int(market::TriggerMethod::Midpoint));
    method_->setToolTip("The underlying's price the broker compares with each exit's level.");
    rth_ = new QCheckBox("Regular hours only", watch_row_);
    rth_->setObjectName("bracket_trigger_rth");
    rth_->setToolTip("On: the broker judges the levels only in the underlying's regular trading hours.");
    wh->addWidget(method_);
    wh->addWidget(rth_);
    g->addWidget(method_label_, row, 0);
    g->addWidget(watch_row_, row++, 1, 1, 3);
    exit_type_label_ = key("Exit order");
    exit_type_ = new QComboBox(this);
    exit_type_->setObjectName("bracket_exit_type");
    exit_type_->addItem("Market", int(OrderType::Market));
    exit_type_->addItem("Limit", int(OrderType::Limit));
    exit_type_->setToolTip("What each exit sends once its level is reached: a market order, or a limit on the option you set.");
    g->addWidget(exit_type_label_, row, 0);
    g->addWidget(exit_type_, row++, 1, 1, 2);
    target_exit_label_ = key("Take profit's limit");
    target_exit_limit_ = exit_limit_box("bracket_target_exit_limit");
    g->addWidget(target_exit_label_, row, 0);
    g->addWidget(target_exit_limit_, row++, 2);
    stop_exit_label_ = key("Stop loss's limit");
    stop_exit_limit_ = exit_limit_box("bracket_stop_exit_limit");
    g->addWidget(stop_exit_label_, row, 0);
    g->addWidget(stop_exit_limit_, row++, 2);
    tif_label_ = key("Time in force");
    tif_value_ = new QLabel("Day", this);
    g->addWidget(tif_label_, row, 0);
    g->addWidget(tif_value_, row++, 1, 1, 2);
    v->addLayout(g);
    risk_ = new QLabel(this);
    risk_->setObjectName("bracket_summary");
    risk_->setWordWrap(true);
    v->addWidget(risk_);
    // B10: who holds the exits, and what "≈" means.
    held_note_ = new QLabel(this);
    held_note_->setObjectName("bracket_held_note");
    held_note_->setWordWrap(true);
    v->addWidget(held_note_);
    estimate_note_ = new QLabel(this);
    estimate_note_->setObjectName("bracket_estimate_note");
    estimate_note_->setWordWrap(true);
    estimate_note_->setStyleSheet(QString("color: %1;").arg(muted.name()));
    v->addWidget(estimate_note_);
    acks_layout_ = new QVBoxLayout();
    v->addLayout(acks_layout_);
    status_ = new QLabel(this);
    status_->setObjectName("bracket_status");
    status_->setWordWrap(true);
    v->addWidget(status_);
    auto* hint = new QLabel("Drag a line to move a price. Esc discards the draft.", this);
    hint->setStyleSheet(QString("color: %1;").arg(muted.name()));
    hint->setWordWrap(true);
    v->addWidget(hint);
    v->addStretch(1);  // room left by a text that got shorter
    buttons_ = new QWidget(this);
    auto* buttons = new QHBoxLayout(buttons_);
    buttons->setContentsMargins(10, 6, 10, 8);
    discard_ = new QPushButton("Discard", this);
    discard_->setObjectName("bracket_discard");
    review_ = new QPushButton(QString::fromUtf8("Review 3 orders…"), this);
    review_->setObjectName("bracket_review");
    review_->setAutoDefault(false);
    buttons->addWidget(discard_);
    buttons->addStretch(1);
    buttons->addWidget(review_);
    frame->addWidget(buttons_);

    connect(shares_, &QPushButton::toggled, this, [this](bool on) {
        if (!loading_ && on) set_option_mode(false);
    });
    connect(options_, &QPushButton::toggled, this, [this](bool on) {
        if (!loading_ && on) set_option_mode(true);
    });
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
        if (loading_ || sending() || plan_.option) return;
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
        if (loading_ || sending() || plan_.option || plan_.entry_type == OrderType::Market) return;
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
            if (plan_.option) refresh_estimates();  // a typed level, as a dragged one: its "≈" price and a limit that follows it
            load_boxes();
            revalidate();
            Q_EMIT changed();
        });
    connect(stop_type_, &QComboBox::currentIndexChanged, this, [this] {
        if (loading_ || sending() || plan_.option) return;
        plan_.stop_type = OrderType(stop_type_->currentData().toInt());
        if (plan_.stop_type == OrderType::StopLimit && !std::isfinite(plan_.stop_limit))
            plan_.stop_limit = stop_limit_price(plan_.side == Side::Buy ? Side::Sell : Side::Buy, plan_.stop, defaults_.stop_limit_ticks, ladder());
        load_boxes();
        revalidate();
        Q_EMIT changed();
    });
    // B10's option rows.
    connect(expiry_, &QComboBox::currentIndexChanged, this, [this] {
        if (loading_ || sending() || !chain_) return;
        const QDate e = expiry_->currentData().toDate();
        if (!e.isValid()) return;
        chain_->set_expiry(e);
        chain_->flush_expiry();
    });
    connect(strike_, &QComboBox::currentIndexChanged, this, [this] {
        if (loading_ || sending()) return;
        choose_contract();
    });
    connect(option_entry_type_, &QComboBox::currentIndexChanged, this, [this] {
        if (loading_ || sending() || !plan_.option) return;
        plan_.option_entry_type = OrderType(option_entry_type_->currentData().toInt());
        load_boxes();
        revalidate();
        Q_EMIT changed();
    });
    auto take_option_limit = [this] {
        if (loading_ || sending() || !plan_.option || plan_.option_entry_type == OrderType::Market) return;
        plan_.option_limit = snap_price(option_limit_->value(), option_ladder());
        option_limit_chosen_ = true;  // typed: the mid no longer moves it
        load_boxes();
        revalidate();
        Q_EMIT changed();
    };
    connect(option_limit_, &QDoubleSpinBox::valueChanged, this, take_option_limit);
    on_retyped(option_limit_, take_option_limit);
    connect(method_, &QComboBox::currentIndexChanged, this, [this] {
        if (loading_ || sending()) return;
        plan_.method = market::TriggerMethod(method_->currentData().toInt());
        revalidate();
        Q_EMIT changed();
    });
    connect(rth_, &QCheckBox::toggled, this, [this](bool on) {
        if (loading_ || sending()) return;
        plan_.regular_hours_only = on;
        revalidate();
        Q_EMIT changed();
    });
    connect(exit_type_, &QComboBox::currentIndexChanged, this, [this] {
        if (loading_ || sending()) return;
        plan_.exit_type = OrderType(exit_type_->currentData().toInt());
        // A limit starts at the estimate, or empty without one.
        target_limit_chosen_ = stop_limit_chosen_ = false;
        plan_.target_exit_limit = plan_.stop_exit_limit = kNaN;
        refresh_estimates();
        load_boxes();
        revalidate();
        fit(true);  // the limits' rows came or went
        Q_EMIT changed();
    });
    // Each exit's limit on its own: typing one leaves the other following its estimate. 0 is no limit: it follows again.
    for (const bool target : {true, false}) {
        auto take = [this, target] {
            if (loading_ || sending() || !plan_.option) return;
            const double v = (target ? target_exit_limit_ : stop_exit_limit_)->value();
            (target ? target_limit_chosen_ : stop_limit_chosen_) = v > 0;
            (target ? plan_.target_exit_limit : plan_.stop_exit_limit) = v > 0 ? snap_price(v, option_ladder()) : kNaN;
            if (v > 0) show_estimate_note(estimate_inputs());  // it asks for the limits still to be typed
            else refresh_estimates();
            load_boxes();
            revalidate();
            Q_EMIT changed();
        };
        connect(target ? target_exit_limit_ : stop_exit_limit_, &QDoubleSpinBox::valueChanged, this, take);
        on_retyped(target ? target_exit_limit_ : stop_exit_limit_, take);
    }
    // The wheel over the ticket is a scroll of the chart's reader, never a new price or quantity.
    for (auto* b : findChildren<QAbstractSpinBox*>()) wheel_only_with_focus(b);
    for (auto* b : findChildren<QComboBox*>()) wheel_only_with_focus(b);
    connect(discard_, &QPushButton::clicked, this, [this] { Q_EMIT discarded(); });
    connect(review_, &QPushButton::clicked, this, &BracketTicket::review);
}

const market::TickLadder& BracketTicket::ladder() const {
    static const market::TickLadder empty;
    return core_->contract() ? core_->contract()->ladder : empty;
}

const market::TickLadder& BracketTicket::option_ladder() const {
    static const market::TickLadder empty;
    return option_core_->contract() ? option_core_->contract()->ladder : empty;
}

double BracketTicket::market() const { return market_for(plan_.side); }

double BracketTicket::market_for(Side side) const {
    // The side the entry would trade against (a buy the ask, a sell the bid), from the order service's quote (what the
    // checks use), else the form's own; then the last; else the chart's last real close.
    std::optional<market::MarketQuote> q = svc_ ? svc_->quote(in_) : std::nullopt;
    if (!q) q = core_->quote();
    return bracket_market(q, side, chart_price ? chart_price() : kNaN);
}

double BracketTicket::underlying_now() const {
    // The price the levels are drawn and judged against: the last trade, else the mid, else the chart's close.
    std::optional<market::MarketQuote> q = svc_ ? svc_->quote(in_) : std::nullopt;
    if (!q) q = core_->quote();
    if (q) {
        if (market::valid_price(q->last)) return q->last;
        if (market::valid_price(q->bid) && market::valid_price(q->ask) && q->ask >= q->bid) return (q->bid + q->ask) / 2;
    }
    return chart_price ? chart_price() : kNaN;
}

bool BracketTicket::options_offered(QString* why) const { return option_brackets_offered(ctx_, broker_, in_, why); }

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
    option_core_->release_quote();
    show_mode();
    load_boxes();
    revalidate();
    Q_EMIT changed();
}

void BracketTicket::set_option_mode(bool on) {
    if (sending() || on == plan_.option) {
        show_mode();
        return;
    }
    if (on && !options_offered()) {
        show_mode();
        return;
    }
    plan_.option = on;
    if (on) {
        plan_.method = defaults_.trigger_method;
        plan_.regular_hours_only = defaults_.trigger_rth;
        plan_.exit_type = OrderType::Market;
        plan_.quantity = qty_buttons_for(ctx_, true).value(0, 1);
        plan_.reference = underlying_now();
        plan_.contract = {};
        plan_.option_entry_type = OrderType::Limit;
        plan_.option_limit = plan_.option_ask = plan_.target_exit_limit = plan_.stop_exit_limit = kNaN;
        option_limit_chosen_ = target_limit_chosen_ = stop_limit_chosen_ = false;
        place_option_exits();
        if (!chain_) {
            chain_ = std::make_unique<options::OptionChainService>(*ctx_.hub, *ctx_.master, *ctx_.calendar);
            chain_->set_strike_count(0);  // every strike has its row: the box lists those around the underlying
            chain_->set_provider(ctx_.chain->provider());
            // The app's chain provider can change in Settings → Brokers, and the old one is then destroyed: this chain follows
            // at once (the app's chain says so before the old provider goes), so it never holds a provider that is gone.
            connect(ctx_.chain, &options::OptionChainService::spec_changed, this, [this] {
                if (chain_ && ctx_.chain && chain_->provider() != ctx_.chain->provider()) chain_->set_provider(ctx_.chain->provider());
            });
            connect(chain_.get(), &options::OptionChainService::spec_changed, this, &BracketTicket::load_expiries);
            connect(chain_.get(), &options::OptionChainService::rows_changed, this, &BracketTicket::load_strikes);
            connect(chain_.get(), &options::OptionChainService::status_changed, this, &BracketTicket::revalidate);
            chain_->set_underlying(in_);
        }
        load_expiries();
        load_strikes();
    } else {
        // Back to shares: a fresh stock draft at the market.
        option_core_->release_quote();
        option_core_->reset_contract();
        plan_.contract = {};
        plan_.quantity = qty_buttons_for(ctx_, false).value(0, 1);
        plan_.entry_type = OrderType::Limit;
        plan_.reference = market();
        plan_.entry = snap_price(plan_.reference, ladder());
        type_chosen_ = false;
        place_exits(plan_, atr_, defaults_, ladder());
    }
    show_mode();
    load_boxes();
    revalidate();
    Q_EMIT changed();
}

void BracketTicket::show_mode() {
    const bool opt = plan_.option;
    QString broker_name = broker_;
    if (ctx_.brokers)
        if (const auto* e = ctx_.brokers->entry(broker_)) broker_name = e->name;
    const auto paper = svc_ ? svc_->paper_of(broker_, account_) : market::PaperFlag::Unknown;
    const bool live = paper == market::PaperFlag::Live;
    account_label_->setText(QString("<b>%1 · %2</b> &nbsp;<span style='background:%3;color:white;padding:1px 5px;'>&nbsp;%4&nbsp;</span> %5 %6")
                                .arg(opt ? "Option bracket" : "Bracket", in_.symbol().toHtmlEscaped(), live ? kLiveColour : kPaperColour,
                                     live ? "LIVE" : paper == market::PaperFlag::Paper ? "PAPER" : "?", broker_name.toHtmlEscaped(),
                                     base::mask_account(account_)));
    mode_row_->setVisible(opt || options_offered());
    for (QWidget* w : std::initializer_list<QWidget*>{contract_label_, contract_row_, option_entry_type_, option_limit_, option_quote_, target_label_,
                                                      stop_label_, method_label_, watch_row_, exit_type_label_, exit_type_, held_note_,
                                                      estimate_note_})
        w->setVisible(opt);
    for (QWidget* w : std::initializer_list<QWidget*>{entry_type_, entry_, stop_type_}) w->setVisible(!opt);
    const bool stock_stop_limit = !opt && plan_.stop_type == OrderType::StopLimit;
    stop_limit_->setVisible(stock_stop_limit);
    stop_limit_label_->setVisible(stock_stop_limit);
    const bool exit_limits = opt && plan_.exit_type == OrderType::Limit;
    for (QWidget* w : std::initializer_list<QWidget*>{target_exit_label_, target_exit_limit_, stop_exit_label_, stop_exit_limit_})
        w->setVisible(exit_limits);
    qty_unit_->setText(opt ? "contracts" : "shares");
    // The side is the underlying's direction. With options both buy, so the buttons name the contract, not Buy/Sell (a
    // "Sell" with options reads as writing one).
    buy_->setText(opt ? "Call" : "Buy");
    sell_->setText(opt ? "Put" : "Sell");
    const QString sym = in_.symbol().toHtmlEscaped();
    buy_->setToolTip(opt ? QString("Buy a call: it gains as %1 rises.").arg(sym) : QString());
    sell_->setToolTip(opt ? QString("Buy a put: it gains as %1 falls.").arg(sym) : QString());
    if (opt)
        held_note_->setText(QString("<b>Held by %1.</b> Conditional sell orders, linked so one cancels the other. They work with this "
                                    "app closed.").arg(broker_name.toHtmlEscaped()));
    fit(true);
}

void BracketTicket::fit(bool fresh) {
    auto* l = body_->layout();
    // The rows just shown or hidden count before the frame takes its size (else the grid is squeezed into the old height).
    if (fresh) {
        l->invalidate();
        l->activate();
    }
    const QSize last = fresh ? QSize(0, 0) : body_size_;
    // As wide as the rows; the texts wrap at that width. (A text with a narrower limit of its own would wrap to more lines than
    // the layout counts, and be cut off or squeeze the rows.)
    const auto m = l->contentsMargins();
    const int content = std::max({rows_->sizeHint().width(), account_label_->sizeHint().width(), 300});
    const int w = std::max(content + m.left() + m.right(), last.width());
    body_size_ = QSize(w, std::max(l->hasHeightForWidth() ? l->totalHeightForWidth(w) : l->totalSizeHint().height(), last.height()));
    const int needed = body_size_.height() + buttons_->sizeHint().height() + 2 * frameWidth();
    const int room = parentWidget() ? std::max(parentWidget()->height() - kTop - 8, 160) : needed;
    const int bar = needed > room ? style()->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, this) : 0;
    resize(w + bar + 2 * frameWidth(), std::min(needed, room));
}

bool BracketTicket::eventFilter(QObject* o, QEvent* e) {
    // A text or a row changed, or the chart's height.
    if ((o == body_ && e->type() == QEvent::LayoutRequest) || (o == parentWidget() && e->type() == QEvent::Resize)) fit(false);
    return QFrame::eventFilter(o, e);
}

void BracketTicket::resizeEvent(QResizeEvent* e) {
    QFrame::resizeEvent(e);
    Q_EMIT resized();
}

void BracketTicket::place_option_exits() {
    // The levels start as a stock's would around the underlying now (the ATR multiples), on the trigger grid.
    const double e = plan_.reference;
    if (!std::isfinite(e) || !(e > 0)) return;
    const double unit = atr_ && *atr_ > 0 ? *atr_ : e * 0.01;
    const double dir = plan_.side == Side::Buy ? 1.0 : -1.0;
    plan_.target = market::snap_trigger(e + dir * defaults_.target_atr * unit);
    plan_.stop = market::snap_trigger(e - dir * defaults_.stop_atr * unit);
    const double inc = market::trigger_increment(e);
    if (dir * (plan_.target - e) < inc - 1e-9) plan_.target = market::snap_trigger(e + dir * inc);
    if (dir * (e - plan_.stop) < inc - 1e-9) plan_.stop = market::snap_trigger(e - dir * inc);
    if (plan_.stop <= 0) plan_.stop = market::snap_trigger(inc);
    if (plan_.target <= 0) plan_.target = market::snap_trigger(inc);
}

void BracketTicket::load_expiries() {
    if (!chain_ || !plan_.option) return;
    if (sending()) {  // the contract stays as confirmed while the dialog is open
        chain_stale_ = true;
        return;
    }
    const auto list = chain_->expiries();
    const QDate chosen = chain_->expiry();
    loading_ = true;
    expiry_->clear();
    // Short, to fit the ticket: "20 Jan 27 · 30d" (the chain window's label names the weekday too).
    const QDate today = chain_->today();
    for (const auto& e : list) expiry_->addItem(QLocale::c().toString(e, "d MMM yy") + QString::fromUtf8(" · %1d").arg(today.daysTo(e)), e);
    loading_ = false;
    if (list.isEmpty()) {
        revalidate();
        return;
    }
    // The chain loads the first listed; a bracket starts on the first after today (default_bracket_expiry).
    const QDate want = default_bracket_expiry(list, chain_->today());
    const QDate pick = plan_.contract.valid() && list.contains(plan_.contract.expiry) ? plan_.contract.expiry : want;
    loading_ = true;
    expiry_->setCurrentIndex(std::max(0, expiry_->findData(pick)));
    loading_ = false;
    if (pick.isValid() && pick != chosen) {
        chain_->set_expiry(pick);
        chain_->flush_expiry();
    }
}

QVector<double> BracketTicket::listed_strikes() const {
    const auto all = chain_->strikes();
    const auto [first, last] = options::strikes_around(all, underlying_now(), kStrikesEachSide);
    const double chosen = strike_->currentData().isValid() ? strike_->currentData().toDouble() : kNaN;
    QVector<double> out;
    for (int i = 0; i < all.size(); ++i)
        if ((i >= first && i < last) || std::abs(all[i] - chosen) < 1e-9) out.push_back(all[i]);
    return out;
}

void BracketTicket::follow_strikes() {
    // Never under an open list: the row being clicked would move.
    if (!chain_ || !plan_.option || sending() || strike_->view()->isVisible()) return;
    const auto want = listed_strikes();
    bool same = want.size() == strike_->count();
    for (int i = 0; same && i < want.size(); ++i) same = std::abs(strike_->itemData(i).toDouble() - want[i]) < 1e-9;
    const bool unchosen = strike_->currentIndex() < 0 && !want.isEmpty() && std::isfinite(underlying_now());
    if (!same || unchosen) load_strikes();
}

void BracketTicket::load_strikes() {
    if (!chain_ || !plan_.option) return;
    if (sending()) {
        chain_stale_ = true;
        return;
    }
    const double keep = strike_->currentData().isValid() ? strike_->currentData().toDouble() : kNaN;
    const auto strikes = listed_strikes();
    loading_ = true;
    strike_->clear();
    for (const double k : strikes) strike_->addItem(fmt::strike(k), k);
    int at = -1;
    if (std::isfinite(keep))
        for (int i = 0; i < strikes.size(); ++i)
            if (std::abs(strikes[i] - keep) < 1e-9) at = i;
    if (at < 0) at = options::nearest_strike(strikes, underlying_now());
    strike_->setCurrentIndex(at);  // none without a price to choose by: the box would take the lowest
    loading_ = false;
    choose_contract();
}

void BracketTicket::choose_contract() {
    if (!plan_.option || !chain_ || sending()) return;
    const bool call = plan_.side == Side::Buy;
    const QVariant k = strike_->currentData();
    Instrument found;
    if (k.isValid())
        for (const auto& r : chain_->rows())
            if (std::abs(r.strike - k.toDouble()) < 1e-9) found = call ? r.call : r.put;
    right_->setText(call ? "Call" : "Put");
    if (found.valid() && found.id == plan_.contract.id) return;
    plan_.contract = found;
    plan_.multiplier = found.multiplier > 0 ? found.multiplier : 100;
    plan_.option_limit = plan_.option_ask = plan_.target_exit_limit = plan_.stop_exit_limit = kNaN;
    option_limit_chosen_ = target_limit_chosen_ = stop_limit_chosen_ = false;
    iv_ = kNaN;
    option_core_->release_quote();
    option_core_->reset_contract();
    if (found.valid()) {
        option_core_->set_instrument(found);
        option_core_->watch_quote();
        option_core_->resolve_contract(broker_);
    }
    option_quote_moved();
    load_boxes();  // another contract: every box, its ladder's decimals too
}

void BracketTicket::option_quote_moved() {
    if (!plan_.option || sending()) return;
    std::optional<market::MarketQuote> q;
    if (plan_.contract.valid()) {
        q = svc_ ? svc_->quote(plan_.contract) : std::nullopt;
        if (!q) q = option_core_->quote();
    }
    option_quote_->setText(q && (std::isfinite(q->bid) || std::isfinite(q->ask))
                               ? QString::fromUtf8("%1 × %2").arg(fmt::price(q->bid), fmt::price(q->ask))
                               : QString());
    // What a market entry is reckoned to pay: the ask now.
    plan_.option_ask = q && std::isfinite(q->ask) && q->ask > 0 ? q->ask : kNaN;
    // The entry starts at the mid, on the option's ladder (down for a buy), until a price is typed.
    if (q && !option_limit_chosen_) {
        const double p = followed_price(*q, Follow::Mid, Side::Buy, option_ladder(), MidRounding::Passive);
        if (std::isfinite(p) && p > 0) plan_.option_limit = p;
    }
    refresh_estimates();
    load_quote_boxes();
    revalidate();
    Q_EMIT changed();
}

void BracketTicket::load_quote_boxes() {
    if (!plan_.option) return;
    // Not a box with focus, and not one whose text was edited and not yet committed (keyboard tracking is off): setValue would
    // put the old price back under the owner's typing.
    auto follow = [](QDoubleSpinBox* b, double v) {
        if (b->hasFocus() || b->cleanText() != b->textFromValue(b->value())) return;
        b->setValue(std::isfinite(v) ? v : 0);
    };
    loading_ = true;
    // A market entry's box (disabled, nothing typed in it; "—" with no ask) shows the ask it is reckoned to pay; a limit's
    // follows the mid until typed.
    if (plan_.option_entry_type == OrderType::Market) option_limit_->setValue(std::isfinite(plan_.option_ask) ? plan_.option_ask : 0);
    else if (!option_limit_chosen_) follow(option_limit_, plan_.option_limit);
    if (plan_.exit_type == OrderType::Limit) {
        if (!target_limit_chosen_) follow(target_exit_limit_, plan_.target_exit_limit);
        if (!stop_limit_chosen_) follow(stop_exit_limit_, plan_.stop_exit_limit);
    }
    auto est = [](double v) { return std::isfinite(v) ? QString::fromUtf8("≈ ") + fmt::price(v, 2) : QString(); };
    target_delta_->setText(est(plan_.target_estimate));
    stop_delta_->setText(est(plan_.stop_estimate));
    loading_ = false;
    refresh_summary();
}

OptionEstimateInputs BracketTicket::estimate_inputs() const {
    if (!plan_.option || !plan_.contract.valid() || !svc_) return {};
    return option_estimate_inputs(ctx_, EstimateRule::Strict, plan_.contract, svc_->quote(plan_.contract), svc_->quote(in_),
                                  clock ? clock() : now_ms());
}

void BracketTicket::refresh_estimates() {
    plan_.target_estimate = plan_.stop_estimate = kNaN;
    iv_ = kNaN;
    if (!plan_.option) return;
    const auto s = estimate_inputs();
    iv_ = s.iv;
    plan_.target_estimate = s.at(plan_.target);
    plan_.stop_estimate = s.at(plan_.stop);
    // Limit exits start at their estimates, on the option's ladder, until typed. They are sent, so they only come from live
    // quotes (decision 0021, O2): when the quotes stop being live the limit stays, unless its level then moves. It was for
    // another level, so the box is empty until the quotes are live again or a limit is typed.
    if (plan_.exit_type == OrderType::Limit) {
        auto follow = [this](QDoubleSpinBox* box, bool chosen, double estimate, double level, double& limit, double& estimated_at) {
            if (chosen) return;
            // An empty box about to be typed in stays empty, and so does the limit: they never disagree.
            if (!std::isfinite(limit) && box->hasFocus()) return;
            if (std::isfinite(estimate)) {
                limit = snap_price(std::max(estimate, 0.01), option_ladder());
                estimated_at = level;
            } else if (std::isfinite(limit) && !(std::abs(level - estimated_at) < 1e-9)) {
                limit = kNaN;
            }
        };
        follow(target_exit_limit_, target_limit_chosen_, plan_.target_estimate, plan_.target, plan_.target_exit_limit, target_limit_at_);
        follow(stop_exit_limit_, stop_limit_chosen_, plan_.stop_estimate, plan_.stop, plan_.stop_exit_limit, stop_limit_at_);
    }
    show_estimate_note(s);
}

void BracketTicket::show_estimate_note(const OptionEstimateInputs& s) {
    QString t;
    if (s.ok())
        t = QString::fromUtf8("≈ option prices: Black-Scholes at IV %1, at today's time to expiry. Real fills move with IV and decay.")
                .arg(fmt::percent(s.iv));
    else if (!plan_.contract.valid())
        t = QString::fromUtf8("≈ option prices need the option's bid and ask, and the underlying's price.");
    else
        t = s.problem(in_.symbol());
    if (plan_.exit_type == OrderType::Limit && (!std::isfinite(plan_.target_exit_limit) || !std::isfinite(plan_.stop_exit_limit)))
        t += " Type the exits' limits.";
    else if (plan_.exit_type == OrderType::Limit && !s.ok() && !(target_limit_chosen_ && stop_limit_chosen_))
        t += " The limits you haven't typed are from the last live quotes.";
    if (estimate_note_->text() != t) estimate_note_->setText(t);
}

void BracketTicket::estimate_tick() {
    follow_strikes();
    if (!plan_.option || !plan_.contract.valid() || sending()) return;
    const auto s = estimate_inputs();
    if (s.ok() != std::isfinite(iv_)) option_quote_moved();  // the quotes stopped being live, or are again
    else if (!s.ok()) show_estimate_note(s);                 // the quote's age
}

orders::BracketDraft BracketTicket::draft() const {
    return bracket_draft(plan_, broker_, account_, in_, core_->contract(), option_core_->contract());
}

void BracketTicket::quote_moved() {
    // A market entry is drawn, and its risk counted, at the market now; an option bracket's entry at the underlying now. Its
    // estimates are from the underlying's bid and ask, which move without a trade.
    if (!sending() && (plan_.entry_type == OrderType::Market || plan_.option)) {
        const double m = plan_.option ? underlying_now() : market();
        bool moved = std::isfinite(m) && std::abs(m - plan_.reference) > 1e-12;
        if (moved) plan_.reference = m;
        if (plan_.option) {
            const double before = iv_;
            refresh_estimates();
            load_quote_boxes();
            moved |= std::isfinite(before) != std::isfinite(iv_) || std::abs(before - iv_) > 1e-12;
        }
        if (moved) {
            refresh_summary();
            Q_EMIT changed();
        }
    }
    revalidate();
}

void BracketTicket::snap_all() {
    if (plan_.option) {
        plan_.target = market::snap_trigger(plan_.target);
        plan_.stop = market::snap_trigger(plan_.stop);
        const auto& ol = option_ladder();
        plan_.option_limit = snap_price(plan_.option_limit, ol);
        plan_.target_exit_limit = snap_price(plan_.target_exit_limit, ol);
        plan_.stop_exit_limit = snap_price(plan_.stop_exit_limit, ol);
        return;
    }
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
    shares_->setChecked(!plan_.option);
    options_->setChecked(plan_.option);
    qty_->setValue(int(std::lround(plan_.quantity)));
    if (plan_.option) {
        // The levels on the trigger grid; the option's prices on its ladder.
        const double e = plan_.reference;
        const int dec = decimals_for(std::isfinite(e) ? e : 1);
        const double step = market::trigger_increment(std::isfinite(e) ? e : 1);
        for (auto* b : {target_, stop_}) {
            b->setDecimals(dec);
            b->setSingleStep(step);
        }
        target_->setValue(std::isfinite(plan_.target) ? plan_.target : 0);
        stop_->setValue(std::isfinite(plan_.stop) ? plan_.stop : 0);
        const bool up = plan_.side == Side::Buy;
        target_label_->setText(in_.symbol() + (up ? QString::fromUtf8(" ≥") : QString::fromUtf8(" ≤")));
        stop_label_->setText(in_.symbol() + (up ? QString::fromUtf8(" ≤") : QString::fromUtf8(" ≥")));
        const double op = std::isfinite(plan_.option_entry_price()) ? plan_.option_entry_price() : std::isfinite(plan_.option_limit) ? plan_.option_limit : 1;
        const double ostep = option_ladder().tiers.isEmpty() ? fallback_increment(op) : option_ladder().increment_at(op);
        for (auto* b : {option_limit_, target_exit_limit_, stop_exit_limit_}) {
            b->setDecimals(decimals_for(op));
            b->setSingleStep(ostep);
        }
        const bool market_entry = plan_.option_entry_type == OrderType::Market;
        option_entry_type_->setCurrentIndex(option_entry_type_->findData(int(market_entry ? OrderType::Market : OrderType::Limit)));
        option_limit_->setEnabled(!market_entry);
        option_limit_->setSpecialValueText(market_entry ? QString::fromUtf8("—") : QString());  // no ask: a dash, not 0.00
        option_limit_->setToolTip(market_entry ? QString("A market entry buys at the ask when it arrives. The ask now is shown.") : QString());
        const double shown = market_entry ? plan_.option_ask : plan_.option_limit;
        option_limit_->setValue(std::isfinite(shown) ? shown : 0);
        target_exit_limit_->setValue(std::isfinite(plan_.target_exit_limit) ? plan_.target_exit_limit : 0);
        stop_exit_limit_->setValue(std::isfinite(plan_.stop_exit_limit) ? plan_.stop_exit_limit : 0);
        method_->setCurrentIndex(method_->findData(int(plan_.method)));
        rth_->setChecked(plan_.regular_hours_only);
        exit_type_->setCurrentIndex(exit_type_->findData(int(plan_.exit_type)));
        auto est = [](double v) { return std::isfinite(v) ? QString::fromUtf8("≈ ") + fmt::price(v, 2) : QString(); };
        target_delta_->setText(est(plan_.target_estimate));
        stop_delta_->setText(est(plan_.stop_estimate));
        const bool limits = plan_.exit_type == OrderType::Limit;
        for (QWidget* w : std::initializer_list<QWidget*>{target_exit_label_, target_exit_limit_, stop_exit_label_, stop_exit_limit_})
            w->setVisible(limits);
        loading_ = false;
        refresh_summary();
        return;
    }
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
        return fmt::number_signed(d, dec);
    };
    target_delta_->setText(delta(plan_.target));
    stop_delta_->setText(delta(plan_.stop));
    loading_ = false;
    refresh_summary();
}

void BracketTicket::read_boxes() {
    plan_.quantity = qty_->value();
    if (plan_.option) {
        plan_.target = target_->value();
        plan_.stop = stop_->value();
        return;
    }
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
    if (plan_.option) {
        // B10: the other direction is the other right (a put for a sell bracket) at the same strike, and the levels go to the
        // other side of the underlying at the same distances.
        const double e = plan_.reference;
        plan_.side = side;
        if (std::isfinite(e)) {
            if (std::isfinite(plan_.target)) plan_.target = market::snap_trigger(2 * e - plan_.target);
            if (std::isfinite(plan_.stop)) plan_.stop = market::snap_trigger(2 * e - plan_.stop);
        }
        choose_contract();
        load_boxes();
        revalidate();
        Q_EMIT changed();
        return;
    }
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
    if (plan_.option) {
        // B10: the exits' lines are their levels on the trigger grid; the entry's line has no grip (its price is the option's).
        const double p = market::snap_trigger(price);
        if (ref == kDraftTargetRef) {
            if (std::abs(p - plan_.target) < 1e-12) return;
            plan_.target = p;
        } else if (ref == kDraftStopRef) {
            if (std::abs(p - plan_.stop) < 1e-12) return;
            plan_.stop = p;
        } else {
            return;
        }
        refresh_estimates();
        load_boxes();
        revalidate();
        Q_EMIT changed();
        return;
    }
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
    if (plan_.option) {
        // Per contract unit × multiplier × contracts: the cost at the limit (≈ at the ask for a market entry), and "≈" the
        // loss and gain at the estimates.
        const double units = plan_.quantity * plan_.multiplier;
        QStringList parts;
        if (const double paid = plan_.option_entry_price(); std::isfinite(paid))
            parts << (plan_.option_entry_type == OrderType::Market ? QString::fromUtf8("≈ Cost ") : QString("Cost ")) + fmt::money(paid * units, in_.currency);
        const double risk = plan_.risk() * units, reward = plan_.reward() * units;
        if (std::isfinite(risk)) parts << QString::fromUtf8("≈ Risk ") + fmt::money(std::max(0.0, risk), in_.currency);
        if (std::isfinite(reward)) parts << QString::fromUtf8("≈ Reward ") + fmt::money(std::max(0.0, reward), in_.currency);
        if (std::isfinite(risk) && std::isfinite(reward) && risk > 1e-9 && reward > 0)
            parts << QString::fromUtf8("Ratio 1 : ") + fmt::number(reward / risk, 1);
        risk_->setText(parts.join(QString::fromUtf8(" · ")));
        return;
    }
    const double risk = plan_.risk() * plan_.quantity, reward = plan_.reward() * plan_.quantity;
    if (!std::isfinite(risk) || !std::isfinite(reward)) {
        risk_->setText({});
        return;
    }
    QString t = "Risk " + fmt::money(risk, in_.currency) + QString::fromUtf8(" · Reward ") + fmt::money(reward, in_.currency);
    if (risk > 1e-9 && reward > 0) t += QString::fromUtf8(" · Ratio 1 : ") + fmt::number(reward / risk, 1);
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
        text->setStyleSheet(QString("color: %1;").arg(order_tones(palette()).warn.name()));
        acks_layout_->addWidget(text);
        text->setParent(body_);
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
    else if (plan_.option && chain_ && !plan_.contract.valid())
        status_->setText(!chain_->status().isEmpty() ? chain_->status() : QString("Pick an expiry and a strike."));
    else if (plan_.option && option_core_->finding()) status_->setText("Finding the option at the broker…");
    else if (plan_.option && !option_core_->contract_message().isEmpty()) status_->setText(option_core_->contract_message());
    else status_->setText(blocked ? OrderFormCore::not_ready_text(issues_, acks_) : QString("Ready: review the three orders."));
    // The notices as the single order form shows them: below the status, never blocking.
    QStringList notes;
    for (const auto& i : issues_)
        if (i.level == orders::Issue::Notice) notes << QString::fromUtf8("ⓘ ") + i.text;
    if (!plan_.option && entry_marketable(plan_, market()) && plan_.entry_type == OrderType::Limit)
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

bool BracketTicket::commit_typed() {
    // Text typed and not yet committed (a button need not take the focus): taken now, or refused, never sent as the old value.
    bool ok = true;
    for (auto* b : findChildren<QAbstractSpinBox*>()) {
        if (!b->isEnabled() || b->isHidden()) continue;
        const auto* d = qobject_cast<QDoubleSpinBox*>(b);
        if (!d || d->cleanText() != d->textFromValue(d->value())) {  // an empty box with no value is no edit
            QString text = b->text();
            int pos = 0;
            ok = b->validate(text, pos) == QValidator::Acceptable && ok;
            b->interpretText();
        }
        if (b->property(kRetyped).toBool()) Q_EMIT b->editingFinished();
    }
    return ok;
}

void BracketTicket::review() {
    if (!svc_ || dialog_) return;
    if (!commit_typed()) {
        status_->setText("A quantity, price or level as typed isn't valid, so nothing was sent. Check it and press again.");
        return;
    }
    load_boxes();  // a box with focus isn't moved by the quotes: it shows what is confirmed
    QVector<orders::Issue> issues;
    const auto c = svc_->confirm_bracket(draft(), acks_, &issues);
    if (!c) {
        issues_ = issues;
        status_->setText(OrderFormCore::not_ready_text(issues, acks_));
        return;
    }
    // What is confirmed is what is sent: `c` is kept as it is; the ticket and the lines may not change it.
    orders::BracketConfirmation shown = *c;
    shown.expires_at = confirm_deadline(*svc_, c->expires_at);
    BracketConfirmDetails details;
    const auto& legs = c->legs;
    if (plan_.option) {
        details = option_bracket_confirm_details(ctx_, *c, issues, in_, svc_->quote(plan_.contract), estimate_inputs(), in_.currency,
                                                 clock ? clock() : now_ms());
    } else {
        details.broker_name = broker_;
        if (ctx_.brokers)
            if (const auto* e = ctx_.brokers->entry(broker_)) details.broker_name = e->name;
        const double qty = legs[0].quantity;
        double entry = legs[0].type == OrderType::Market ? plan_.reference : legs[0].type == OrderType::Stop ? legs[0].stop_price : legs[0].limit_price;
        if (legs[0].type == OrderType::Market)
            if (const auto est = svc_->estimate_price(in_, legs[0].side)) entry = *est;
        const double dir = legs[0].side == Side::Buy ? 1.0 : -1.0;
        if (std::isfinite(entry)) {
            details.cost = (legs[0].type == OrderType::Market ? QString::fromUtf8("≈ ") : QString()) + fmt::money(qty * entry, in_.currency);
            details.max_loss = fmt::money_signed((legs[2].stop_price - entry) * dir * qty, in_.currency);
            details.gain = fmt::money_signed((legs[1].limit_price - entry) * dir * qty, in_.currency);
        }
        if (const auto q = svc_->quote(in_); q && (std::isfinite(q->bid) || std::isfinite(q->ask)))
            details.quote_now = QString("bid %1 · ask %2").arg(fmt::price(q->bid), fmt::price(q->ask));
        for (const auto& i : issues)
            if (i.level == orders::Issue::Notice && (i.code.endsWith("price.through") || i.code.endsWith("stop.quote") || i.code == "bracket.cancel_all" ||
                                                     (i.code.endsWith("spread") && i.highlight)))
                details.cautions << i.text;
        if (legs[0].type == OrderType::Limit && entry_marketable(plan_, market_for(legs[0].side)))
            details.cautions << QString("The entry at %1 is at or through the market (%2): it fills at once.")
                                    .arg(fmt::price(legs[0].limit_price), fmt::price(market_for(legs[0].side)));
        if (legs[2].type == OrderType::Stop)
            details.cautions << QString("A stop becomes a market order when touched and can fill %1 %2 in a fast market.")
                                    .arg(legs[2].side == Side::Sell ? "below" : "above", fmt::price(legs[2].stop_price));
        if (legs[2].type == OrderType::StopLimit) {
            details.cautions << "A stop-limit may not fill if the price gaps through its limit. The position then has no stop.";
            if (!details.max_loss.isEmpty()) details.max_loss += " (if it fills at its stop)";
        }
    }
    QPointer<BracketTicket> self(this);
    QPointer<BracketConfirmDialog> dlg(new BracketConfirmDialog(shown, details, now_ms, window()));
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
    if (plan_.option) option_quote_moved();  // the option's quote froze while the dialog was open: the ask and mid now
    if (std::exchange(chain_stale_, false)) {  // the chain changed meanwhile: its lists now (the contract kept while listed)
        load_expiries();
        load_strikes();
    }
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
