// SPDX-License-Identifier: Apache-2.0
// swa_ibproto: framing for the TWS/Gateway socket protocol (docs/ib-alpaca-trading-plan.md, Phase 4;
// decision 0010). Qt Core only: no swa_* type crosses this API.
//
// Layout (observed on the wire at server version 178, decision 0009 "Step 0 results"): after the
// opening handshake every frame is a 4-byte big-endian length followed by that many bytes of
// NUL-terminated ASCII fields. An empty field means "unset"; IB also uses INT_MAX and DBL_MAX as
// unset sentinels in numeric fields.
#pragma once

#include <QByteArray>
#include <QList>
#include <QString>

#include <cfloat>
#include <climits>
#include <optional>

namespace ibproto {

inline constexpr int kUnsetInt = INT_MAX;
inline constexpr double kUnsetDouble = DBL_MAX;
// A frame larger than this is treated as a protocol error (fail closed), not buffered.
inline constexpr qsizetype kMaxFrameBytes = 16 * 1024 * 1024;

// Builds one outgoing frame. Fields are appended in order; nothing is validated here.
class FieldWriter {
public:
    FieldWriter& put_int(int v);
    FieldWriter& put_i64(qint64 v);
    FieldWriter& put_double(double v);  // shortest round-trip text; a whole number keeps ".0"
    FieldWriter& put_decimal(double v);  // a quantity: shortest text, no ".0" on whole numbers
    FieldWriter& put_bool(bool v);      // "1" / "0"
    FieldWriter& put_str(const QString& v);  // UTF-8
    FieldWriter& put_empty();                // an unset field
    FieldWriter& put_int_or_unset(int v);        // kUnsetInt is sent as an empty field
    FieldWriter& put_double_or_unset(double v);  // kUnsetDouble is sent as an empty field

    QByteArray body() const { return body_; }
    QByteArray frame() const;  // 4-byte big-endian length + body

private:
    QByteArray body_;
};

// Reads the fields of one frame body (the bytes after the length prefix). Reads never throw: a missing
// or unparsable field sets a sticky failure flag and yields a default value, so a decoder reads all its
// fields and checks failed() once.
class FieldReader {
public:
    explicit FieldReader(const QByteArray& body);

    bool failed() const { return failed_; }
    int remaining() const { return failed_ ? 0 : int(fields_.size()) - pos_; }
    bool at_end() const { return remaining() == 0; }
    void skip_rest() { pos_ = int(fields_.size()); }

    QByteArray raw();  // the next field as sent
    QString text();    // UTF-8
    int i32();         // empty reads as 0
    qint64 i64();
    double f64();
    bool boolean();    // "0", "1" or empty (false)
    std::optional<int> i32_opt();      // empty or kUnsetInt -> nullopt
    std::optional<double> f64_opt();   // empty or kUnsetDouble -> nullopt

private:
    QList<QByteArray> fields_;
    int pos_{0};
    bool failed_{false};
};

// Re-assembles frames from TCP reads of any size: split frames, several frames in one read.
class FrameDecoder {
public:
    void feed(const QByteArray& bytes);
    // The next complete frame body, or nothing if more bytes are needed or the stream has failed.
    std::optional<QByteArray> next();
    bool failed() const { return failed_; }
    QString error() const { return error_; }

private:
    QByteArray buf_;
    bool failed_{false};
    QString error_;
};

// The opening bytes the client sends: "API\0", then a length-prefixed "v<min>..<max>".
QByteArray handshake_bytes(int min_version, int max_version);
// A 4-byte big-endian length prefix followed by `body`.
QByteArray length_prefixed(const QByteArray& body);

}  // namespace ibproto
