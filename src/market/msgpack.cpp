// SPDX-License-Identifier: Apache-2.0
#include "market/msgpack.hpp"

#include <QDateTime>
#include <QTimeZone>

#include <cstring>

namespace swa::market::msgpack {
namespace {

class Reader {
public:
    Reader(const char* p, int n) : p_(reinterpret_cast<const unsigned char*>(p)), n_(n) {}
    bool need(int k) const { return pos_ + k <= n_; }
    std::uint64_t be(int k) {
        std::uint64_t v = 0;
        for (int j = 0; j < k; ++j) v = (v << 8) | p_[pos_ + j];
        pos_ += k;
        return v;
    }
    int pos() const { return pos_; }
    QString error;

    bool value(Value& out, int depth) {
        if (depth > kMaxDepth) return fail("nesting too deep");
        if (!need(1)) return fail("truncated");
        const unsigned char t = p_[pos_++];
        if (t <= 0x7f) return set_uint(out, t);
        if (t >= 0xe0) return set_int(out, std::int8_t(t));
        if ((t & 0xf0) == 0x80) return read_map(out, t & 0x0f, depth);
        if ((t & 0xf0) == 0x90) return read_array(out, t & 0x0f, depth);
        if ((t & 0xe0) == 0xa0) return read_bytes(out, Value::Type::Str, t & 0x1f);
        switch (t) {
        case 0xc0: out.type = Value::Type::Nil; return true;
        case 0xc2: out.type = Value::Type::Bool; out.b = false; return true;
        case 0xc3: out.type = Value::Type::Bool; out.b = true; return true;
        case 0xc4: case 0xc5: case 0xc6: {
            const int k = t == 0xc4 ? 1 : t == 0xc5 ? 2 : 4;
            if (!need(k)) return fail("truncated");
            return read_bytes(out, Value::Type::Bin, be(k));
        }
        case 0xc7: case 0xc8: case 0xc9: {
            const int k = t == 0xc7 ? 1 : t == 0xc8 ? 2 : 4;
            if (!need(k)) return fail("truncated");
            return read_ext(out, be(k));
        }
        case 0xca: {
            if (!need(4)) return fail("truncated");
            const std::uint32_t bits = std::uint32_t(be(4));
            float f;
            std::memcpy(&f, &bits, 4);
            out.type = Value::Type::Float;
            out.f = f;
            return true;
        }
        case 0xcb: {
            if (!need(8)) return fail("truncated");
            const std::uint64_t bits = be(8);
            double d;
            std::memcpy(&d, &bits, 8);
            out.type = Value::Type::Float;
            out.f = d;
            return true;
        }
        case 0xcc: case 0xcd: case 0xce: case 0xcf: {
            const int k = 1 << (t - 0xcc);
            if (!need(k)) return fail("truncated");
            return set_uint(out, be(k));
        }
        case 0xd0: case 0xd1: case 0xd2: case 0xd3: {
            const int k = 1 << (t - 0xd0);
            if (!need(k)) return fail("truncated");
            const std::uint64_t raw = be(k);
            std::int64_t v;
            switch (k) {
            case 1: v = std::int8_t(raw); break;
            case 2: v = std::int16_t(raw); break;
            case 4: v = std::int32_t(raw); break;
            default: v = std::int64_t(raw); break;
            }
            return set_int(out, v);
        }
        case 0xd4: return read_ext(out, 1);
        case 0xd5: return read_ext(out, 2);
        case 0xd6: return read_ext(out, 4);
        case 0xd7: return read_ext(out, 8);
        case 0xd8: return read_ext(out, 16);
        case 0xd9: case 0xda: case 0xdb: {
            const int k = t == 0xd9 ? 1 : t == 0xda ? 2 : 4;
            if (!need(k)) return fail("truncated");
            return read_bytes(out, Value::Type::Str, be(k));
        }
        case 0xdc: case 0xdd: {
            const int k = t == 0xdc ? 2 : 4;
            if (!need(k)) return fail("truncated");
            return read_array(out, be(k), depth);
        }
        case 0xde: case 0xdf: {
            const int k = t == 0xde ? 2 : 4;
            if (!need(k)) return fail("truncated");
            return read_map(out, be(k), depth);
        }
        default: return fail(QString("unknown format byte 0x%1").arg(int(t), 2, 16, QChar('0')));  // 0xc1 is never used
        }
    }

private:
    bool fail(const QString& e) {
        if (error.isEmpty()) error = e;
        return false;
    }
    static bool set_uint(Value& out, std::uint64_t v) {
        out.type = Value::Type::UInt;
        out.u = v;
        out.i = std::int64_t(v);
        return true;
    }
    static bool set_int(Value& out, std::int64_t v) {
        out.type = Value::Type::Int;
        out.i = v;
        return true;
    }
    bool read_bytes(Value& out, Value::Type type, std::uint64_t len) {
        if (len > std::uint64_t(n_ - pos_)) return fail("truncated");
        out.type = type;
        out.bytes = QByteArray(reinterpret_cast<const char*>(p_ + pos_), int(len));
        pos_ += int(len);
        return true;
    }
    bool read_array(Value& out, std::uint64_t count, int depth) {
        if (count > std::uint64_t(n_ - pos_)) return fail("truncated");  // each element needs >= 1 byte
        out.type = Value::Type::Array;
        out.array.resize(std::size_t(count));
        for (auto& v : out.array)
            if (!value(v, depth + 1)) return false;
        return true;
    }
    bool read_map(Value& out, std::uint64_t count, int depth) {
        if (count * 2 > std::uint64_t(n_ - pos_)) return fail("truncated");
        out.type = Value::Type::Map;
        out.map.resize(std::size_t(count) * 2);
        for (auto& v : out.map)
            if (!value(v, depth + 1)) return false;
        return true;
    }
    bool read_ext(Value& out, std::uint64_t len) {
        if (!need(1)) return fail("truncated");
        const std::int8_t type = std::int8_t(p_[pos_++]);
        if (len > std::uint64_t(n_ - pos_)) return fail("truncated");
        if (type == -1) {  // timestamp
            out.type = Value::Type::Timestamp;
            if (len == 4) {
                out.i = std::int64_t(be(4));
                out.nsec = 0;
            } else if (len == 8) {
                const std::uint64_t v = be(8);
                out.nsec = std::uint32_t(v >> 34);
                out.i = std::int64_t(v & 0x3ffffffffULL);
            } else if (len == 12) {
                out.nsec = std::uint32_t(be(4));
                out.i = std::int64_t(be(8));
            } else {
                return fail("bad timestamp length");
            }
            if (out.nsec > 999999999u) return fail("bad timestamp nanoseconds");
            return true;
        }
        out.type = Value::Type::Ext;
        out.ext_type = type;
        out.bytes = QByteArray(reinterpret_cast<const char*>(p_ + pos_), int(len));
        pos_ += int(len);
        return true;
    }

