// SPDX-License-Identifier: Apache-2.0
#include "market/nasdaq.hpp"

#include <QDebug>
#include <QStringList>

#include "market/symbology.hpp"

namespace swa::market {
namespace {

struct Table {
    QStringList header;
    QVector<QStringList> rows;
};

Table split(const QByteArray& text) {
    Table t;
    const QStringList lines = QString::fromUtf8(text).split('\n');
    for (QString line : lines) {
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith("File Creation Time", Qt::CaseInsensitive)) continue;
        const QStringList cols = line.split('|');
        if (t.header.isEmpty()) t.header = cols;
        else t.rows.push_back(cols);
    }
    return t;
}

int column(const QStringList& header, const QString& name) {
    for (int i = 0; i < header.size(); ++i)
        if (header[i].trimmed().compare(name, Qt::CaseInsensitive) == 0) return i;
    return -1;
}

}  // namespace

QString other_listed_exchange(const QString& code) {
    if (code == "A") return "NYSE American";
    if (code == "N") return "NYSE";
    if (code == "P") return "NYSE Arca";
    if (code == "Z") return "Cboe BZX";
    if (code == "V") return "IEX";
    return code;
}

NasdaqParse parse_nasdaq_listed(const QByteArray& text) {
    NasdaqParse p;
    const Table t = split(text);
    const int sym = column(t.header, "Symbol"), name = column(t.header, "Security Name"),
              test = column(t.header, "Test Issue"), etf = column(t.header, "ETF");
    if (sym < 0 || name < 0) return p;
    p.ok = true;
    for (const auto& r : t.rows) {
        if (r.size() <= std::max({sym, name, test, etf})) continue;
        if (test >= 0 && r[test].trimmed() == "Y") {
            ++p.skipped_test;
            continue;
        }
        const auto c = symbology::classify_nasdaq(r[sym], symbology::NasdaqColumn::Act);
        if (!c.canonical) {
            ++p.skipped_kind;
            continue;
        }
        Instrument in;
        in.code = *c.canonical;
        in.name = r[name].trimmed();
        in.kind = etf >= 0 && r[etf].trimmed() == "Y" ? InstrumentKind::Etf : InstrumentKind::Stock;
        in.primary_exchange = "NASDAQ";
        in.exchange = "US";
        p.instruments.push_back(in);
    }
    return p;
}

NasdaqParse parse_other_listed(const QByteArray& text) {
    NasdaqParse p;
    const Table t = split(text);
    const int cqs = column(t.header, "CQS Symbol"), name = column(t.header, "Security Name"),
              exch = column(t.header, "Exchange"), test = column(t.header, "Test Issue"), etf = column(t.header, "ETF");
    if (cqs < 0 || name < 0) return p;
    p.ok = true;
    for (const auto& r : t.rows) {
        if (r.size() <= std::max({cqs, name, exch, test, etf})) continue;
        if (test >= 0 && r[test].trimmed() == "Y") {
            ++p.skipped_test;
            continue;
        }
        const auto c = symbology::classify_nasdaq(r[cqs], symbology::NasdaqColumn::Cqs);
        if (!c.canonical) {
            ++p.skipped_kind;
            continue;
        }
        Instrument in;
        in.code = *c.canonical;
        in.name = r[name].trimmed();
        in.kind = etf >= 0 && r[etf].trimmed() == "Y" ? InstrumentKind::Etf : InstrumentKind::Stock;
        in.primary_exchange = exch >= 0 ? other_listed_exchange(r[exch].trimmed()) : QString();
        in.exchange = "US";
        p.instruments.push_back(in);
    }
    return p;
}

NasdaqSymbolSource::NasdaqSymbolSource(std::unique_ptr<HttpTransport> transport, QObject* parent)
    : QObject(parent), transport_(std::move(transport)) {}

void NasdaqSymbolSource::refresh_master(std::function<void(QVector<Instrument>)> done) {
    struct State {
        QVector<Instrument> out;
        int pending{2};
        int failed{0};
    };
    auto st = std::make_shared<State>();
    auto finish = [this, st, done] {
        if (--st->pending > 0) return;
        if (st->out.isEmpty() && fallback_) {
            qWarning().noquote() << "Nasdaq Trader symbol files unavailable: using the data provider's asset list";
            fallback_(done);
            return;
        }
        qInfo().noquote() << "Symbol master:" << st->out.size() << "US stocks and ETFs from Nasdaq Trader";
        done(st->out);
    };
    auto get = [this, st, finish](const char* url, bool listed) {
        HttpRequest rq;
        rq.url = QUrl(url);
        // The files are plain text: the transport's default "Accept: application/json" gets HTTP 406.
        rq.headers.push_back({"Accept", "text/plain, */*"});
        transport_->get(rq, [st, finish, listed, url](HttpResponse r) {
            if (r.status == 200) {
                const auto p = listed ? parse_nasdaq_listed(r.body) : parse_other_listed(r.body);
                if (p.ok) st->out += p.instruments;
                else qWarning().noquote() << "Unrecognised symbol file" << url;
            } else {
                qWarning().noquote() << "Symbol file" << url << "failed:" << (r.status ? QString("HTTP %1").arg(r.status) : r.error);
            }
            finish();
        });
    };
    get(kListedUrl, true);
    get(kOtherUrl, false);
}

}  // namespace swa::market
