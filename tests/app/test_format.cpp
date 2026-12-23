// SPDX-License-Identifier: Apache-2.0
// Number text for the user (decision 0021, D1; base/format.hpp and ui/format.hpp), in US English and in German.
#include "base/format.hpp"
#include "market/symbology.hpp"
#include "test_support.hpp"
#include "ui/format.hpp"

namespace {

struct WithLocale {
    QLocale before;
    explicit WithLocale(const QLocale& l) { QLocale::setDefault(l); }
    ~WithLocale() { QLocale::setDefault(before); }
};
const QLocale kUs(QLocale::English, QLocale::UnitedStates), kDe(QLocale::German, QLocale::Germany);
const QString kDash = QString::fromUtf8("—");
// German puts the currency after the number, with a no-break space.
QString de(const char* number, const char* unit = "$") { return QString::fromUtf8(number) + QChar(QChar::Nbsp) + unit; }

}  // namespace

TEST_CASE("numbers and prices follow the user's locale", "[format]") {
    SECTION("US English") {
        WithLocale l(kUs);
        CHECK(fmt::number(1234.5, 2) == "1,234.50");
        CHECK(fmt::number(-1234.6, 0) == "-1,235");
        CHECK(fmt::number_signed(1.25, 2) == "+1.25");
        CHECK(fmt::number_signed(-0.4, 2) == "-0.40");
        CHECK(fmt::number_signed(0, 2) == "+0.00");
        CHECK(fmt::number_signed(-0.001, 2) == "+0.00");
        CHECK(fmt::price(10) == "10.00");
        CHECK(fmt::price(10.505) == "10.505");
        CHECK(fmt::price(0.1234) == "0.1234");
        CHECK(fmt::price(0.25) == "0.25");
        CHECK(fmt::price(9.876543) == "9.8765");
        CHECK(fmt::price(1234.5, 3) == "1,234.500");
        CHECK(fmt::price(0.5, -1) == "0.50000");  // by its size
        CHECK(fmt::percent(0.6) == "60.0%");
        CHECK(fmt::percent(-0.125, 2) == "-12.50%");
    }
    SECTION("German") {
        WithLocale l(kDe);
        CHECK(fmt::number(1234.5, 2) == "1.234,50");
        CHECK(fmt::number_signed(-0.4, 2) == "-0,40");
        CHECK(fmt::price(10.505) == "10,505");
        CHECK(fmt::price(1234.5, 3) == "1.234,500");
        CHECK(fmt::percent(0.6) == "60,0%");
    }
}

TEST_CASE("a strike is never grouped, and names a contract in the user's locale", "[format]") {
    const market::symbology::Occ occ{"SPX", QDate(2027, 1, 15), QChar('C'), 6000.5};
    {
        WithLocale l(kUs);
        CHECK(fmt::strike(585) == "585");
        CHECK(fmt::strike(182.5) == "182.5");
        CHECK(fmt::strike(0.125) == "0.125");
        CHECK(fmt::strike(6000) == "6000");
        CHECK(market::symbology::occ_display(occ) == "SPX 15 Jan 27 6000.5 C");
    }
    WithLocale l(kDe);
    CHECK(fmt::strike(6000.5) == "6000,5");
    CHECK(market::symbology::occ_display(occ) == "SPX 15 Jan 27 6000,5 C");  // the date stays English
    CHECK(market::symbology::occ_compact(occ) == "SPX270115C06000500");      // a symbol is not display text
}