    const unsigned char* p_;
    int n_;
    int pos_{0};
};

}  // namespace

const Value* Value::find(const char* key) const { return find(QByteArray::fromRawData(key, int(std::strlen(key)))); }

const Value* Value::find(const QByteArray& key) const {
    if (type != Type::Map) return nullptr;
    for (std::size_t k = 0; k + 1 < map.size(); k += 2)
        if (map[k].type == Type::Str && map[k].bytes == key) return &map[k + 1];
    return nullptr;
}

double Value::to_double(double fallback) const {
    switch (type) {
    case Type::Float: return f;
    case Type::Int: return double(i);
    case Type::UInt: return double(u);
    default: return fallback;
    }
}

std::int64_t Value::to_int(std::int64_t fallback) const {
    switch (type) {
    case Type::Int: return i;
    case Type::UInt: return std::int64_t(u);
    case Type::Float: return std::int64_t(f);
    default: return fallback;
    }
}

QString Value::to_string() const { return type == Type::Str ? QString::fromUtf8(bytes) : QString(); }

std::int64_t Value::to_millis() const {
    if (type == Type::Timestamp) return i * 1000 + nsec / 1000000;
    if (type == Type::Str) return rfc3339_millis(bytes);
    return 0;
}

std::int64_t rfc3339_millis(const QByteArray& s) {
    // yyyy-MM-ddTHH:mm:ss[.fraction](Z|+hh:mm|-hh:mm)
    if (s.size() < 19 || s[4] != '-' || s[7] != '-' || (s[10] != 'T' && s[10] != ' ') || s[13] != ':' || s[16] != ':') return 0;
    auto num = [&](int at, int len, bool& ok) {
        int v = 0;
        for (int k = 0; k < len; ++k) {
            const char c = s[at + k];
            if (c < '0' || c > '9') {
                ok = false;
                return 0;
            }
            v = v * 10 + (c - '0');
        }
        return v;
    };
    bool ok = true;
    const int y = num(0, 4, ok), mo = num(5, 2, ok), d = num(8, 2, ok), h = num(11, 2, ok), mi = num(14, 2, ok), se = num(17, 2, ok);
    if (!ok) return 0;
    int pos = 19, ms = 0;
    if (pos < s.size() && s[pos] == '.') {
        ++pos;
        int digits = 0;
        while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') {
            if (digits < 3) ms = ms * 10 + (s[pos] - '0');
            ++digits;
            ++pos;
        }
        for (int k = digits; k < 3; ++k) ms *= 10;
    }
    int offset_min = 0;
    if (pos < s.size() && (s[pos] == '+' || s[pos] == '-') && pos + 6 <= s.size()) {
        const int sign = s[pos] == '-' ? -1 : 1;
        const int oh = num(pos + 1, 2, ok), om = num(pos + 4, 2, ok);
        if (!ok) return 0;
        offset_min = sign * (oh * 60 + om);
    }
    const QDate date(y, mo, d);
    const QTime time(h, mi, se);
    if (!date.isValid() || !time.isValid()) return 0;
    return QDateTime(date, time, QTimeZone::UTC).toMSecsSinceEpoch() + ms - std::int64_t(offset_min) * 60000;
}

