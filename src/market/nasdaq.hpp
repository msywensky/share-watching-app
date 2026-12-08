// SPDX-License-Identifier: Apache-2.0
// swa_market: the US symbol master from Nasdaq Trader's public symbol directory
// (docs/ib-alpaca-trading-plan.md, Phase 2 item 7). Provider-neutral: IB uses it unchanged.
//
// Files (pipe-delimited, header row, "File Creation Time" footer), per the Symbol Look-Up/Directory
// Data Fields & Definitions page on nasdaqtrader.com:
//   nasdaqlisted.txt: Symbol|Security Name|Market Category|Test Issue|Financial Status|Round Lot Size|ETF|NextShares
//   otherlisted.txt:  ACT Symbol|Security Name|Exchange|CQS Symbol|ETF|Round Lot Size|Test Issue|NASDAQ Symbol
// Test issues are skipped; the ETF flag sets the kind; other-listed symbols are taken from the CQS
// column and converted by market::symbology (BRK.B stays one symbol). Preferreds, warrants, rights,
// units and when-issued lines are skipped: only common shares and share classes get a canonical form.
#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QVector>

#include <functional>
#include <memory>

#include "base/types.hpp"
#include "market/market.hpp"
#include "market/net.hpp"

namespace swa::market {

struct NasdaqParse {
    QVector<Instrument> instruments;
    int skipped_test{0}, skipped_kind{0};
    bool ok{false};  // a recognised header was found
};
NasdaqParse parse_nasdaq_listed(const QByteArray& text);
NasdaqParse parse_other_listed(const QByteArray& text);
QString other_listed_exchange(const QString& code);  // "N" -> "NYSE", "P" -> "NYSE Arca", ...

// ISymbolProvider over the two files. No remote search (the master is searched locally).
// `fallback` (e.g. Alpaca's /v2/assets) is used when neither file can be fetched.
class NasdaqSymbolSource final : public QObject, public ISymbolProvider {
    Q_OBJECT
public:
    static constexpr const char* kListedUrl = "https://www.nasdaqtrader.com/dynamic/SymDir/nasdaqlisted.txt";
    static constexpr const char* kOtherUrl = "https://www.nasdaqtrader.com/dynamic/SymDir/otherlisted.txt";
    explicit NasdaqSymbolSource(std::unique_ptr<HttpTransport> transport, QObject* parent = nullptr);
    using Fallback = std::function<void(std::function<void(QVector<Instrument>)>)>;
    void set_fallback(Fallback f) { fallback_ = std::move(f); }
    bool available() const override { return true; }
    void search(const QString&, int, std::function<void(QVector<Instrument>)> done) override { done({}); }
    void refresh_master(std::function<void(QVector<Instrument>)> done) override;

private:
    std::unique_ptr<HttpTransport> transport_;
    Fallback fallback_;
};

}  // namespace swa::market
