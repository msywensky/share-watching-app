// SPDX-License-Identifier: Apache-2.0
// NTF data: bars, symbol metadata, data contexts and provider interfaces (NTF spec §5).
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "trading/core/ids.hpp"
#include "trading/core/json.hpp"
#include "trading/core/result.hpp"
#include "trading/core/value.hpp"
#include "trading/time/session.hpp"
#include "trading/time/timeframe.hpp"

namespace trading::data {

struct Bar {
    Timestamp time_open{0};
    Timestamp time_close{0};  // exclusive end of the bar's interval
    double open{0}, high{0}, low{0}, close{0};
    Value<double> volume;      // missing = not supplied (never 0)
    Value<std::uint64_t> trade_count;
    // The bar's volume-weighted average price from finer bars (missing: only OHLC are known), and the
    // volume-weighted variance of the price inside the bar about it.
    Value<double> vwap;
    Value<double> vwap_variance;
    // Only for a bar that is partly inside the regular session (09:00-10:00 with pre-market shown): the same
    // for its regular part. regular_volume is 0, and the others missing, when nothing traded in that part.
    Value<double> regular_volume;
    Value<double> regular_vwap;
    Value<double> regular_variance;
    bool confirmed{true};
    std::uint64_t provider_sequence{0};
    // A slot of trading time for which the provider has no data (NTF §5.1, §10.4 GapPolicy::Preserve):
    // OHLC are NaN and volume is missing, so every price source is missing on this bar and indicators
    // apply their missing-data policy (StrictWindow, SkipMissing, PauseAndEmitMissing; §9.3).
    bool missing{false};

    Result<void> validate() const;  // finite OHLC, low <= open/close <= high, time_close > time_open (missing: times only)
    static Bar missing_slot(Timestamp open, Timestamp close);
};

enum class SessionSelection : std::uint8_t { Regular, Extended };
enum class Adjustment : std::uint8_t { Raw, Split, SplitDividend };

struct SymbolInfo {
    std::string provider_id;
    std::string canonical_symbol;   // e.g. "AAPL.US"
    std::string ticker;             // e.g. "AAPL"
    std::string exchange;           // e.g. "US"
    std::string description;
    std::string type;               // "Common Stock", "ETF", "Currency", "Crypto", ...
    std::string currency;           // quoted currency as quoted (may be a minor unit, e.g. GBX)
    std::string timezone{"UTC"};
    double min_tick{0.01};
    int price_precision{2};
    double point_value{1.0};
    time::SessionSpec session_regular;   // empty = 24h
    time::SessionSpec session_extended;  // empty = same as regular

    Json to_json() const;
    static Result<SymbolInfo> from_json(const Json& j);
};

struct DataContext {
    std::string provider_id;
    std::string symbol;                    // canonical symbol of the provider
    Timeframe timeframe{Timeframe::days(1)};
    SessionSelection session{SessionSelection::Regular};
    Adjustment adjustment{Adjustment::Raw};
    std::string transform{"Standard"};     // Standard | HeikinAshi | Renko | Kagi
    std::map<std::string, std::string> transform_params;  // e.g. {"fx": "GBP"}

    Json to_json() const;
    static Result<DataContext> from_json(const Json& j);
    std::string key() const;  // canonical identity string
    friend bool operator==(const DataContext&, const DataContext&) = default;
};

struct DataRange {
    Value<Timestamp> start_inclusive;
    Value<Timestamp> end_exclusive;
    Value<std::uint64_t> max_bars;
};

enum class DataEventType : std::uint8_t { BarOpen, BarUpdate, BarClose, BarCorrection, EndOfStream, Reset };

struct DataEvent {
    DataEventType type{DataEventType::BarClose};
    Bar bar;
};

class Executor {
public:
    virtual ~Executor() = default;
    virtual void post(std::function<void()> task) = 0;
};

class IMarketDataProvider {
public:
    virtual ~IMarketDataProvider() = default;
    virtual std::string_view provider_id() const = 0;
    virtual Result<SymbolInfo> symbol_info(const DataContext& context) = 0;
    // Confirmed history for the context, oldest first. Called on an engine worker thread.
    virtual Result<std::vector<Bar>> load_bars(const DataContext& context, const DataRange& range) = 0;
    // Live events for the context. The sink may be invoked from any thread.
    virtual Result<SubscriptionId> subscribe(const DataContext& context,
                                             std::function<void(const DataEvent&)> sink) = 0;
    virtual void unsubscribe(SubscriptionId id) = 0;
};

std::string_view to_string(SessionSelection s) noexcept;
std::string_view to_string(Adjustment a) noexcept;

}  // namespace trading::data
