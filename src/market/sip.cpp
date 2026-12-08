// SPDX-License-Identifier: Apache-2.0
#include "market/sip.hpp"

#include <algorithm>
#include <string_view>

#include "hub/hub.hpp"

namespace swa::market {
namespace {

// 2 = updates, 1 = only if the trade is the bar's first (open/close of daily bars), 0 = doesn't.
struct Rule {
    char oc, hl, vol;
};
struct Row {
    char code;
    const char* tapes;
    Rule minute, daily;
};
constexpr Rule G{2, 2, 2};
// Alpaca Market Data FAQ, "How are bars aggregated?" (tapes A/B: CTS, C: UTP, O: TDDS).
constexpr Row kRows[] = {
    {' ', "AB", G, G},                       // Regular Sale
    {'@', "CO", G, G},                       // Regular Sale
    {'A', "C", G, G},                        // Acquisition
    {'B', "AB", {0, 0, 2}, {0, 0, 2}},       // Average Price Trade
    {'B', "C", G, G},                        // Bunched Trade
    {'C', "ABCO", {0, 0, 2}, {0, 0, 2}},     // Cash Sale
    {'D', "C", G, G},                        // Distribution
    {'E', "AB", G, G},                       // Automatic Execution
    {'F', "ABC", G, G},                      // Intermarket Sweep
    {'G', "C", {0, 0, 2}, {1, 2, 2}},        // Bunched Sold Trade
    {'H', "ABC", {0, 0, 2}, {0, 0, 2}},      // Price Variation Trade
    {'I', "ABCO", {0, 0, 2}, {0, 0, 2}},     // Odd Lot Trade
    {'K', "ABC", G, G},                      // Rule 127 or Rule 155
    {'L', "ABC", G, G},                      // Sold Last
    {'M', "ABC", {0, 0, 0}, {0, 0, 0}},      // Market Center Official Close
    {'N', "ABCO", {0, 0, 2}, {0, 0, 2}},     // Next Day
    {'O', "ABC", G, G},                      // Market Center Opening Trade
    {'P', "ABCO", {0, 0, 2}, {1, 2, 2}},     // Prior Reference Price
    {'Q', "ABC", {0, 0, 0}, {0, 0, 0}},      // Market Center Official Open
    {'R', "ABCO", {0, 0, 2}, {0, 0, 2}},     // Seller
    {'T', "ABCO", G, {0, 0, 2}},             // Extended Hours Trade
    {'U', "ABCO", {0, 0, 2}, {0, 0, 2}},     // Extended Trading Hours (Sold Out of Sequence)
    {'V', "ABC", {0, 0, 2}, {0, 0, 2}},      // Contingent Trade
    {'W', "CO", {0, 0, 2}, {0, 0, 2}},       // Average Price Trade
    {'X', "ABC", G, G},                      // Cross Trade
    {'Y', "C", G, G},                        // Yellow Flag Regular Trade
    {'Z', "ABC", {0, 0, 2}, {1, 2, 2}},      // Sold Out Of Sequence
    {'4', "ABC", {0, 0, 2}, {1, 2, 2}},      // Derivatively Priced
    {'5', "ABC", G, G},                      // Market Center Reopening Trade
    {'6', "ABC", G, G},                      // Market Center Closing Trade
    {'7', "ABC", {0, 0, 2}, {0, 0, 2}},      // Qualified Contingent Trade
    {'9', "ABC", {0, 0, 0}, {2, 2, 0}},      // Corrected Consolidated Close
};

const Row* find(char code, char tape) {
    const Row* any = nullptr;
    for (const auto& r : kRows) {
        if (r.code != code) continue;
        if (tape && std::string_view(r.tapes).find(tape) != std::string_view::npos) return &r;
        if (!any) any = &r;
    }
    return tape ? nullptr : any;
}

}  // namespace

std::uint8_t sip_trade_flags(QChar tape, const QStringList& conditions) {
    Rule m = G, d = G;  // the strictest rule of all conditions
    const char t = tape.isNull() ? 0 : char(tape.toUpper().toLatin1());
    for (const auto& c : conditions) {
        if (c.size() != 1) continue;
        const Row* r = find(c.at(0).toLatin1(), t);
        if (!r) continue;
        m = {std::min(m.oc, r->minute.oc), std::min(m.hl, r->minute.hl), std::min(m.vol, r->minute.vol)};
        d = {std::min(d.oc, r->daily.oc), std::min(d.hl, r->daily.hl), std::min(d.vol, r->daily.vol)};
    }
    std::uint8_t f = 0;
    if (m.oc == 2) f |= hub::TradeUpdatesLast;
    if (m.hl == 2) f |= hub::TradeUpdatesHighLow;
    if (m.vol == 2 && d.vol == 2) f |= hub::TradeUpdatesVolume;
    if (d.oc == 2) f |= hub::TradeUpdatesSessionLast;
    if (d.oc == 1) f |= hub::TradeUpdatesSessionFirst;
    if (d.hl == 2) f |= hub::TradeUpdatesSessionHighLow;
    return f;
}

}  // namespace swa::market