DecodeResult decode(const QByteArray& data) {
    DecodeResult r;
    Reader rd(data.constData(), int(data.size()));
    Value v;
    if (rd.value(v, 0)) {
        r.value = std::move(v);
        r.consumed = rd.pos();
    } else {
        r.error = rd.error.isEmpty() ? QString("malformed") : rd.error;
    }
    return r;
}

// ================================================================ writer
void Writer::be(std::uint64_t v, int n) {
    for (int k = n - 1; k >= 0; --k) out_.append(char((v >> (8 * k)) & 0xff));
}

Writer& Writer::nil() {
    out_.append(char(0xc0));
    return *this;
}

Writer& Writer::boolean(bool v) {
    out_.append(char(v ? 0xc3 : 0xc2));
    return *this;
}

Writer& Writer::integer(std::int64_t v) {
    if (v >= 0) {
        if (v <= 0x7f) out_.append(char(v));
        else if (v <= 0xff) { out_.append(char(0xcc)); be(std::uint64_t(v), 1); }
        else if (v <= 0xffff) { out_.append(char(0xcd)); be(std::uint64_t(v), 2); }
        else if (v <= 0xffffffffLL) { out_.append(char(0xce)); be(std::uint64_t(v), 4); }
        else { out_.append(char(0xcf)); be(std::uint64_t(v), 8); }
    } else {
        if (v >= -32) out_.append(char(std::int8_t(v)));
        else if (v >= -128) { out_.append(char(0xd0)); be(std::uint64_t(v), 1); }
        else if (v >= -32768) { out_.append(char(0xd1)); be(std::uint64_t(v), 2); }
        else if (v >= -2147483648LL) { out_.append(char(0xd2)); be(std::uint64_t(v), 4); }
        else { out_.append(char(0xd3)); be(std::uint64_t(v), 8); }
    }
    return *this;
}

Writer& Writer::number(double v) {
    std::uint64_t bits;
    std::memcpy(&bits, &v, 8);
    out_.append(char(0xcb));
    be(bits, 8);
    return *this;
}

Writer& Writer::str(const QByteArray& s) {
    const auto n = std::uint64_t(s.size());
    if (n <= 31) out_.append(char(0xa0 | n));
    else if (n <= 0xff) { out_.append(char(0xd9)); be(n, 1); }
    else if (n <= 0xffff) { out_.append(char(0xda)); be(n, 2); }
    else { out_.append(char(0xdb)); be(n, 4); }
    out_ += s;
    return *this;
}

Writer& Writer::bin(const QByteArray& b) {
    const auto n = std::uint64_t(b.size());
    if (n <= 0xff) { out_.append(char(0xc4)); be(n, 1); }
    else if (n <= 0xffff) { out_.append(char(0xc5)); be(n, 2); }
    else { out_.append(char(0xc6)); be(n, 4); }
    out_ += b;
    return *this;
}

Writer& Writer::array(std::uint32_t n) {
    if (n <= 15) out_.append(char(0x90 | n));
    else if (n <= 0xffff) { out_.append(char(0xdc)); be(n, 2); }
    else { out_.append(char(0xdd)); be(n, 4); }
    return *this;
}

Writer& Writer::map(std::uint32_t n) {
    if (n <= 15) out_.append(char(0x80 | n));
    else if (n <= 0xffff) { out_.append(char(0xde)); be(n, 2); }
    else { out_.append(char(0xdf)); be(n, 4); }
    return *this;
}

Writer& Writer::timestamp(std::int64_t sec, std::uint32_t nsec) {
    if (nsec == 0 && sec >= 0 && sec <= 0xffffffffLL) {
        out_.append(char(0xd6));
        out_.append(char(-1));
        be(std::uint64_t(sec), 4);
    } else if (sec >= 0 && sec < (1LL << 34)) {
        out_.append(char(0xd7));
        out_.append(char(-1));
        be((std::uint64_t(nsec) << 34) | std::uint64_t(sec), 8);
    } else {
        out_.append(char(0xc7));
        out_.append(char(12));
        out_.append(char(-1));
        be(nsec, 4);
        be(std::uint64_t(sec), 8);
    }
    return *this;
}

Writer& Writer::ext(std::int8_t type, const QByteArray& payload) {
    const auto n = std::uint64_t(payload.size());
    switch (n) {
    case 1: out_.append(char(0xd4)); break;
    case 2: out_.append(char(0xd5)); break;
    case 4: out_.append(char(0xd6)); break;
    case 8: out_.append(char(0xd7)); break;
    case 16: out_.append(char(0xd8)); break;
    default:
        if (n <= 0xff) { out_.append(char(0xc7)); be(n, 1); }
        else if (n <= 0xffff) { out_.append(char(0xc8)); be(n, 2); }
        else { out_.append(char(0xc9)); be(n, 4); }
    }
    out_.append(char(type));
    out_ += payload;
    return *this;
}

}  // namespace swa::market::msgpack
