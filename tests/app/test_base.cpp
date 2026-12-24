// SPDX-License-Identifier: Apache-2.0
// SWA tests: base utilities and demo provider. Synthetic fixtures only (P21).
#include "test_support.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif


TEST_CASE("demo generator is deterministic and session-aware", "[demo]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    demo::DemoMarket dm(hub, cal);
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    auto a = dm.daily_bars("DEMO1", now - 40LL * 86400000, now, now);
    auto b = dm.daily_bars("DEMO1", now - 40LL * 86400000, now, now);
    REQUIRE(a.size() > 20);
    REQUIRE(a.size() == b.size());
    CHECK(a[5].c == b[5].c);
    for (const auto& x : a) {
        CHECK(x.l <= x.o);
        CHECK(x.h >= x.c);
    }
    auto mins = dm.minute_bars("DEMO1", now - 5LL * 86400000, now, now);
    REQUIRE(!mins.isEmpty());
    auto ext = market::builtin_sessions("US").extended;
    trading::time::SessionCalendar ecal(cal.zone("America/New_York"), ext);
    for (const auto& m : mins) REQUIRE(ecal.instance_at(m.t));  // never outside 04:00-20:00 ET
}


TEST_CASE("the log never shows a registered API key", "[base]") {
    base::add_secret("SyntheticKey123.abc");
    CHECK(base::redact("GET https://data.example.invalid/v2/bars?api_token=SyntheticKey123.abc&fmt=json") ==
          "GET https://data.example.invalid/v2/bars?api_token=<redacted>&fmt=json");
    CHECK(base::redact("wss://ws/us?x=1 key SyntheticKey123.abc in text") == "wss://ws/us?x=1 key <redacted> in text");
    CHECK(base::redact("Authorization: Bearer abc.def") == "Authorization: Bearer <redacted>");
    base::add_secret("ab");  // too short to mask safely: ignored
    CHECK(base::redact("tab") == "tab");
}

#ifdef _WIN32
TEST_CASE("a Windows console shows the log's masked account whatever its code page", "[base]") {
    HANDLE screen = CreateConsoleScreenBuffer(GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                              CONSOLE_TEXTMODE_BUFFER, nullptr);
    if (screen == INVALID_HANDLE_VALUE) SKIP("no console here");
    const HANDLE before = GetStdHandle(STD_ERROR_HANDLE);
    SetStdHandle(STD_ERROR_HANDLE, screen);
    base::write_stderr("account " + base::mask_account("DU1234123"));
    SetStdHandle(STD_ERROR_HANDLE, before);
    wchar_t shown[17] = {};
    DWORD n = 0;
    const BOOL read = ReadConsoleOutputCharacterW(screen, shown, 16, COORD{0, 0}, &n);
    CONSOLE_SCREEN_BUFFER_INFO at{};
    GetConsoleScreenBufferInfo(screen, &at);
    CloseHandle(screen);
    REQUIRE(read);
    CHECK(QString::fromWCharArray(shown) == QString::fromUtf8("account DU•••123"));
    CHECK(at.dwCursorPosition.X == 0);  // the line ended
    CHECK(at.dwCursorPosition.Y == 1);
}
#endif

TEST_CASE("account numbers are masked and Alpaca credentials are redacted", "[base]") {
    CHECK(base::mask_account("DU1234123") == QString::fromUtf8("DU•••123"));
    CHECK(base::mask_account("U7654789") == QString::fromUtf8("U7•••789"));
    CHECK(base::mask_account("ABC") == QString::fromUtf8("•••C"));
    CHECK(base::mask_account("").isEmpty());
    CHECK(base::redact("APCA-API-KEY-ID: PKSYNTHETIC123") == "APCA-API-KEY-ID: <redacted>");
    CHECK(base::redact("apca-api-secret-key=abcSYNTHETIC&x=1") == "apca-api-secret-key=<redacted>&x=1");
    CHECK(base::redact(R"({"action":"auth","key":"PKSYNTH","secret":"SECSYNTH"})") ==
          R"({"action":"auth","key":"<redacted>","secret":"<redacted>"})");
}
