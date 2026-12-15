// SPDX-License-Identifier: Apache-2.0
#include "ui/chart_trades.hpp"

#include <QDateTime>
#include <QTimeZone>

#include <algorithm>
#include <cmath>
#include <numeric>

#include "base/base.hpp"
#include "portfolio/portfolio.hpp"
#include "ui/pnl_style.hpp"

namespace swa::ui {

namespace {

constexpr double kQtyEps = 1e-9;
constexpr double kCent = 0.005;

QString ny_text(const ChartTradesEnv& env, Millis t, const QString& format) {
    const qint64 local = env.to_ny ? env.to_ny(t) : t - 5 * 3600000LL;
    return QDateTime::fromMSecsSinceEpoch(local, QTimeZone::UTC).toString(format);  // English names (C locale)
}

QString number_text(double v) {
    QString s = QString::number(v, 'f', 3);
    while (s.contains('.') && (s.endsWith('0') || s.endsWith('.'))) s.chop(1);
    return s;
}

QString paper_badge(market::PaperFlag p) {
    switch (p) {
        case market::PaperFlag::Paper: return "PAPER";
        case market::PaperFlag::Live: return "LIVE";
        default: return {};
    }
}

chart::TradeColourRole result_of(double v) {
    return v > kCent ? chart::TradeColourRole::Win : v < -kCent ? chart::TradeColourRole::Loss : chart::TradeColourRole::Scratch;
}

// Bearish: a long put or a short call (O2). Every mark of such a trade goes above the bars.
bool bearish(const trades::Trade& t) { return t.option && (t.is_long == (t.right == QChar('P'))); }

QString fees_text(const trades::Trade& t) {
    switch (t.fee_state) {
        case trades::FeeState::Estimated: return QString::fromUtf8("≈") + money_abs(t.fees);
        case trades::FeeState::Pending: return "pending";
        case trades::FeeState::NotReported: return t.fees > kCent ? money_abs(t.fees) + QString::fromUtf8(" (some not reported)") : QString::fromUtf8("—");
        default: return money_abs(t.fees);
    }
}

// What each opening leg still holds after its FIFO matches: an open trade's open quantity, per leg.
QVector<double> remaining(const trades::ChartTrade& c) {
    QVector<double> left(c.legs.size(), 0);
    for (int i = 0; i < c.legs.size(); ++i)
        if (c.legs[i].leg.opening) left[i] = c.legs[i].leg.qty;
    for (const auto& m : c.trade.matches)
        if (m.open_leg >= 0 && m.open_leg < left.size()) left[m.open_leg] -= m.qty;
    for (auto& q : left) q = std::max(0.0, q);
    return left;
}

QString leg_label(const trades::ChartTrade& c, const trades::ChartLeg& l) {
    if (l.expiry_close) return "Expired (est.)";
    if (!c.trade.option) return count(l.leg.qty);
    return number_text(c.trade.strike) + c.trade.right + QString::fromUtf8(" ×") + count(l.leg.qty) + " @ " + price(l.leg.price);
}

chart::TradeCard card_of(const trades::ChartTrade& c, const QVector<double>& left, const ChartTradesEnv& env) {
    const trades::Trade& t = c.trade;
    chart::TradeCard card;
    const QString dir = t.is_long ? "Long" : "Short";
    const QString kind = t.option ? (t.right == QChar('C') ? " call" : " put") : " stock";
    const QString state = !t.closed ? "Open" : t.expired ? "Expired (estimated)" : "Closed";
    card.title = trades::contract_label(t) + QString::fromUtf8(" · ") + dir + kind + QString::fromUtf8(" · ") + state;
    QStringList account;
    if (const QString b = paper_badge(t.paper); !b.isEmpty()) account << b;
    account << base::mask_account(t.account);
    account << (env.broker_name ? env.broker_name(t.broker) : t.broker);
    card.account = account.join(QString::fromUtf8(" · "));
    // One row per fill. A trade over several days dates each one.
    bool days = false;
    for (const auto& l : c.legs) days |= l.date.isValid() && l.date != c.legs.front().date;
    card.fill_header = QString("\tTime (ET)\tSide\tQty\tPrice");
    if (t.option) card.fill_header += "\t" + t.underlying + " at fill";
    for (const auto& l : c.legs) {
        QStringList row;
        row << (l.expiry_close ? "Expiry" : l.leg.opening ? "Entry" : "Exit");
        row << ny_text(env, l.leg.time, days ? "d MMM HH:mm:ss" : "HH:mm:ss");
        row << (l.leg.side == market::Side::Buy ? "BUY" : "SELL");
        row << count(l.leg.qty);
        row << (l.expiry_close ? price(l.leg.price) + " est." : price(l.leg.price));
        if (t.option) {
            if (l.expiry_close) row << QString::fromUtf8("—");
            else if (l.underlying_px) row << price(*l.underlying_px) + " " + l.underlying_basis;
            else if (l.date.isValid() && l.date < kUnderlyingRecordedFrom) row << QString::fromUtf8("— recorded before this version");
            else row << QString::fromUtf8("— not recorded: no fresh quote");
        }
        card.fills << row.join('\t');
    }
    const QString dot = QString::fromUtf8(" · ");
    if (t.closed) {
        card.figures << "Hold " + trades::hold_label(t.hold()) + dot + "Gross " + money(t.gross) + dot + "Fees " + fees_text(t) + dot +
                            "Net " + money(t.net);
    } else {
        // What is still open: its quantity and FIFO average (O8), and the Portfolio panel's mark and unrealised P&L (D5).
        double q = 0, cost = 0;
        for (int i = 0; i < left.size(); ++i) {
            q += left[i];
            cost += left[i] * c.legs[i].leg.price;
        }
        QString open = "Open " + count(t.open_qty) + dot + "avg " + (q > kQtyEps ? price(cost / q) : QString::fromUtf8("—"));
        if (env.now) open += dot + "held " + trades::hold_label(env.now() - t.open_time);
        card.figures << open;
        if (!t.matches.isEmpty()) card.figures << "Realised so far (gross) " + money(t.realised);
        const portfolio::PositionRow* row = env.position ? env.position(t.broker, t.account, t.symbol) : nullptr;
        const double journal = t.is_long ? t.open_qty : -t.open_qty;
        if (row && std::fabs(row->pos.qty - journal) < 1e-6) {
            const auto mark = row->last();
            const auto unreal = row->unrealised();
            card.figures << "Mark " + (mark ? price(*mark) : QString::fromUtf8("—")) + dot + "Unrealised " +
                                (unreal ? money(*unreal) : QString::fromUtf8("—")) + " (Portfolio panel)";
        } else {
            card.figures << QString::fromUtf8("Mark — · Unrealised —");
            card.notes << (row ? QString("Unrealised not shown: the Portfolio panel holds %1, the journal %2").arg(count(row->pos.qty), count(journal))
                               : QString("Unrealised not shown: the Portfolio panel has no %1 position in this account").arg(t.symbol));
        }
    }
    if (t.expired)
        card.notes << QString("Expired (estimated): closed at %1 at the regular close on %2")
                          .arg(price(t.exit), QLocale(QLocale::English).toString(t.expiry, "d MMM yyyy"));
    if (t.am_settled) card.notes << "Approximate: AM-settled, so the settlement value comes from the next morning's opening prices";
    if (t.check == trades::Trade::Check::MayBeExercised) card.notes << "Check: in the money at expiry; it may have been exercised or assigned";
    if (t.check == trades::Trade::Check::CashValueUnknown) card.notes << "Check: settled in cash, value unknown (no index close in the history cache)";
    if (t.fee_state == trades::FeeState::Pending) card.notes << "Fees pending: the broker hasn't reported a commission yet";
    if (t.fee_state == trades::FeeState::Estimated) card.notes << QString::fromUtf8("Fees estimated from the fee rate in Settings → Trading");
    if (t.multiplier_assumed) card.notes << QString("Multiplier %1 assumed").arg(number_text(t.multiplier));
    return card;
}

}  // namespace

chart::TradeOverlay chart_trades(const trades::ChartTrades& sel, const chart::TradesConfig& cfg, const ChartTradesEnv& env) {
    chart::TradeOverlay o;
    // Marks are made per trade, then put in time order below.
    for (const auto& c : sel.trades) {
        const trades::Trade& t = c.trade;
        if (t.option ? !cfg.options : !cfg.stocks) continue;
        const int ti = o.trades.size();
        const QVector<double> left = remaining(c);
        chart::OverlayTrade ot;
        ot.id = t.account_key() + "|" + t.symbol + "|" + QString::number(c.legs.isEmpty() ? 0 : c.legs.front().leg.fill_id) + "|" +
                QString::number(t.open_time);
        ot.result = result_of(t.closed ? t.net : t.realised);
        ot.option = t.option;
        ot.open = !t.closed;
        ot.card = card_of(c, left, env);
        o.trades.push_back(ot);
        QVector<int> legs(c.legs.size(), -1);
        int last_close = -1;
        for (int i = 0; i < c.legs.size(); ++i) {
            const trades::ChartLeg& l = c.legs[i];
            chart::TradeMark m;
            m.trade = ti;
            m.leg = l.index;
            if (env.intraday) {
                // The estimated close at expiry is at the regular close, the end of the session's last bar: one
                // millisecond earlier puts it in that bar rather than past the session.
                m.time = l.expiry_close ? l.leg.time - 1 : l.leg.time;
            } else {
                m.time = env.ny_time ? env.ny_time(l.date, 12 * 60) : l.leg.time;
            }
            m.price = t.option ? kNaN : l.leg.price;
            m.option = t.option;
            m.buy = l.leg.side == market::Side::Buy;
            m.opening = l.leg.opening;
            m.expiry = l.expiry_close;
            m.above = t.option ? bearish(t) : !m.buy;
            m.ring = t.option && !t.closed && l.leg.opening && left.value(i) > kQtyEps;
            m.label = leg_label(c, l);
            if (!l.expiry_close) m.filled_et = ny_text(env, l.leg.time, env.intraday ? "HH:mm" : "d MMM HH:mm");
            legs[i] = o.marks.size();
            o.marks.push_back(m);
            if (!l.leg.opening) last_close = legs[i];
        }
        if (cfg.lines)
            for (const auto& mt : t.matches)
                if (mt.open_leg >= 0 && mt.open_leg < legs.size() && mt.close_leg >= 0 && mt.close_leg < legs.size())
                    o.links.push_back({ti, legs[mt.open_leg], legs[mt.close_leg]});
        if (t.closed && last_close >= 0) {
            QString text = money(t.net);
            if (t.fee_state == trades::FeeState::Estimated) text = QString::fromUtf8("≈") + text;
            text += QString::fromUtf8(" · ") + trades::hold_label(t.hold());
            if (t.fee_state == trades::FeeState::Pending) text += QString::fromUtf8(" · fees pending");
            o.badges.push_back({ti, last_close, text, ot.result});
        }
        if (!t.option && !t.closed) {
            // The FIFO average of what is still open, from the first opening fill to the right edge (O8).
            double q = 0, cost = 0;
            Millis from = 0;
            for (int i = 0; i < c.legs.size(); ++i) {
                if (!c.legs[i].leg.opening) continue;
                if (from == 0) from = o.marks[legs[i]].time;
                q += left[i];
                cost += left[i] * c.legs[i].leg.price;
            }
            if (q > kQtyEps) o.open_lines.push_back({ti, from, cost / q});
        }
    }
    // Time order, then the indices that name marks follow the move.
    QVector<int> order(o.marks.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return o.marks[a].time < o.marks[b].time; });
    QVector<int> moved(o.marks.size());
    QVector<chart::TradeMark> sorted;
    sorted.reserve(o.marks.size());
    for (int i = 0; i < order.size(); ++i) {
        moved[order[i]] = i;
        sorted.push_back(o.marks[order[i]]);
    }
    o.marks = std::move(sorted);
    for (auto& l : o.links) {
        l.from = moved[l.from];
        l.to = moved[l.to];
    }
    for (auto& b : o.badges) b.mark = moved[b.mark];
    return o;
}

}  // namespace swa::ui
