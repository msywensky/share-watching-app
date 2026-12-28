// SPDX-License-Identifier: Apache-2.0
#include "history/transforms.hpp"

#include <algorithm>
#include <cmath>

#include "history/history.hpp"

namespace swa::history {

QVector<BarRec> heikin_ashi(const QVector<BarRec>& bars) {
    QVector<BarRec> out;
    out.reserve(bars.size());
    double prev_o = 0, prev_c = 0;
    bool first = true;
    for (int i = 0; i < bars.size(); ++i) {
        const auto& b = bars[i];
        if (is_placeholder(b)) {
            out.push_back(b);  // a slot without data keeps its place; the recurrence carries on after it
            continue;
        }
        BarRec h = b;
        if (!std::isfinite(h.vw)) h.vw = typical_price(b);  // VWAP is of the prices traded, not the smoothed ones
        h.c = (b.o + b.h + b.l + b.c) / 4.0;
        h.o = first ? (b.o + b.c) / 2.0 : (prev_o + prev_c) / 2.0;
        first = false;
        h.h = std::max({b.h, h.o, h.c});
        h.l = std::min({b.l, h.o, h.c});
        prev_o = h.o;
        prev_c = h.c;
        out.push_back(h);
    }
    return out;
}

double atr_of(const QVector<BarRec>& bars, int n) {
    if (bars.size() < 2 || n < 1) return kNaN;
    double atr = 0;
    int count = 0;
    for (int i = 0; i < bars.size(); ++i) {
        const auto& b = bars[i];
        double tr = b.h - b.l;
        if (i > 0) tr = std::max({tr, std::fabs(b.h - bars[i - 1].c), std::fabs(b.l - bars[i - 1].c)});
        if (count < n) {
            atr += tr;
            if (++count == n) atr /= n;
        } else {
            atr = (atr * (n - 1) + tr) / n;
        }
    }
    return count >= n ? atr : kNaN;
}

QVector<BarRec> renko(const QVector<BarRec>& with_holes, const RenkoOptions& opt, double* box_used) {
    // Bricks have no time axis: slots without data are left out.
    QVector<BarRec> bars;
    bars.reserve(with_holes.size());
    for (const auto& b : with_holes)
        if (!is_placeholder(b)) bars.push_back(b);
    QVector<BarRec> out;
    if (bars.isEmpty()) return out;
    double box = opt.box;
    if (!(box > 0)) box = atr_of(bars, opt.atr_length);
    if (!(box > 0)) {
        const double p = bars.front().c;
        box = std::max(std::fabs(p) * 0.01, 1e-9);
    }
    if (box_used) *box_used = box;
    double base = std::floor(bars.front().c / box) * box;  // last brick close
    int dir = 0;
    Millis start = bars.front().t;
    double hi = bars.front().h, lo = bars.front().l, vol = 0;
    auto emit_brick = [&](double o, double c, Millis t_end) {
        BarRec r;
        r.t = start;
        r.t_end = t_end;
        r.o = o;
        r.c = c;
        r.h = std::max(o, c);
        r.l = std::min(o, c);
        r.v = vol;
        r.status = 0;
        out.push_back(r);
        start = t_end;
        vol = 0;
        hi = -INFINITY;
        lo = INFINITY;
    };
    for (const auto& b : bars) {
        if (std::isfinite(b.v)) vol += b.v;
        hi = std::max(hi, b.h);
        lo = std::min(lo, b.l);
        const double up_px = opt.use_high_low ? b.h : b.c;
        const double dn_px = opt.use_high_low ? b.l : b.c;
        // Up bricks: continuation needs one box; reversal needs two.
        for (;;) {
            const double up_need = dir >= 0 ? base + box : base + 2 * box;
            const double dn_need = dir <= 0 ? base - box : base - 2 * box;
            if (up_px >= up_need) {
                const double o = dir >= 0 ? base : base + box;
                emit_brick(o, o + box, b.t_end);
                base = o + box;
                dir = 1;
                continue;
            }
            if (dn_px <= dn_need) {
                const double o = dir <= 0 ? base : base - box;
                emit_brick(o, o - box, b.t_end);
                base = o - box;
                dir = -1;
                continue;
            }
            break;
        }
    }
    return out;
}

QVector<BarRec> kagi(const QVector<BarRec>& with_holes, const KagiOptions& opt) {
    QVector<BarRec> bars;
    bars.reserve(with_holes.size());
    for (const auto& b : with_holes)
        if (!is_placeholder(b)) bars.push_back(b);
    QVector<BarRec> out;
    if (bars.isEmpty()) return out;
    double start_px = bars.front().c;
    double extreme = start_px;
    int dir = 0;  // 1 up, -1 down
    Millis seg_start = bars.front().t, ext_time = bars.front().t_end;
    double last_high = -INFINITY, last_low = INFINITY;
    bool yang = false;
    double vol = 0;
    auto rev = [&](double px) { return opt.reversal > 0 ? opt.reversal : std::fabs(px) * opt.reversal_pct / 100.0; };
    for (const auto& b : bars) {
        const double px = b.c;
        if (std::isfinite(b.v)) vol += b.v;
        if (dir == 0) {
            if (std::fabs(px - start_px) >= rev(start_px)) {
                dir = px > start_px ? 1 : -1;
                extreme = px;
                ext_time = b.t_end;
            }
            continue;
        }
        if ((dir > 0 && px > extreme) || (dir < 0 && px < extreme)) {
            extreme = px;
            ext_time = b.t_end;
            continue;
        }
        if (std::fabs(extreme - px) >= rev(extreme)) {
            // Close the current segment at the extreme; a new segment starts in the other direction.
            BarRec s;
            s.t = seg_start;
            s.t_end = ext_time;
            s.o = start_px;
            s.c = extreme;
            s.h = std::max(start_px, extreme);
            s.l = std::min(start_px, extreme);
            // Yang (thick) after breaking the previous shoulder; yin (thin) after breaking the previous waist.
            if (dir > 0) {
                if (std::isfinite(last_high) && extreme > last_high) yang = true;
                last_high = extreme;
            } else {
                if (std::isfinite(last_low) && extreme < last_low) yang = false;
                last_low = extreme;
            }
            s.status = yang ? 4 : 0;
            s.v = vol;
            vol = 0;
            out.push_back(s);
            start_px = extreme;
            seg_start = ext_time;
            dir = -dir;
            extreme = px;
            ext_time = b.t_end;
        }
    }
    if (dir != 0) {
        BarRec s;
        s.t = seg_start;
        s.t_end = ext_time;
        s.o = start_px;
        s.c = extreme;
        s.h = std::max(start_px, extreme);
        s.l = std::min(start_px, extreme);
        s.status = (yang ? 4 : 0) | 1;  // last segment is provisional
        s.v = vol;
        out.push_back(s);
    }
    return out;
}

}  // namespace swa::history
