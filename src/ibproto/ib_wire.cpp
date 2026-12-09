// SPDX-License-Identifier: Apache-2.0
#include "ibproto/ib_wire.hpp"

#include <QLocale>

#include <cmath>

namespace ibproto {

namespace {

// The shortest text that reads back as the same double (std::to_chars for doubles is not available on every
// supported macOS version).
QByteArray shortest(double v) {
    return QByteArray::number(v, 'g', QLocale::FloatingPointShortest);
}

QByteArray be32(quint32 v) {
    QByteArray b(4, '\0');
    b[0] = char((v >> 24) & 0xff);
    b[1] = char((v >> 16) & 0xff);
    b[2] = char((v >> 8) & 0xff);
    b[3] = char(v & 0xff);
    return b;
}

}  // namespace

QByteArray length_prefixed(const QByteArray& body) {
    return be32(quint32(body.size())) + body;
}

QByteArray handshake_bytes(int min_version, int max_version) {
    const QByteArray range = "v" + QByteArray::number(min_version) + ".." + QByteArray::number(max_version);
    return QByteArray("API\0", 4) + length_prefixed(range);
}

// ---- FieldWriter

FieldWriter& FieldWriter::put_int(int v) {
    body_ += QByteArray::number(v);
    body_.append('\0');
    return *this;
}

FieldWriter& FieldWriter::put_i64(qint64 v) {
    body_ += QByteArray::number(v);
    body_.append('\0');
    return *this;
}

FieldWriter& FieldWriter::put_double(double v) {
    QByteArray text = shortest(v);
    if (std::isfinite(v) && !text.contains('.') && !text.contains('e') && !text.contains('E')) text += ".0";
    body_ += text;
    body_.append('\0');
    return *this;
}

FieldWriter& FieldWriter::put_decimal(double v) {
    body_ += shortest(v);
    body_.append('\0');
    return *this;
}

FieldWriter& FieldWriter::put_bool(bool v) {
    body_ += v ? "1" : "0";
    body_.append('\0');
    return *this;
}

FieldWriter& FieldWriter::put_str(const QString& v) {
    body_ += v.toUtf8();
    body_.append('\0');
    return *this;
}

FieldWriter& FieldWriter::put_empty() {
    body_.append('\0');
    return *this;
}

FieldWriter& FieldWriter::put_int_or_unset(int v) {
    return v == kUnsetInt ? put_empty() : put_int(v);
}

FieldWriter& FieldWriter::put_double_or_unset(double v) {
    return v == kUnsetDouble ? put_empty() : put_double(v);
}

QByteArray FieldWriter::frame() const {
    return length_prefixed(body_);
}

// ---- FieldReader

FieldReader::FieldReader(const QByteArray& body) {
    // Every field, the last one included, ends with a NUL. Anything else is not a frame we understand.
    if (body.isEmpty() || body.back() != '\0') {
        failed_ = true;
        return;
    }
    fields_ = body.left(body.size() - 1).split('\0');
}

QByteArray FieldReader::raw() {
    if (failed_ || pos_ >= int(fields_.size())) {
        failed_ = true;
        return {};
    }
    return fields_[pos_++];
}

QString FieldReader::text() {
    return QString::fromUtf8(raw());
}

int FieldReader::i32() {
    const QByteArray f = raw();
    if (failed_ || f.isEmpty()) return 0;
    bool ok = false;
    const int v = f.toInt(&ok);
    if (!ok) failed_ = true;
    return ok ? v : 0;
}

qint64 FieldReader::i64() {
    const QByteArray f = raw();
    if (failed_ || f.isEmpty()) return 0;
    bool ok = false;
    const qint64 v = f.toLongLong(&ok);
    if (!ok) failed_ = true;
    return ok ? v : 0;
}

double FieldReader::f64() {
    const QByteArray f = raw();
    if (failed_ || f.isEmpty()) return 0;
    bool ok = false;
    const double v = f.toDouble(&ok);
    if (!ok) failed_ = true;
    return ok ? v : 0;
}

bool FieldReader::boolean() {
    const QByteArray f = raw();
    if (failed_ || f.isEmpty() || f == "0") return false;
    if (f == "1") return true;
    failed_ = true;
    return false;
}

std::optional<int> FieldReader::i32_opt() {
    const QByteArray f = raw();
    if (failed_ || f.isEmpty()) return std::nullopt;
    bool ok = false;
    const int v = f.toInt(&ok);
    if (!ok) {
        failed_ = true;
        return std::nullopt;
    }
    if (v == kUnsetInt) return std::nullopt;
    return v;
}

std::optional<double> FieldReader::f64_opt() {
    const QByteArray f = raw();
    if (failed_ || f.isEmpty()) return std::nullopt;
    bool ok = false;
    const double v = f.toDouble(&ok);
    if (!ok) {
        failed_ = true;
        return std::nullopt;
    }
    if (v == kUnsetDouble) return std::nullopt;
    return v;
}

// ---- FrameDecoder

void FrameDecoder::feed(const QByteArray& bytes) {
    if (!failed_) buf_ += bytes;
}

std::optional<QByteArray> FrameDecoder::next() {
    if (failed_ || buf_.size() < 4) return std::nullopt;
    const auto* p = reinterpret_cast<const uchar*>(buf_.constData());
    const quint32 len = (quint32(p[0]) << 24) | (quint32(p[1]) << 16) | (quint32(p[2]) << 8) | quint32(p[3]);
    if (len > quint32(kMaxFrameBytes)) {
        failed_ = true;
        error_ = QStringLiteral("frame of %1 bytes exceeds the %2 byte limit").arg(len).arg(kMaxFrameBytes);
        buf_.clear();
        return std::nullopt;
    }
    if (buf_.size() < 4 + qsizetype(len)) return std::nullopt;
    QByteArray body = buf_.mid(4, qsizetype(len));
    buf_.remove(0, 4 + qsizetype(len));
    return body;
}

}  // namespace ibproto
