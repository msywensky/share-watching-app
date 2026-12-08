// SPDX-License-Identifier: Apache-2.0
// swa_market: MessagePack decoder and a small encoder (docs/ib-alpaca-trading-plan.md, "Shared
// components"), written from the public MessagePack specification (github.com/msgpack/msgpack,
// spec.md). Used by the Alpaca stock stream (MessagePack by choice) and, from Phase 3, the option
// stream (MessagePack only).
//
// Every format family is decoded: nil, bool, positive/negative fixint, uint/int 8-64, float 32/64,
// fixstr/str 8-32, bin 8-32, fixarray/array 16/32, fixmap/map 16/32, fixext/ext 8-32 and the
// timestamp extension (type -1: 32, 64 and 96 bit forms). Truncated or malformed input and nesting
// beyond kMaxDepth are refused, never read past the buffer.
#pragma once

#include <QByteArray>
#include <QString>

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace swa::market::msgpack {

struct Value {
    enum class Type : std::uint8_t { Nil, Bool, Int, UInt, Float, Str, Bin, Array, Map, Ext, Timestamp };
    Type type{Type::Nil};
    bool b{false};
    std::int64_t i{0};    // Int; Timestamp: seconds since the epoch
    std::uint64_t u{0};   // UInt
    double f{0};          // Float
    std::uint32_t nsec{0};  // Timestamp: nanoseconds within the second
    std::int8_t ext_type{0};
    QByteArray bytes;     // Str (UTF-8), Bin, Ext payload
    std::vector<Value> array;
    std::vector<Value> map;  // keys and values interleaved: map[2k] is a key, map[2k + 1] its value
    std::size_t map_size() const { return map.size() / 2; }

    bool is_nil() const { return type == Type::Nil; }
    bool is_str() const { return type == Type::Str; }
    bool is_map() const { return type == Type::Map; }
    bool is_array() const { return type == Type::Array; }
    bool is_number() const { return type == Type::Int || type == Type::UInt || type == Type::Float; }
    // Map lookup by string key; nullptr when absent or not a map.
    const Value* find(const char* key) const;
    const Value* find(const QByteArray& key) const;
    // Conversions with a fallback when the value has another type.
    double to_double(double fallback) const;
    std::int64_t to_int(std::int64_t fallback = 0) const;
    QString to_string() const;  // Str as UTF-8; empty otherwise
    // Milliseconds since the epoch: a Timestamp, or an RFC 3339 string; 0 if neither.
    std::int64_t to_millis() const;
};

inline constexpr int kMaxDepth = 64;

struct DecodeResult {
    std::optional<Value> value;
    QString error;    // empty on success
    int consumed{0};  // bytes used by the value
};
// Decodes one value from the start of `data`.
DecodeResult decode(const QByteArray& data);

// RFC 3339 / ISO 8601 UTC time with optional fractional seconds ("2026-11-27T10:00:00.123456789Z")
// to epoch milliseconds; 0 when it can't be parsed.
std::int64_t rfc3339_millis(const QByteArray& s);

// ---------------------------------------------------------------- encoder
class Writer {
public:
    Writer& nil();
    Writer& boolean(bool v);
    Writer& integer(std::int64_t v);
    Writer& number(double v);  // float 64
    Writer& str(const QByteArray& utf8);
    Writer& str(const QString& s) { return str(s.toUtf8()); }
    Writer& str(const char* s) { return str(QByteArray(s)); }
    Writer& bin(const QByteArray& b);
    Writer& array(std::uint32_t n);  // followed by n values
    Writer& map(std::uint32_t n);    // followed by n key/value pairs
    Writer& timestamp(std::int64_t sec, std::uint32_t nsec = 0);
    Writer& ext(std::int8_t type, const QByteArray& payload);
    Writer& raw(const QByteArray& b) { out_ += b; return *this; }
    const QByteArray& bytes() const { return out_; }

private:
    void be(std::uint64_t v, int n);
    QByteArray out_;
};

}  // namespace swa::market::msgpack