TEST_CASE("money has its currency, its sign and the locale's order", "[format]") {
    SECTION("US English") {
        WithLocale l(kUs);
        CHECK(fmt::money(1985) == "$1,985.00");
        CHECK(fmt::money(-12.5) == "-$12.50");
        CHECK(fmt::money(-0.001) == "$0.00");
        CHECK(fmt::money(50000, {}, 0) == "$50,000");
        CHECK(fmt::money(1985, "USD") == "$1,985.00");
        CHECK(fmt::money(1985, "EUR") == "EUR 1,985.00");
        CHECK(fmt::money_signed(202) == "+$202.00");
        CHECK(fmt::money_signed(-1234.5) == "-$1,234.50");
        CHECK(fmt::money_signed(-80, "EUR") == "-EUR 80.00");
        CHECK(fmt::money_signed(0.004) == "$0.00");
        // Each branch of the short form.
        CHECK(fmt::money_short(0) == "$0");
        CHECK(fmt::money_short(2) == "+$2");
        CHECK(fmt::money_short(-1.65) == "-$1.65");
        CHECK(fmt::money_short(850.4) == "+$850");
        CHECK(fmt::money_short(26400) == "+$26.4K");
        CHECK(fmt::money_short(10000) == "+$10K");
        CHECK(fmt::money_short(-99960) == "-$100K");
        CHECK(fmt::money_short(264000) == "+$264K");
        CHECK(fmt::money_short(-1.2e6) == "-$1.2M");
    }
    SECTION("German") {
        WithLocale l(kDe);
        CHECK(fmt::money(1985) == de("1.985,00"));
        CHECK(fmt::money(-12.5) == de("-12,50"));
        CHECK(fmt::money(1985, "EUR") == de("1.985,00", "EUR"));
        CHECK(fmt::money_signed(202) == de("+202,00"));
        CHECK(fmt::money_short(26400) == de("+26,4K"));
    }
}

TEST_CASE("quantities, counts and ages", "[format]") {
    {
        WithLocale l(kUs);
        CHECK(fmt::quantity(1420) == "1,420");
        CHECK(fmt::quantity(0.5) == "0.5");
        CHECK(fmt::quantity(-3) == "-3");
        CHECK(fmt::quantity(1.23456) == "1.2346");
        CHECK(fmt::quantity(1.234567891, fmt::kShareDecimals) == "1.234567891");
        CHECK(fmt::plural(1, "trade", "trades") == "1 trade");
        CHECK(fmt::plural(0, "trade", "trades") == "0 trades");
        CHECK(fmt::plural(1420, "trade", "trades") == "1,420 trades");
        CHECK(fmt::contracts_and_shares(2, 100) == QString::fromUtf8("2 contracts · 100 shares"));
        CHECK(fmt::contracts_and_shares(1, 0) == "1 contract");
        CHECK(fmt::contracts_and_shares(0, 1) == "1 share");
        CHECK(fmt::age(12999) == "12 s");
        CHECK(fmt::age(-5) == "0 s");
        CHECK(fmt::age(3 * 60000) == "3 min");
        CHECK(fmt::age(2 * 3600000) == "2 h");
    }
    WithLocale l(kDe);
    CHECK(fmt::quantity(1420.5) == "1.420,5");
}

TEST_CASE("a value that isn't finite is a dash, and program text ignores the locale", "[format]") {
    for (const double v : {kNaN, std::numeric_limits<double>::infinity()}) {
        CHECK(fmt::number(v, 2) == kDash);
        CHECK(fmt::number_signed(v, 2) == kDash);
        CHECK(fmt::price(v) == kDash);
        CHECK(fmt::price(v, -1) == kDash);
        CHECK(fmt::strike(v) == kDash);
        CHECK(fmt::money(v) == kDash);
        CHECK(fmt::money_signed(v) == kDash);
        CHECK(fmt::money_short(v) == kDash);
        CHECK(fmt::percent(v) == kDash);
        CHECK(fmt::quantity(v) == kDash);
    }
    WithLocale l(kDe);
    CHECK(fmt::plain(1234.5, 2) == "1234.50");
}

TEST_CASE("the paper badge has one set of words, and the caller says what unknown reads as", "[format]") {
    CHECK(ui::paper_badge(market::PaperFlag::Paper) == "PAPER");
    CHECK(ui::paper_badge(market::PaperFlag::Live) == "LIVE");
    CHECK(ui::paper_badge(market::PaperFlag::Unknown).isEmpty());
    CHECK(ui::paper_badge(market::PaperFlag::Unknown, "UNKNOWN") == "UNKNOWN");
}
