// SPDX-License-Identifier: Apache-2.0
// SWA tests: history service and store. Synthetic fixtures only (P21).
#include "test_support.hpp"

#include <algorithm>
#include <functional>
#include <mutex>
#include <utility>
#include <vector>

#include <QElapsedTimer>

#include <sqlite3.h>


TEST_CASE("coverage subtraction and range splitting", "[history]") {
    using history::Range;
    auto m = history::subtract({0, 100}, {{10, 20}, {15, 40}, {60, 70}});
    REQUIRE(m.size() == 3);
    CHECK(m[0] == Range{0, 10});
    CHECK(m[1] == Range{40, 60});
    CHECK(m[2] == Range{70, 100});
    CHECK(history::subtract({0, 100}, {{0, 100}}).isEmpty());
    auto s = history::split_range({0, 250}, 100);
    REQUIRE(s.size() == 3);
    CHECK(s[2] == Range{200, 250});
}


TEST_CASE("source selection: 1-minute bars up to 45 minutes and 400 days, then hourly", "[history]") {
    bool clock = false;
    QString notice;
    CHECK(history::choose_source(Interval::M2, 30, clock, notice) == SourceInterval::M1);
    CHECK(history::choose_source(Interval::M15, 300, clock, notice) == SourceInterval::M1);
    CHECK(history::choose_source(Interval::M45, 2000, clock, notice) == SourceInterval::M1);
    CHECK(history::choose_source(Interval::H4, 365, clock, notice) == SourceInterval::M1);
    CHECK_FALSE(clock);
    CHECK(history::choose_source(Interval::H4, 2000, clock, notice) == SourceInterval::H1);
    CHECK(clock);
    CHECK(history::choose_source(Interval::W1, 9000, clock, notice) == SourceInterval::D1);
    CHECK(notice.isEmpty());
}


TEST_CASE("session-anchored aggregation splits at segment boundaries", "[history]") {
    trading::time::TzDatabase db(SWA_TEST_TZDATA);
    auto si = market::builtin_sessions("US");
    trading::time::SessionCalendar cal(db.get("America/New_York").value(), si.regular);
    // 2026-07-01 09:30..10:14 EDT = 13:30..14:14 UTC, 45 one-minute bars.
    QVector<BarRec> src;
    for (int k = 0; k < 45; ++k) src.push_back(bar(utc(2026, 7, 1, 13, 30) + k * 60000LL, 10 + k, 11 + k, 9 + k, 10.5 + k, 1));
    auto out = history::aggregate_intraday(src, 45, cal, false, nullptr);
    REQUIRE(out.size() == 1);
    CHECK(out[0].t == utc(2026, 7, 1, 13, 30));
    CHECK(out[0].o == 10);
    CHECK(out[0].c == Approx(54.5));
    CHECK(out[0].h == 55);
    CHECK(out[0].v == 45);
    // Premarket bars are dropped by the regular-session filter.
    QVector<BarRec> pre = {bar(utc(2026, 7, 1, 12, 0), 1, 1, 1, 1)};
    CHECK(history::filter_session(pre, cal).isEmpty());
}


TEST_CASE("weekly and monthly aggregation", "[history]") {
    QVector<BarRec> d;
    for (int k = 0; k < 10; ++k) d.push_back(bar(utc(2026, 6, 29) + k * 86400000LL, 100 + k, 101 + k, 99 + k, 100.5 + k, 10, 86400000));
    auto w = history::aggregate_calendar(d, true, nullptr);  // 2026-06-29 is a Monday
    REQUIRE(w.size() == 2);
    CHECK(w[0].o == 100);
    CHECK(w[0].c == Approx(106.5));
    auto m = history::aggregate_calendar(d, false, nullptr);
    REQUIRE(m.size() == 2);  // June and July
}


namespace {
struct HistRig {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal{*s.market, SWA_TEST_TZDATA};
    market::InstrumentMaster master{*s.market};
    Instrument in;
    explicit HistRig(const QString& code = "SYNTH") {
        in.code = code;
        in.id = master.ensure(in);
    }
};
template <class F>
void wait_for(F done, int ms = 4000) {
    for (int i = 0; i < ms / 20 && !done(); ++i) spin(20);
}
// The "US" hours replaced by known ones, so a test doesn't follow the wall clock: every day, all day
// (UTC). With `closed_now`, yesterday, today and tomorrow are holidays instead.
void known_hours_all_day(market::MarketCalendar& cal, bool closed_now = false) {
    market::ExchangeSessions s = market::builtin_sessions("TEST");
    s.regular.day_mask = 0x7F;
    if (closed_now) {
        const qint64 today = QDateTime::currentMSecsSinceEpoch() / 86400000LL;
        s.regular.closed_days = {today - 1, today, today + 1};
    }
    s.extended = s.regular;
    s.hours_known = true;
    cal.override_sessions("US", s);
}
}  // namespace


TEST_CASE("store schemas start at version 1 and leave the legacy files untouched", "[store]") {
    QTemporaryDir dir;
    // Stand-ins for the old databases (any bytes: they must never be opened or changed).
    QHash<QString, QByteArray> before;
    for (const QString& name : store::kLegacyDbFiles) {
        QFile f(dir.path() + "/" + name);
        REQUIRE(f.open(QIODevice::WriteOnly));
        const QByteArray bytes = QByteArray("legacy ") + name.toUtf8() + QByteArray(1000, '\x5a');
        f.write(bytes);
        before[name] = bytes;
    }
    {
        auto user = store::UserStore::open(dir.path() + "/" + store::kUserDbFile);
        auto market = store::MarketStore::open(dir.path() + "/" + store::kDemoMarketDbFile);
        REQUIRE(user);
        REQUIRE(market);
        user->set_setting("x", 1);
        Instrument in;
        in.code = "AAA";
        market->upsert_instrument(in);
    }
    for (const QString& name : store::kLegacyDbFiles) {
        QFile f(dir.path() + "/" + name);
        REQUIRE(f.open(QIODevice::ReadOnly));
        CHECK(f.readAll() == before[name]);
    }
    // The user db is at version 7 (the order journal: Phase 8, then order_op.perm_id dropped, then B10's marker for option
    // brackets, then QB2's for exits on the option's own price, then DE7's clean-up, then X2's for exits with no entry); the
    // market db at 2 (the option chain cache, Phase 3).
    for (const auto& [file, version] : {std::pair{QString(store::kUserDbFile), 7}, std::pair{QString(store::kDemoMarketDbFile), 2}}) {
        auto db = store::Db::open(dir.path() + "/" + file, true);
        REQUIRE(db);
        CHECK(db->user_version() == version);
    }
    auto db = store::Db::open(dir.path() + "/" + store::kDemoMarketDbFile, true);
    for (const char* table : {"instrument", "series", "bar", "coverage", "negative_cache", "calendar_day"}) {
        auto st = db->prepare("SELECT count(*) FROM sqlite_master WHERE name = ?");
        st.bind(1, QString(table));
        REQUIRE(st.step());
        CHECK(st.i64(0) == 1);
    }
    auto udb = store::Db::open(dir.path() + "/" + store::kUserDbFile, true);
    for (const char* table : {"setting", "watchlist", "watch_item", "broker_contract", "order_op", "order_event", "order_event_state"}) {
        auto st = udb->prepare("SELECT count(*) FROM sqlite_master WHERE name = ?");
        st.bind(1, QString(table));
        REQUIRE(st.step());
        CHECK(st.i64(0) == 1);
    }
}


namespace {

// Runs `act` once, the first time `db` finds the store locked, then lets it try again: another window's work at the very
// moment this one waits for the lock.
struct WhenBusy {
    std::function<void()> act;
    bool done{false};
    WhenBusy(store::Db& db, std::function<void()> f) : act(std::move(f)) {
        sqlite3_busy_handler(db.raw(), [](void* self, int) {
            auto* w = static_cast<WhenBusy*>(self);
            if (std::exchange(w->done, true)) return 0;
            w->act();
            return 1;
        }, this);
    }
};

int rows_of(store::Db& db, const QString& table) {
    auto s = db.prepare("SELECT count(*) FROM " + table);
    return s.step() ? int(s.i64(0)) : -1;
}

}  // namespace

TEST_CASE("a store update is made whole or not at all", "[store][migrate]") {
    QTemporaryDir dir;
    const QString path = dir.path() + "/m.db";
    const QString v1 = "CREATE TABLE a (x INTEGER, y INTEGER); INSERT INTO a VALUES (1, 2);";
    const std::vector<QString> migrations = {v1, "ALTER TABLE a DROP COLUMN y; CREATE TABLE b (z INTEGER); INSERT INTO b VALUES (3);"};
    {
        auto db = store::Db::open(path);
        REQUIRE(db);
        REQUIRE(store::migrate(*db, {v1}));
    }
    auto mine = store::Db::open(path), other = store::Db::open(path);
    REQUIRE((mine && other));
    QString error;
    int from = -1;
    auto untouched = [&] { return mine->user_version() == 1 && rows_of(*mine, "a WHERE y = 2") == 1; };

    SECTION("another program keeps the store locked") {
        mine->exec("PRAGMA busy_timeout=20");
        REQUIRE(other->exec("BEGIN IMMEDIATE"));
        CHECK_FALSE(store::migrate(*mine, migrations, &error, &from));
        CHECK(error.contains("another program is using it"));
        REQUIRE(other->exec("ROLLBACK"));
        CHECK(untouched());
        CHECK(store::migrate(*mine, migrations, &error, &from));  // the next start
        CHECK(from == 1);
        CHECK(rows_of(*mine, "b") == 1);
    }
    SECTION("the lock is freed just after this one gave up on it") {
        // Each statement would now succeed on its own.
        sqlite3_busy_handler(mine->raw(), [](void* o, int) {
            static_cast<store::Db*>(o)->exec("ROLLBACK");
            return 0;
        }, other.get());
        REQUIRE(other->exec("BEGIN IMMEDIATE"));
        CHECK_FALSE(store::migrate(*mine, migrations, &error, &from));
        CHECK_FALSE(error.isEmpty());
        CHECK(untouched());
    }
    SECTION("a statement fails part way") {
        const std::vector<QString> broken = {v1, "ALTER TABLE a DROP COLUMN y; CREATE TABLE a (again INTEGER);"};
        CHECK_FALSE(store::migrate(*mine, broken, &error, &from));
        CHECK(error.contains("already exists"));
        CHECK(untouched());
        CHECK(store::migrate(*mine, migrations, &error, &from));
    }
    SECTION("another window makes the same update first") {
        REQUIRE(other->exec("BEGIN IMMEDIATE"));
        WhenBusy busy(*mine, [&] { REQUIRE(other->exec(migrations[1] + "PRAGMA user_version=2; COMMIT;")); });
        CHECK(store::migrate(*mine, migrations, &error, &from));
        CHECK(busy.done);
        CHECK(from == 1);
        CHECK(mine->user_version() == 2);
        CHECK(rows_of(*mine, "b") == 1);  // once
        CHECK_FALSE(QFileInfo::exists(path + ".bak-v1"));  // the copy is that window's to make, not one of the updated file
    }
    SECTION("a newer build updates it first") {
        REQUIRE(other->exec("BEGIN IMMEDIATE"));
        WhenBusy busy(*mine, [&] { REQUIRE(other->exec(migrations[1] + "CREATE TABLE c (n INTEGER); PRAGMA user_version=3; COMMIT;")); });
        CHECK(store::migrate(*mine, migrations, &error, &from));
        CHECK(busy.done);
        CHECK(from == 3);  // newer than this build knows: what UserStore::newer_than_build goes by
        CHECK(mine->user_version() == 3);
    }
}

TEST_CASE("the copy made before a store update holds everything, also what another window has open", "[store][migrate]") {
    QTemporaryDir dir;
    const QString path = dir.path() + "/m.db";
    const std::vector<QString> migrations = {"CREATE TABLE a (x INTEGER); INSERT INTO a VALUES (1);", "DROP TABLE a;"};
    auto mine = store::Db::open(path);
    REQUIRE(mine);
    REQUIRE(store::migrate(*mine, {migrations[0]}));
    // A window that is reading keeps later commits out of the main file: they are in the WAL alone.
    auto other = store::Db::open(path);
    REQUIRE((other && other->exec("BEGIN")));
    REQUIRE(rows_of(*other, "a") == 1);
    REQUIRE(mine->exec("INSERT INTO a VALUES (2)"));
    QFile stale(path + ".bak-v1");  // one from an earlier try goes
    REQUIRE(stale.open(QIODevice::WriteOnly));
    stale.write("old");
    stale.close();
    REQUIRE(store::migrate(*mine, migrations));
    CHECK(rows_of(*mine, "sqlite_master WHERE name = 'a'") == 0);
    {
        auto copy = store::Db::open(path + ".bak-v1", true);
        REQUIRE(copy);
        CHECK(copy->user_version() == 1);
        CHECK(rows_of(*copy, "a") == 2);
    }
    CHECK(QDir(dir.path()).entryList({"*.part*"}).isEmpty());
}

TEST_CASE("a copy that can't replace an earlier one is kept, and the log names it", "[store][migrate]") {
    QTemporaryDir dir;
    const QString path = dir.path() + "/m.db";
    const std::vector<QString> migrations = {"CREATE TABLE a (x INTEGER); INSERT INTO a VALUES (1);", "DROP TABLE a;"};
    auto db = store::Db::open(path);
    REQUIRE(db);
    REQUIRE(store::migrate(*db, {migrations[0]}));
    REQUIRE(QDir(dir.path()).mkpath("m.db.bak-v1/in-the-way"));  // neither removed nor replaced, on any platform
    static QStringList logged;
    logged.clear();
    const auto before = qInstallMessageHandler([](QtMsgType, const QMessageLogContext&, const QString& m) { logged << m; });
    const bool ok = store::migrate(*db, migrations);
    qInstallMessageHandler(before);
    REQUIRE(ok);
    CHECK(logged.join('\n').contains("m.db.bak-v1.part"));
    auto copy = store::Db::open(path + ".bak-v1.part", true);
    REQUIRE(copy);
    CHECK(rows_of(*copy, "a") == 1);
}

TEST_CASE("a watchlist row is kept by its symbol, without an instrument id", "[store]") {
    TempStores s;
    const qint64 list = s.user->add_watchlist("Mine");
    store::WatchItem a;
    a.list_id = list;
    a.symbol = "AAA";
    a.display_name = "First";
    a.decimals = 3;
    a.config = QJsonObject{{"alert", 5}};
    a.id = s.user->add_watch_item(a);
    REQUIRE(a.id > 0);
    a.display_name = "Renamed";
    a.decimals = 2;
    s.user->update_watch_item(a);
    const auto items = s.user->watch_items(list);
    REQUIRE(items.size() == 1);
    CHECK((items[0].id == a.id && items[0].list_id == list && items[0].symbol == "AAA" && items[0].display_name == "Renamed"));
    CHECK((items[0].decimals == 2 && items[0].position == 1 && items[0].config["alert"].toInt() == 5));
}

TEST_CASE("each series has its own identity: feeds and price bases never mix", "[store]") {
    TempStores s;
    Instrument in;
    in.code = "T";
    in.id = s.market->upsert_instrument(in);
    store::SeriesSpec sip{in.id, SourceInterval::M1, "sip", "trades", "extended", "split"};
    store::SeriesSpec iex = sip;
    iex.feed = "iex";
    const auto a = s.market->series(sip), b = s.market->series(iex);
    CHECK(a > 0);
    CHECK(b > 0);
    CHECK(a != b);
    CHECK(s.market->series(sip) == a);
    store::SeriesSpec absent = sip;
    absent.price_basis = "midpoint";
    CHECK(s.market->series(absent, false) == 0);
    s.market->write_bars(a, {bar(60000, 1, 1, 1, 1)});
    s.market->write_bars(b, {bar(60000, 2, 2, 2, 2)});
    CHECK(s.market->read_bars(a, 0, 1'000'000)[0].c == 1);
    CHECK(s.market->read_bars(b, 0, 1'000'000)[0].c == 2);
    CHECK(s.market->series_of(in.id).size() == 2);
}


TEST_CASE("the store writer batches queued writes into few transactions", "[store]") {
    TempStores s;
    Instrument in;
    in.code = "W";
    in.id = s.market->upsert_instrument(in);
    const auto sid = s.market->series({in.id, SourceInterval::M1, "test", "trades", "extended", "split"});
    auto& w = s.market->writer();
    const auto b0 = w.batches(), j0 = w.jobs();
    for (int k = 0; k < 500; ++k) s.market->post_bars(sid, {bar(Millis(k) * 60000, k, k, k, k)});
    w.flush();
    CHECK(w.jobs() - j0 >= 500);
    CHECK(w.batches() - b0 < 500);  // later jobs join the running batch's successor
    CHECK(s.market->bar_count(sid) == 500);
    // run() waits for its job.
    s.market->write_bars(sid, {bar(500 * 60000LL, 1, 1, 1, 1)});
    CHECK(s.market->bar_count(sid) == 501);
}


TEST_CASE("store replaces provisional bars with final ones and never the reverse", "[store]") {
    TempStores s;
    Instrument in;
    in.code = "T";
    in.id = s.market->upsert_instrument(in);
    const auto sid = s.market->series({in.id, SourceInterval::M1, "test", "trades", "extended", "split"});
    BarRec p = bar(1000, 1, 2, 0.5, 1.5);
    p.status = kBarProvisional;
    s.market->write_bars(sid, {p});
    BarRec f = bar(1000, 1, 3, 0.5, 2.5);
    f.status = 0;
    s.market->write_bars(sid, {f});
    BarRec p2 = bar(1000, 9, 9, 9, 9);
    p2.status = kBarProvisional;
    s.market->write_bars(sid, {p2});
    auto bars = s.market->read_bars(sid, 0, 10000);
    REQUIRE(bars.size() == 1);
    CHECK(bars[0].c == 2.5);
    CHECK(bars[0].status == 0);
}


TEST_CASE("coverage is typed: same statuses merge, a different status splits a range", "[store]") {
    TempStores s;
    Instrument in;
    in.code = "C";
    in.id = s.market->upsert_instrument(in);
    const auto sid = s.market->series({in.id, SourceInterval::M1, "test", "trades", "extended", "split"});
    using CS = store::CoverageStatus;
    s.market->add_coverage(sid, 0, 100, CS::Final);
    s.market->add_coverage(sid, 100, 200, CS::Final);
    auto cov = s.market->coverage(sid);
    REQUIRE(cov.size() == 1);
    CHECK(cov[0].to == 200);
    s.market->add_coverage(sid, 50, 80, CS::Empty);
    cov = s.market->coverage(sid);
    REQUIRE(cov.size() == 3);
    CHECK((cov[0].from == 0 && cov[0].to == 50 && cov[0].status == CS::Final));
    CHECK((cov[1].from == 50 && cov[1].to == 80 && cov[1].status == CS::Empty));
    CHECK((cov[2].from == 80 && cov[2].to == 200 && cov[2].status == CS::Final));
    CHECK_FALSE(cov[1].covered());
    s.market->add_coverage(sid, 200, 300, CS::Unavailable);
    s.market->add_coverage(sid, 150, 250, CS::Provisional);
    cov = s.market->coverage(sid);
    REQUIRE(cov.size() == 5);
    CHECK(cov[3].status == CS::Provisional);
    CHECK(cov[3].covered());
    CHECK((cov[4].from == 250 && cov[4].status == CS::Unavailable));
    s.market->clear_coverage(sid, 0, 1000);
    CHECK(s.market->coverage(sid).isEmpty());
}


TEST_CASE("reopening a chart is served from the store with zero requests", "[integration]") {
    ScriptedHistory src;
    src.error = market::FetchError::None;
    HistRig rig;
    const SeriesKey key{rig.in.id, Interval::D1, SessionMode::Regular};
    {
        history::HistoryService hist(*rig.s.market, rig.cal, rig.master, rig.hub);
        hist.set_provider(&src);
        hist.open(key);
        wait_for([&] { return hist.snapshot(key) && !hist.snapshot(key)->bars.isEmpty(); });
        spin(300);
        REQUIRE(hist.snapshot(key));
        CHECK_FALSE(hist.snapshot(key)->bars.isEmpty());
    }
    const int before = src.calls;
    CHECK(before >= 1);
    {
        history::HistoryService hist(*rig.s.market, rig.cal, rig.master, rig.hub);
        hist.set_provider(&src);
        hist.open(key);
        spin(600);
        REQUIRE(hist.snapshot(key));
        CHECK_FALSE(hist.snapshot(key)->bars.isEmpty());
    }
    CHECK(src.calls == before);  // served from the store: zero requests
}


TEST_CASE("a failed request leaves the range unfetched, so it is asked for again", "[history]") {
    HistRig rig;
    const SeriesKey key{rig.in.id, Interval::D1, SessionMode::Regular};
    ScriptedHistory src;  // no connection
    QStringList failures;
    qint64 sid = 0;
    {
        history::HistoryService hist(*rig.s.market, rig.cal, rig.master, rig.hub);
        hist.set_provider(&src);
        QObject::connect(&hist, &history::HistoryService::fetch_failed, [&](SeriesKey, QString m) { failures << m; });
        hist.open(key);
        wait_for([&] { return !failures.isEmpty(); });
        CHECK(src.calls == 1);
        REQUIRE(failures.size() == 1);
        CHECK(failures[0] == market::fetch_error_text(market::FetchError::Disconnected));
        sid = hist.series_id(rig.in, SourceInterval::D1, false);
        if (sid) CHECK(rig.s.market->coverage(sid).isEmpty());  // an error is never written as coverage
    }
    src.error = market::FetchError::None;  // the connection works again
    {
        history::HistoryService hist(*rig.s.market, rig.cal, rig.master, rig.hub);
        hist.set_provider(&src);
        hist.open(key);
        wait_for([&] { return hist.snapshot(key) && !hist.snapshot(key)->bars.isEmpty(); });
        CHECK(src.calls == 2);
        REQUIRE(hist.snapshot(key));
        CHECK_FALSE(hist.snapshot(key)->bars.isEmpty());
        sid = hist.series_id(rig.in, SourceInterval::D1, false);
        REQUIRE(sid);
        bool covered = false;
        for (const auto& c : rig.s.market->coverage(sid)) covered = covered || c.covered();
        CHECK(covered);
    }
}


TEST_CASE("a chart that failed because the provider was not connected loads again when it connects", "[history]") {
    HistRig rig;
    const SeriesKey key{rig.in.id, Interval::D1, SessionMode::Regular};
    ScriptedHistory src;  // not connected yet (IB at start: TWS or IB Gateway still starting)
    history::HistoryService hist(*rig.s.market, rig.cal, rig.master, rig.hub);
    hist.set_provider(&src);
    int failures = 0;
    QObject::connect(&hist, &history::HistoryService::fetch_failed, [&](SeriesKey, QString) { ++failures; });
    auto status = [&](const char* state) {
        hub::BrokerStatus st;
        st.broker = "test";
        st.state = state;
        rig.hub.publish(hub::BrokerStatusTopic{"test"}, st);
    };
    hist.open(key);
    wait_for([&] { return failures == 1; });
    REQUIRE(src.calls == 1);
    status("connecting");
    swa_test::spin(100);
    CHECK(src.calls == 1);  // still not connected: nothing asked
    src.error = market::FetchError::None;
    status("connected");
    wait_for([&] { return hist.snapshot(key) && !hist.snapshot(key)->bars.isEmpty(); });
    CHECK(src.calls == 2);
    REQUIRE(hist.snapshot(key));
    CHECK_FALSE(hist.snapshot(key)->bars.isEmpty());
    // Already connected, and nothing waiting: a repeated status asks nothing.
    status("connected");
    swa_test::spin(100);
    CHECK(src.calls == 2);
    // Another kind of failure (not entitled) is not retried on a reconnect.
    Instrument other;
    other.code = "SYNTH2";
    other.id = rig.master.ensure(other);
    const SeriesKey refused{other.id, Interval::D1, SessionMode::Regular};
    src.error = market::FetchError::NotEntitled;
    hist.open(refused);
    wait_for([&] { return failures == 2; });
    const int before = src.calls;
    status("disconnected");
    status("connected");
    swa_test::spin(100);
    CHECK(src.calls == before);
}

TEST_CASE("nothing in a range is stored as empty coverage and not asked for again", "[history]") {
    HistRig rig;
    ScriptedHistory src;
    src.error = market::FetchError::NoData;
    QStringList failures;
    const SeriesKey key{rig.in.id, Interval::D1, SessionMode::Regular};
    {
        history::HistoryService hist(*rig.s.market, rig.cal, rig.master, rig.hub);
        hist.set_provider(&src);
        QObject::connect(&hist, &history::HistoryService::fetch_failed, [&](SeriesKey, QString m) { failures << m; });
        hist.open(key);
        wait_for([&] { return src.calls > 0; });
        spin(300);
        CHECK(failures.isEmpty());  // no data is an answer, not an error
        const auto sid = hist.series_id(rig.in, SourceInterval::D1, false);
        REQUIRE(sid);
        bool empty = false;
        for (const auto& c : rig.s.market->coverage(sid)) empty = empty || c.status == store::CoverageStatus::Empty;
        CHECK(empty);
    }
    const int before = src.calls;
    {
        history::HistoryService hist(*rig.s.market, rig.cal, rig.master, rig.hub);
        hist.set_provider(&src);
        hist.open(key);
        spin(500);
    }
    CHECK(src.calls == before);
}


namespace {

// Another program holds the price cache: until just after the store's writer has given up on its transaction, so that each
// statement alone would succeed.
struct HeldCache {
    std::unique_ptr<store::Db> other;
    HeldCache(store::MarketStore& m, const QString& path) : other(store::Db::open(path)) {
        REQUIRE(other);
        m.writer().run([this](store::Db& db) {
            sqlite3_busy_handler(db.raw(), [](void* o, int) {
                static_cast<store::Db*>(o)->exec("ROLLBACK");
                return 0;
            }, other.get());
        });
    }
    void hold() { REQUIRE(other->exec("BEGIN IMMEDIATE")); }
};

}  // namespace

TEST_CASE("bars that couldn't be saved leave their range unfetched, so it is asked for again", "[history][store]") {
    struct Src final : market::IHistoryProvider {
        std::function<void()> before_answer;
        int calls{0};
        QString id() const override { return "test"; }
        bool available() const override { return true; }
        bool supports(SourceInterval) const override { return true; }
        int max_range_days(SourceInterval) const override { return 100000; }
        QString feed(const Instrument&) const override { return "test"; }
        void fetch(const Instrument&, SourceInterval, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
            ++calls;
            market::FetchResult r;
            for (Millis t = std::max(from, to - 10 * 86400000LL); t < to; t += 86400000LL) r.bars.push_back(bar(t, 1, 2, 0.5, 1.5));
            if (before_answer) before_answer();
            done(std::move(r));
        }
    } src;
    HistRig rig;
    HeldCache held(*rig.s.market, rig.s.market->path());
    src.before_answer = [&] { held.hold(); };
    const SeriesKey key{rig.in.id, Interval::D1, SessionMode::Regular};
    store::SeriesId sid = 0;
    {
        history::HistoryService hist(*rig.s.market, rig.cal, rig.master, rig.hub);
        hist.set_provider(&src);
        QStringList failures;
        QObject::connect(&hist, &history::HistoryService::fetch_failed, [&](SeriesKey, QString m) { failures << m; });
        hist.open(key);
        wait_for([&] { return !failures.isEmpty(); });
        REQUIRE(failures.size() == 1);
        CHECK(failures[0].contains("could not be saved"));
        sid = hist.series_id(rig.in, SourceInterval::D1, false);
        REQUIRE(sid);
        CHECK(rig.s.market->bar_count(sid) == 0);
        CHECK(rig.s.market->coverage(sid).isEmpty());
    }
    const int before = src.calls;
    src.before_answer = nullptr;
    history::HistoryService hist(*rig.s.market, rig.cal, rig.master, rig.hub);
    hist.set_provider(&src);
    hist.open(key);
    wait_for([&] { return !rig.s.market->coverage(sid).isEmpty(); });
    CHECK(src.calls > before);
    CHECK(rig.s.market->bar_count(sid) > 0);
}

TEST_CASE("a corrected range is uncovered also when another program holds the price cache", "[store][history]") {
    HistRig rig;
    const store::SeriesSpec spec{rig.in.id, SourceInterval::M1, "sip", "trades", "extended", "split"};
    const auto sid = rig.s.market->series(spec);
    REQUIRE(sid);
    rig.s.market->add_coverage(sid, 1000, 2000, store::CoverageStatus::Final);
    REQUIRE(rig.s.market->coverage(sid).size() == 1);
    HeldCache held(*rig.s.market, rig.s.market->path());
    held.hold();
    rig.s.market->clear_coverage(sid, 1000, 2000);
    CHECK(rig.s.market->coverage(sid).isEmpty());
}

TEST_CASE("an unavailable resolution falls back to a coarser one and is remembered", "[history]") {
    HistRig rig;
    NoMinuteHistory src;
    history::HistoryService hist(*rig.s.market, rig.cal, rig.master, rig.hub);
    hist.set_provider(&src);
    const SeriesKey m5{rig.in.id, Interval::M5, SessionMode::Regular};
    hist.open(m5);
    wait_for([&] { return hist.snapshot(m5) && !hist.snapshot(m5)->bars.isEmpty(); });
    REQUIRE(src.asked.size() >= 2);
    CHECK(src.asked.front() == "1m");  // first try: 1-minute bars, Unavailable
    CHECK(src.asked.contains("5m"));
    REQUIRE(hist.snapshot(m5));
    CHECK(hist.snapshot(m5)->source == "5m");
    CHECK_FALSE(hist.snapshot(m5)->notice.contains("showing"));  // 5-minute bars are what a 5-minute chart shows
    const auto sid1 = hist.series_id(rig.in, SourceInterval::M1, false);
    REQUIRE(sid1);
    CHECK(rig.s.market->negative_has(QString("unavailable:%1").arg(sid1)));
    // Remembered: a 15-minute chart goes straight to 5-minute data; a 1-minute chart shows the
    // 5-minute bars as they are and says so.
    src.asked.clear();
    const SeriesKey m1{rig.in.id, Interval::M1, SessionMode::Regular};
    hist.open(m1);
    wait_for([&] { return hist.snapshot(m1) && !hist.snapshot(m1)->bars.isEmpty(); });
    CHECK_FALSE(src.asked.contains("1m"));
    REQUIRE(hist.snapshot(m1));
    CHECK(hist.snapshot(m1)->source == "5m");
    REQUIRE_FALSE(hist.snapshot(m1)->bars.isEmpty());
    const auto& b = hist.snapshot(m1)->bars.front();
    CHECK(b.t_end - b.t == 5 * 60000);  // whole 5-minute bars, never split
    CHECK(hist.snapshot(m1)->notice.contains("showing 5-minute bars"));

    // The selection itself, along 1m -> 5m -> 1h -> 1d.
    bool clock = false;
    QString notice;
    using SI = SourceInterval;
    CHECK(history::choose_source(Interval::M5, 60, clock, notice, history::source_bit(SI::M1) | history::source_bit(SI::M5)) == SI::H1);
    CHECK(notice.contains("showing hourly bars"));
    notice.clear();
    CHECK(history::choose_source(Interval::H1, 60, clock, notice,
                                 history::source_bit(SI::M1) | history::source_bit(SI::M5) | history::source_bit(SI::H1)) == SI::D1);
    CHECK(notice.contains("showing daily bars"));
}


TEST_CASE("a hole inside final coverage is marked missing; a quiet minute is not", "[history][gaps]") {
    HistRig rig;
    history::HistoryService hist(*rig.s.market, rig.cal, rig.master, rig.hub);
    const auto sid = hist.series_id(rig.in, SourceInterval::M1);
    // Monday 16 Nov 2026, regular hours 09:30-16:00 New York = 14:30-21:00 UTC.
    QVector<BarRec> bars;
    for (Millis t = utc_ms(2026, 11, 16, 14, 30); t < utc_ms(2026, 11, 16, 21); t += 60000) {
        if (t >= utc_ms(2026, 11, 16, 16) && t < utc_ms(2026, 11, 16, 16, 30)) continue;  // 30 minutes: no data
        if (t >= utc_ms(2026, 11, 16, 17) && t < utc_ms(2026, 11, 16, 17, 5)) continue;   // 5 quiet minutes
        bars << bar(t, 10, 11, 9, 10.5);
    }
    bars << bar(utc_ms(2026, 11, 21, 15), 10, 10, 10, 10);  // a Saturday: outside trading hours
    std::sort(bars.begin(), bars.end(), [](const BarRec& a, const BarRec& b) { return a.t < b.t; });
    rig.s.market->write_bars(sid, bars);
    rig.s.market->add_coverage(sid, utc_ms(2026, 11, 16, 0), utc_ms(2026, 11, 17, 0), store::CoverageStatus::Final);
    const auto m1 = hist.build_now(SeriesKey{rig.in.id, Interval::M1, SessionMode::Regular}, utc_ms(2026, 11, 16, 0));
    REQUIRE(m1);
    CHECK(m1->source == "1m");
    for (Millis t = utc_ms(2026, 11, 16, 16); t < utc_ms(2026, 11, 16, 16, 30); t += 60000) {
        const BarRec* h = bar_at(m1, t);
        REQUIRE(h);
        CHECK(is_placeholder(*h));
        CHECK(std::isnan(h->c));
    }
    CHECK(m1->missing_slots == 30);
    CHECK(bar_at(m1, utc_ms(2026, 11, 16, 17, 2)) == nullptr);  // quiet: compressed
    CHECK(m1->outside_hours == 1);
    CHECK_FALSE(m1->notice.contains("outside"));  // the chart reports it, only when Settings -> Display asks
    // Placeholders go to indicators as missing bars.
    CHECK(history::HistoryService::to_ntf(*bar_at(m1, utc_ms(2026, 11, 16, 16)), true).missing);
    CHECK_FALSE(history::HistoryService::to_ntf(*bar_at(m1, utc_ms(2026, 11, 16, 14, 30)), true).missing);

    // The same hole inside empty coverage (the provider said nothing traded) is compressed.
    HistRig rig2("EMPTY");
    history::HistoryService hist2(*rig2.s.market, rig2.cal, rig2.master, rig2.hub);
    const auto sid2 = hist2.series_id(rig2.in, SourceInterval::M1);
    rig2.s.market->write_bars(sid2, bars);
    rig2.s.market->add_coverage(sid2, utc_ms(2026, 11, 16, 0), utc_ms(2026, 11, 17, 0), store::CoverageStatus::Final);
    rig2.s.market->add_coverage(sid2, utc_ms(2026, 11, 16, 16), utc_ms(2026, 11, 16, 16, 30), store::CoverageStatus::Empty);
    const auto e1 = hist2.build_now(SeriesKey{rig2.in.id, Interval::M1, SessionMode::Regular}, utc_ms(2026, 11, 16, 0));
    REQUIRE(e1);
    CHECK(e1->missing_slots == 0);
    CHECK(bar_at(e1, utc_ms(2026, 11, 16, 16, 10)) == nullptr);
}


TEST_CASE("15-minute bars are built from the stored 1-minute bars, session-anchored", "[history]") {
    HistRig rig;
    history::HistoryService hist(*rig.s.market, rig.cal, rig.master, rig.hub);
    const auto sid = hist.series_id(rig.in, SourceInterval::M1);
    QVector<BarRec> bars;
    for (Millis t = utc_ms(2026, 11, 16, 14, 30); t < utc_ms(2026, 11, 16, 21); t += 60000) bars << bar(t, 10, 11, 9, 10.5);
    rig.s.market->write_bars(sid, bars);
    rig.s.market->add_coverage(sid, utc_ms(2026, 11, 16, 0), utc_ms(2026, 11, 17, 0), store::CoverageStatus::Final);
    const auto m15 = hist.build_now(SeriesKey{rig.in.id, Interval::M15, SessionMode::Regular}, utc_ms(2026, 11, 16, 0));
    REQUIRE(m15);
    REQUIRE(bar_at(m15, utc_ms(2026, 11, 16, 14, 30)));
    CHECK(bar_at(m15, utc_ms(2026, 11, 16, 14, 30))->v == Approx(1500));
    CHECK(m15->bars.size() == 26);  // 6.5 hours
}


TEST_CASE("cache retention removes old intraday bars and their coverage", "[store]") {
    TempStores s;
    Instrument in;
    in.code = "R";
    in.id = s.market->upsert_instrument(in);
    const auto sid = s.market->series({in.id, SourceInterval::M1, "test", "trades", "extended", "split"});
    const Millis now = QDateTime::currentMSecsSinceEpoch(), day = 86400000LL;
    s.market->write_bars(sid, {bar(now - 500 * day, 1, 1, 1, 1), bar(now - 10 * day, 2, 2, 2, 2)});
    s.market->add_coverage(sid, now - 501 * day, now - 499 * day, store::CoverageStatus::Final);
    s.market->prune(SourceInterval::M1, now - 400 * day);
    const auto left = s.market->read_bars(sid, 0, std::numeric_limits<Millis>::max());
    REQUIRE(left.size() == 1);
    CHECK(left[0].c == 2);
    CHECK(s.market->coverage(sid).isEmpty());  // fetched again if needed
}


TEST_CASE("a stream gap is fetched again once; an unbroken stream costs nothing", "[history][live]") {
    HistRig rig;
    known_hours_all_day(rig.cal);  // in a regular session whenever the test runs
    RecordingHistory src;
    history::HistoryService hist(*rig.s.market, rig.cal, rig.master, rig.hub);
    hist.set_provider(&src);
    const SeriesKey key{rig.in.id, Interval::M1, SessionMode::Regular};
    hist.open(key);
    wait_for([&] {
        std::lock_guard l(src.mu);
        return !src.asked.isEmpty();
    });
    spin(300);
    auto asked = [&] {
        std::lock_guard l(src.mu);
        return src.asked.size();
    };
    const auto n = asked();
    auto feed = [&](const QString& state) {
        rig.hub.publish(hub::FeedStatusTopic{rig.in.id}, hub::FeedStatus{rig.in.id, state, {}});
        spin(100);
    };
    feed("live");
    wait_for([&] { return asked() > n; });
    spin(200);
    REQUIRE(asked() == n + 1);  // the first live status: the regular session so far is fetched again once
    {
        std::lock_guard l(src.mu);
        const auto r = src.asked.last();
        CHECK(r.first % 86400000LL == 0);  // from the session's start (midnight UTC here)
        CHECK(r.first > QDateTime::currentMSecsSinceEpoch() - 86400000LL);
    }
    feed("live");
    spin(200);
    CHECK(asked() == n + 1);  // an unbroken live stream costs no additional fetch
    feed("connecting");   // the stream dropped...
    spin(50);
    const Millis lost = QDateTime::currentMSecsSinceEpoch();
    feed("live");         // ... and came back: one fetch of the gap
    wait_for([&] { return asked() > n + 1; });
    spin(200);
    REQUIRE(asked() == n + 2);
    {
        std::lock_guard l(src.mu);
        const auto r = src.asked.last();
        CHECK(r.first <= lost - 60000 + 1000);
        CHECK(r.first >= lost - 5 * 60000);
    }
    feed("live");
    spin(200);
    CHECK(asked() == n + 2);
}

TEST_CASE("the first live status outside a regular session fetches nothing", "[history][live]") {
    HistRig rig;
    known_hours_all_day(rig.cal, true);  // a holiday whenever the test runs
    RecordingHistory src;
    history::HistoryService hist(*rig.s.market, rig.cal, rig.master, rig.hub);
    hist.set_provider(&src);
    hist.open(SeriesKey{rig.in.id, Interval::M1, SessionMode::Regular});
    wait_for([&] {
        std::lock_guard l(src.mu);
        return !src.asked.isEmpty();
    });
    spin(300);
    auto asked = [&] {
        std::lock_guard l(src.mu);
        return src.asked.size();
    };
    const auto n = asked();
    REQUIRE(n > 0);
    rig.hub.publish(hub::FeedStatusTopic{rig.in.id}, hub::FeedStatus{rig.in.id, "live", {}});
    spin(600);
    CHECK(asked() == n);
}


TEST_CASE("streamed final minutes are stored only in a series of the same provider", "[history][live]") {
    HistRig rig;
    RecordingHistory src;  // id "test"
    history::HistoryService hist(*rig.s.market, rig.cal, rig.master, rig.hub);
    hist.set_provider(&src);
    const SeriesKey key{rig.in.id, Interval::M1, SessionMode::Regular};
    hist.open(key);
    wait_for([&] {
        std::lock_guard l(src.mu);
        return !src.asked.isEmpty();
    });
    spin(300);
    const auto sid = hist.series_id(rig.in, SourceInterval::M1, false);
    REQUIRE(sid);
    const auto before = rig.s.market->bar_count(sid);
    const Millis minute = (QDateTime::currentMSecsSinceEpoch() / 60000 - 3) * 60000;
    auto send = [&](const QString& provider, Millis t, quint64 generation = 0) {
        hub::LiveBar lb;
        lb.instrument = rig.in.id;
        lb.bar = bar(t, 5, 6, 4, 5.5);
        lb.final = true;
        lb.closed = true;
        lb.provider = provider;
        lb.generation = generation;
        rig.hub.publish(hub::LiveBarTopic{rig.in.id}, lb);
        spin(100);
        rig.s.market->writer().flush();
    };
    send("other", minute);  // e.g. Alpaca live bars over IB history: an overlay only
    CHECK(rig.s.market->bar_count(sid) == before);
    send("test", minute);
    CHECK(rig.s.market->bar_count(sid) == before + 1);
    const auto stored = rig.s.market->last_bar(sid);
    REQUIRE(stored);
    CHECK(stored->status == 0);  // final
    // A late bar from a previous generation is dropped.
    rig.hub.publish(hub::LiveGenerationTopic{}, quint64(7));
    spin(20);
    send("test", minute + 60000, 6);
    CHECK(rig.s.market->bar_count(sid) == before + 1);
    send("test", minute + 60000, 7);
    CHECK(rig.s.market->bar_count(sid) == before + 2);
}


namespace {
// 1-minute bars up to and including the minute in progress, as Alpaca answers (its t_end is ahead).
struct InProgressHistory final : market::IHistoryProvider {
    QString id() const override { return "test"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    QString feed(const Instrument&) const override { return "test"; }
    void fetch(const Instrument&, SourceInterval iv, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        market::FetchResult r;
        const Millis now = QDateTime::currentMSecsSinceEpoch();
        if (iv == SourceInterval::M1)
            for (Millis t = std::max(from, now - 3 * 3600000LL) / 60000 * 60000; t < std::min(to, now); t += 60000)
                r.bars.push_back(bar(t, 20, 21, 19, 20, 100));
        if (r.bars.isEmpty()) r.error = market::FetchError::NoData;
        done(std::move(r));
    }
};

// Stocks always read back from the store as "US", so the tests that follow the wall clock replace
// those hours: every day, all day (UTC).
void trade_all_day(market::MarketCalendar& cal) {
    market::ExchangeSessions s = market::builtin_sessions("TEST");
    s.regular.day_mask = 0x7F;
    s.extended = s.regular;
    cal.override_sessions("US", s);
}
}  // namespace

TEST_CASE("live minutes move the bar still forming on charts above 1 minute", "[history][live]") {
    const int minute_of_day = QDateTime::currentDateTimeUtc().time().hour() * 60 + QDateTime::currentDateTimeUtc().time().minute();
    if (minute_of_day < 5 || minute_of_day > 1430) SKIP("too close to the UTC day boundary");
    TempStores ts;
    hub::DataHub hub;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    trade_all_day(cal);
    market::InstrumentMaster master(*ts.market);
    Instrument in;
    in.code = "LIVE5";
    in.id = master.ensure(in);
    InProgressHistory src;
    history::HistoryService hist(*ts.market, cal, master, hub);
    hist.set_provider(&src);
    for (Interval iv : {Interval::M5, Interval::M1}) {
        CAPTURE(int(iv));
        const SeriesKey key{in.id, iv, SessionMode::Regular};
        hist.open(key);
        for (int i = 0; i < 200 && !(hist.snapshot(key) && !hist.snapshot(key)->bars.isEmpty()); ++i) spin(20);
        REQUIRE(hist.snapshot(key));
        REQUIRE_FALSE(hist.snapshot(key)->bars.isEmpty());
        const Millis now = QDateTime::currentMSecsSinceEpoch();
        auto send = [&](Millis t, double h, double c) {
            hub::LiveBar lb;
            lb.instrument = in.id;
            lb.bar = bar(t, 20, h, 19, c, 7);
            lb.bar.status = kBarProvisional;
            lb.provider = "test";
            hub.publish(hub::LiveBarTopic{in.id}, lb);
            spin(50);
        };
        const Millis minute = now / 60000 * 60000;
        send(minute - 10 * 60000, 500, 400);  // long since in history: ignored
        auto s = hist.snapshot(key);
        CHECK(s->at(s->count() - 1).h < 100);
        send(minute, 30, 25);  // the minute in progress (the history ends inside it)
        s = hist.snapshot(key);
        const BarRec& last = s->at(s->count() - 1);
        CHECK(last.h == 30);
        CHECK(last.c == 25);
        CHECK(last.t <= minute);
        CHECK(last.t_end > minute);
        // Its volume is partly in the history bar already: not added again.
        const BarRec& hist_last = s->bars.back();
        CHECK(last.v == hist_last.v);
        hist.close(key);
    }
}

TEST_CASE("a late final bar corrects its own minute instead of appending another bar", "[history][live]") {
    const int minute_of_day = QDateTime::currentDateTimeUtc().time().hour() * 60 + QDateTime::currentDateTimeUtc().time().minute();
    if (minute_of_day < 5 || minute_of_day > 1420) SKIP("too close to the UTC day boundary");
    TempStores ts;
    hub::DataHub hub;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    trade_all_day(cal);
    market::InstrumentMaster master(*ts.market);
    Instrument in;
    in.code = "LATE1";
    in.id = master.ensure(in);
    InProgressHistory src;
    history::HistoryService hist(*ts.market, cal, master, hub);
    hist.set_provider(&src);
    for (Interval iv : {Interval::M1, Interval::M5}) {
        CAPTURE(int(iv));
        const SeriesKey key{in.id, iv, SessionMode::Regular};
        hist.open(key);
        for (int i = 0; i < 200 && !(hist.snapshot(key) && !hist.snapshot(key)->bars.isEmpty()); ++i) spin(20);
        REQUIRE(hist.snapshot(key));
        const Millis next = (QDateTime::currentMSecsSinceEpoch() / 60000 + 1) * 60000;  // after the history
        auto send = [&](Millis t, double c, bool final) {
            hub::LiveBar lb;
            lb.instrument = in.id;
            lb.bar = bar(t, 20, std::max(20.0, c), std::min(20.0, c), c, 10);
            lb.bar.status = final ? 0 : kBarProvisional;
            lb.final = final;
            lb.closed = final;
            lb.from_trades = !final;
            lb.provider = "test";
            hub.publish(hub::LiveBarTopic{in.id}, lb);
            spin(30);
        };
        send(next, 21, false);           // minute k from the trades
        send(next + 60000, 22, false);   // minute k+1 opens
        send(next, 23, true);            // minute k's final bar arrives late
        send(next + 60000, 24, false);   // minute k+1 goes on
        const auto s = hist.snapshot(key);
        // The tail is ascending with one bar per bucket.
        for (int i = 1; i < s->tail.size(); ++i) CHECK(s->tail[i].t > s->tail[i - 1].t);
        if (iv == Interval::M1) {
            REQUIRE(s->tail.size() == 2);
            CHECK(s->tail[0].t == next);
            CHECK(s->tail[0].c == 23);  // corrected by the final bar
            CHECK(s->tail[1].c == 24);
        } else {
            CHECK(s->at(s->count() - 1).c == 24);
            for (int i = 0; i < s->count(); ++i)
                if (i + 1 < s->count()) CHECK(s->at(i + 1).t > s->at(i).t);
        }
        hist.close(key);
    }
}

TEST_CASE("a provider's own minute bar is shown over the one built from trades", "[history][live]") {
    const int minute_of_day = QDateTime::currentDateTimeUtc().time().hour() * 60 + QDateTime::currentDateTimeUtc().time().minute();
    if (minute_of_day < 5 || minute_of_day > 1420) SKIP("too close to the UTC day boundary");
    TempStores ts;
    hub::DataHub hub;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    trade_all_day(cal);
    market::InstrumentMaster master(*ts.market);
    Instrument in;
    in.code = "MIX1";
    in.id = master.ensure(in);
    InProgressHistory src;
    history::HistoryService hist(*ts.market, cal, master, hub);
    hist.set_provider(&src);
    const SeriesKey key{in.id, Interval::M1, SessionMode::Regular};
    hist.open(key);
    for (int i = 0; i < 200 && !(hist.snapshot(key) && !hist.snapshot(key)->bars.isEmpty()); ++i) spin(20);
    REQUIRE(hist.snapshot(key));
    const Millis next = (QDateTime::currentMSecsSinceEpoch() / 60000 + 1) * 60000;  // after the history
    auto send = [&](double o, double h, double l, double c, double v, bool trades, bool final) {
        hub::LiveBar lb;
        lb.instrument = in.id;
        lb.bar = bar(next, o, h, l, c, v);
        lb.bar.status = final ? 0 : kBarProvisional;
        lb.final = final;
        lb.closed = final;
        lb.from_trades = trades;
        lb.provider = "test";
        hub.publish(hub::LiveBarTopic{in.id}, lb);
        spin(30);
    };
    auto shown = [&] {
        const auto s = hist.snapshot(key);
        REQUIRE(s->tail.size() == 1);
        return s->tail[0];
    };
    send(20, 22, 19, 21, 500, false, false);       // the provider's forming bar (IB keepUpToDate)
    // Trades since, with an off-price print the provider's bars leave out (a high of 25, a low of 17).
    send(20.5, 25, 17, 21.5, 40, true, false);
    BarRec b = shown();
    CHECK(b.o == 20);
    CHECK(b.h == 22);  // no tail from the trades' own high or low
    CHECK(b.l == 19);
    CHECK(b.c == 21.5);  // the newer close
    CHECK(b.v == 500);   // the provider's volume, not the trades'
    send(20.5, 25, 17, 22.3, 45, true, false);     // a close above the provider's high stretches the bar to it
    b = shown();
    CHECK(b.o == 20);
    CHECK(b.h == 22.3);
    CHECK(b.l == 19);
    CHECK(b.c == 22.3);
    CHECK(b.v == 500);
    send(20, 22.4, 19, 22.1, 520, false, false);   // the provider's next update: its bar again
    b = shown();
    CHECK(b.h == 22.4);
    CHECK(b.l == 19);
    CHECK(b.c == 22.1);
    CHECK(b.v == 520);
    send(20, 22.4, 19, 22, 530, false, true);      // the provider's final bar
    send(20.5, 23, 18, 22.6, 50, true, false);     // a late bar from trades for the same minute
    send(20, 22.9, 18.5, 22.8, 540, false, false); // a late forming bar for it
    b = shown();
    CHECK(b.o == 20);
    CHECK(b.h == 22.4);
    CHECK(b.l == 19);
    CHECK(b.c == 22);
    CHECK(b.v == 530);  // the final bar, as it is
    hist.close(key);
}

TEST_CASE("indicators line up with the chart's bars, with the forming bar left to the live feed", "[history][live][indicators]") {
    const QTime now_t = QDateTime::currentDateTimeUtc().time();
    const int minute_of_day = now_t.hour() * 60 + now_t.minute();
    if (minute_of_day < 65 || minute_of_day > 1420) SKIP("too close to the UTC day boundary");
    if (now_t.second() > 50) spin((61 - now_t.second()) * 1000);  // keep the test inside one minute
    TempStores ts;
    hub::DataHub hub;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    trade_all_day(cal);
    market::InstrumentMaster master(*ts.market);
    Instrument in;
    in.code = "IND1";
    in.id = master.ensure(in);
    InProgressHistory src;
    history::HistoryService hist(*ts.market, cal, master, hub);
    hist.set_provider(&src);
    indicators::StoreMarketDataProvider provider(hist, master, cal);
    const Millis minute = QDateTime::currentMSecsSinceEpoch() / 60000 * 60000;
    for (Interval iv : {Interval::M1, Interval::M2, Interval::M5, Interval::H1}) {
        for (const bool live_first : {false, true}) {
            CAPTURE(int(iv), live_first);
            const SeriesKey key{in.id, iv, SessionMode::Regular};
            hist.open(key);
            for (int i = 0; i < 200 && !(hist.snapshot(key) && !hist.snapshot(key)->bars.isEmpty()); ++i) spin(20);
            REQUIRE(hist.snapshot(key));
            auto live = [&](double c) {
                hub::LiveBar lb;
                lb.instrument = in.id;
                lb.bar = bar(minute, 20, std::max(20.0, c), 19, c, 50);
                lb.bar.status = kBarProvisional;
                lb.provider = "test";
                hub.publish(hub::LiveBarTopic{in.id}, lb);
                spin(100);
            };
            if (live_first) live(21);  // the study loads after the live feed has started
            indicators::StudyContext c;
            c.instrument = master.by_id(in.id).value();
            c.interval = iv;
            auto loaded = provider.load_bars(indicators::to_ntf_context(c), {});
            REQUIRE(loaded);
            std::vector<trading::data::DataEvent> evs;
            auto sid = provider.subscribe(indicators::to_ntf_context(c), [&](const trading::data::DataEvent& e) { evs.push_back(e); });
            REQUIRE(sid);
            live(22);
            const auto s = hist.snapshot(key);
            REQUIRE(s);
            // History holds every bar but the forming one, which the live feed opens: the study then
            // has exactly the chart's bars, so its values sit under the right ones.
            REQUIRE(s->count() >= 2);
            const BarRec forming = s->at(s->count() - 1);
            CHECK(forming.t <= minute);
            CHECK(forming.t_end > minute);
            REQUIRE(int(loaded.value().size()) == s->count() - 1);
            CHECK(loaded.value().back().time_open == s->at(s->count() - 2).t);
            REQUIRE_FALSE(evs.empty());
            CHECK(evs.back().bar.time_open == forming.t);
            provider.unsubscribe(sid.value());
            hist.close(key);
            spin(50);
        }
    }
}

TEST_CASE("a chart reopened from the cache keeps every bar when the next bucket's live minutes arrive", "[history][live]") {
    const QTime now_t = QDateTime::currentDateTimeUtc().time();
    const int minute_of_day = now_t.hour() * 60 + now_t.minute();
    if (minute_of_day < 65 || minute_of_day > 1410) SKIP("too close to the UTC day boundary");
    if (now_t.second() > 50) spin((61 - now_t.second()) * 1000);
    TempStores ts;
    hub::DataHub hub;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    trade_all_day(cal);
    market::InstrumentMaster master(*ts.market);
    Instrument in;
    in.code = "REOPEN1";
    in.id = master.ensure(in);
    InProgressHistory src;
    history::HistoryService hist(*ts.market, cal, master, hub);
    hist.set_provider(&src);
    const SeriesKey key{in.id, Interval::M5, SessionMode::Regular};
    auto wait_loaded = [&] {
        for (int i = 0; i < 200 && !(hist.snapshot(key) && !hist.snapshot(key)->bars.isEmpty() && hist.snapshot(key)->pending.isEmpty()); ++i) spin(20);
    };
    auto send = [&](Millis t, double c) {
        hub::LiveBar lb;
        lb.instrument = in.id;
        lb.bar = bar(t, c, c + 1, c - 1, c, 10);
        lb.bar.status = kBarProvisional;
        lb.provider = "test";
        hub.publish(hub::LiveBarTopic{in.id}, lb);
        spin(50);
    };
    const Millis minute = QDateTime::currentMSecsSinceEpoch() / 60000 * 60000;
    const Millis bucket = minute / 300000 * 300000;  // all-day UTC trading: 5m buckets are clock-aligned
    hist.open(key);
    wait_loaded();
    REQUIRE(hist.snapshot(key));
    send(minute, 30);  // merges into the history's newest bucket
    const int before = hist.snapshot(key)->count();
    REQUIRE(before > 0);
    CHECK(hist.snapshot(key)->at(before - 1).t == bucket);
    hist.close(key);
    // Reopened (e.g. from the watchlist), then the next bucket's first live minute arrives.
    {
        QObject quiet;
        Millis last = QDateTime::currentMSecsSinceEpoch();
        QObject::connect(&hist, &history::HistoryService::series_updated, &quiet, [&] { last = QDateTime::currentMSecsSinceEpoch(); });
        hist.open(key);
        for (int i = 0; i < 100 && QDateTime::currentMSecsSinceEpoch() - last < 500; ++i) spin(20);
    }
    send(bucket + 300000, 40);
    const auto s = hist.snapshot(key);
    REQUIRE(s);
    const int n = s->count();
    REQUIRE(n >= 2);
    CHECK(s->at(n - 1).t == bucket + 300000);
    CHECK(s->at(n - 2).t == bucket);  // the bucket before it is still there
    for (int i = 1; i < n; ++i) CHECK(s->at(i).t > s->at(i - 1).t);
    hist.close(key);
}

namespace {
// A stock that trades all day, with stored daily and 1-minute bars, and final 1-minute coverage up to `covered`, and no provider.
struct LiveCopyRig {
    TempStores ts;
    hub::DataHub hub;
    market::MarketCalendar cal{*ts.market, SWA_TEST_TZDATA};
    market::InstrumentMaster master{*ts.market};
    Instrument in;
    history::HistoryService hist{*ts.market, cal, master, hub};
    Millis minute = QDateTime::currentMSecsSinceEpoch() / 60000 * 60000;  // the minute now
    LiveCopyRig(Millis days, Millis last_bar_end, Millis covered) {
        known_hours_all_day(cal);
        in.code = "COPY1";
        in.id = master.ensure(in);
        const auto sid = hist.series_id(in, SourceInterval::M1);
        QVector<BarRec> bars;
        for (Millis t = minute - days * 86400000; t < last_bar_end; t += 60000) bars << bar(t, 10, 11, 9, 10.5);
        ts.market->write_bars(sid, bars);
        ts.market->add_coverage(sid, minute - days * 86400000, covered, store::CoverageStatus::Final);
        QVector<BarRec> daily;
        for (Millis k = days; k > 0; --k)
            daily << bar(cal.daily_bar_time("US", cal.trading_date("US", minute - k * 86400000)), 10, 11, 9, 10.5, 100, 86400000);
        ts.market->write_bars(hist.series_id(in, SourceInterval::D1), daily);
    }
    void open(const SeriesKey& key) {
        hist.open(key);
        wait_for([&] { return hist.snapshot(key) && !hist.snapshot(key)->bars.isEmpty(); });
        spin(100);
    }
    void trade(Millis t, double c) {
        hub::LiveBar lb;
        lb.instrument = in.id;
        lb.bar = bar(t, c, c, c, c, 10);
        lb.bar.status = kBarProvisional;
        lb.from_trades = true;
        hub.publish(hub::LiveBarTopic{in.id}, lb);
    }
};
}  // namespace

TEST_CASE("a live trade shares the series' history bars instead of copying them", "[history][live]") {
    const int minute_of_day = QDateTime::currentDateTimeUtc().time().hour() * 60 + QDateTime::currentDateTimeUtc().time().minute();
    if (minute_of_day < 5 || minute_of_day > 1430) SKIP("too close to the UTC day boundary");
    const Millis now = QDateTime::currentMSecsSinceEpoch() / 60000 * 60000;
    LiveCopyRig rig(3, now, now);
    for (const Interval iv : {Interval::M1, Interval::M5, Interval::D1}) {
        INFO(interval_name(iv).toStdString());
        const SeriesKey key{rig.in.id, iv, SessionMode::Regular};
        rig.open(key);
        const auto loaded = rig.hist.snapshot(key);
        REQUIRE(loaded);
        REQUIRE_FALSE(loaded->bars.isEmpty());
        auto before = loaded;
        for (int i = 1; i <= 3; ++i) {
            rig.trade(rig.minute + 60000, 20 + i);
            spin(20);
            const auto after = rig.hist.snapshot(key);
            REQUIRE(after != before);  // a new snapshot with the trade in it
            REQUIRE_FALSE(after->tail.isEmpty());
            CHECK(after->tail.constLast().c == 20 + i);
            CHECK(after->bars.constData() == loaded->bars.constData());  // over the same history, not a copy
            before = after;
        }
        CHECK(loaded->tail.isEmpty());  // a snapshot handed out earlier never changes
        rig.hist.close(key);
    }
}

TEST_CASE("placeholders at the end of the history give way to the live bars that overtake them", "[history][live][gaps]") {
    const int minute_of_day = QDateTime::currentDateTimeUtc().time().hour() * 60 + QDateTime::currentDateTimeUtc().time().minute();
    if (minute_of_day < 70 || minute_of_day > 1430) SKIP("too close to the UTC day boundary");
    const Millis now = QDateTime::currentMSecsSinceEpoch() / 60000 * 60000;
    LiveCopyRig rig(1, now - 60 * 60000, now);  // the last hour is covered but has no bars
    const SeriesKey key{rig.in.id, Interval::M1, SessionMode::Regular};
    rig.open(key);
    const auto loaded = rig.hist.snapshot(key);
    REQUIRE(loaded);
    REQUIRE(loaded->missing_slots > 30);
    REQUIRE(is_placeholder(loaded->bars.constLast()));
    const int missing = loaded->missing_slots, count = loaded->count();
    const Millis t = now - 20 * 60000;
    int overtaken = 0;
    for (const auto& b : loaded->bars) overtaken += b.t >= t;
    REQUIRE(overtaken > 0);
    rig.trade(t, 20);
    spin(20);
    const auto s = rig.hist.snapshot(key);
    CHECK(s->missing_slots == missing - overtaken);
    CHECK(s->count() == count - overtaken + 1);
    CHECK(s->at(s->count() - 1).t == t);
    CHECK(s->at(s->count() - 1).c == 20);
    CHECK(s->at(s->count() - 2).t == t - 60000);
    CHECK(is_placeholder(s->at(s->count() - 2)));  // the ones before the live bar stay
    // The snapshot handed out before is as it was.
    CHECK(loaded->missing_slots == missing);
    CHECK(loaded->count() == count);
    rig.hist.close(key);
}

namespace {
// Answers when told to, and records what it was asked with.
struct HeldHistory final : market::IHistoryProvider {
    struct Ask {
        InstrumentId id;
        int priority;
        Millis from, to;
        std::function<void(market::FetchResult)> done;
    };
    std::mutex m;
    std::vector<Ask> asks;
    QVector<QPair<InstrumentId, int>> raised;
    QString id() const override { return "test"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    QString feed(const Instrument&) const override { return "test"; }
    void fetch(const Instrument& in, SourceInterval, Millis from, Millis to, int priority, std::function<void(market::FetchResult)> done) override {
        std::lock_guard l(m);
        asks.push_back({in.id, priority, from, to, std::move(done)});
    }
    void raise_priority(const Instrument& in, int priority) override {
        std::lock_guard l(m);
        raised.push_back({in.id, priority});
    }
    int count() {
        std::lock_guard l(m);
        return int(asks.size());
    }
    int asked_priority(int i) {
        std::lock_guard l(m);
        return asks[size_t(i)].priority;
    }
    // The priorities raised to, each once: a load that was about to ask may repeat a chart's raise.
    QSet<int> raised_to() {
        std::lock_guard l(m);
        QSet<int> out;
        for (const auto& r : raised) out.insert(r.second);
        return out;
    }
    void answer(int i) {
        Ask a;
        {
            std::lock_guard l(m);
            a = asks[size_t(i)];
        }
        market::FetchResult r;
        r.error = market::FetchError::None;
        for (Millis t = a.to - 5 * 86400000LL; t < a.to; t += 86400000LL) r.bars.push_back(bar(t, 1, 2, 0.5, 1.5));
        a.done(std::move(r));
    }
};
}  // namespace

namespace {
// Daily bars as brokers give them: only those that start inside the range asked for. Each closes at 20.
struct DailyHistory final : market::IHistoryProvider {
    QVector<Millis> days;  // the bars' times
    std::atomic<bool> fail_next{false};
    std::mutex m;
    QVector<history::Range> asked;
    QString id() const override { return "test"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    QString feed(const Instrument&) const override { return "test"; }
    void fetch(const Instrument&, SourceInterval, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        market::FetchResult r;
        {
            std::lock_guard l(m);
            asked.push_back({from, to});
        }
        if (fail_next.exchange(false)) {
            r.error = market::FetchError::Disconnected;
            return done(std::move(r));
        }
        for (const Millis t : days)
            if (t >= from && t < to) r.bars.push_back(bar(t, 10, 21, 9, 20, 1000, 86400000));
        if (r.bars.isEmpty()) r.error = market::FetchError::NoData;
        done(std::move(r));
    }
    int count() {
        std::lock_guard l(m);
        return int(asked.size());
    }
};

// A stock whose time zone makes it noon now, with a session every day from 08:00 to `close`: today's bar can be a part of its
// session whatever the hour the test runs at.
struct DailyRig : HistRig {
    static constexpr Millis kDay = 86400000, kMinute = 60000;
    DailyHistory src;
    std::unique_ptr<history::HistoryService> hist;
    SeriesKey key{in.id, Interval::D1, SessionMode::Regular};
    Millis now = QDateTime::currentMSecsSinceEpoch();
    Millis today;  // today's bar
    explicit DailyRig(int closed_minutes_ago) {
        in.synthetic = true;  // no split check, which would ask the provider too
        in.id = master.ensure(in);
        const int offset = 12 - int(now / 3600000 % 24);
        market::ExchangeSessions s = market::builtin_sessions("TEST");
        s.timezone = QString("Etc/GMT%1%2").arg(offset >= 0 ? "-" : "+").arg(std::abs(offset));
        const int minute = 12 * 60 + int(now / kMinute % 60);
        s.regular.zone = s.timezone.toStdString();
        s.regular.segments = {{480, minute - closed_minutes_ago}};
        s.regular.day_mask = 0x7F;
        s.extended = s.regular;
        s.hours_known = true;
        cal.override_sessions("US", s);
        today = cal.daily_bar_time("US", cal.trading_date("US", now));
        for (int i = 4000; i >= 0; --i) src.days << today - i * kDay;
        hist = std::make_unique<history::HistoryService>(*s_market(), cal, master, hub);
        hist->set_provider(&src);
    }
    store::MarketStore* s_market() { return s.market.get(); }
    // What a fetch at `at` left: every bar up to then, the last one partial (closing at 15), and its coverage.
    void fetched(Millis at) {
        const auto sid = hist->series_id(in, SourceInterval::D1);
        QVector<BarRec> bars;
        for (const Millis t : src.days)
            if (t < at) bars.push_back(bar(t, 10, 21, 9, 20, 1000, kDay));
        bars.back().c = 15;
        for (auto& b : bars) b.status = b.t_end > at - 30 * kMinute ? kBarProvisional : 0;
        REQUIRE(s_market()->write_bars(sid, bars));
        s_market()->add_coverage(sid, src.days.first(), at - 30 * kMinute, store::CoverageStatus::Final);
        s_market()->add_coverage(sid, at - 30 * kMinute, at, store::CoverageStatus::Provisional);
    }
    double close_of(Millis t) {
        const auto snap = hist->snapshot(key);
        const auto* b = snap ? bar_at(snap, t) : nullptr;
        return b ? b->c : kNaN;
    }
    bool loaded() { return hist->snapshot(key) && hist->snapshot(key)->pending.isEmpty(); }
    bool revised = false;  // whether the last load said that bars already on show changed
    void load() {
        const int before = src.count();
        int updates = 0;  // the store's bars, then the fetched ones: a second load has a snapshot from the start
        revised = false;
        QObject here;
        QObject::connect(hist.get(), &history::HistoryService::series_updated, &here, [&](const SeriesKey& k, bool r) {
            if (!(k == key)) return;
            ++updates;
            revised = revised || r;
        });
        hist->open(key);
        wait_for([&] { return updates > 0 && loaded(); });
        spin(100);
        CHECK(updates > 0);
        CHECK(loaded());
        hist->close(key);
        spin(50);
        requests = src.count() - before;
    }
    int requests = 0;
};
}  // namespace

TEST_CASE("a daily bar first loaded while its session was open is asked for again the next day", "[history][daily]") {
    DailyRig rig(-120);  // today's session is open
    rig.fetched(rig.today - DailyRig::kDay + 90 * DailyRig::kMinute);
    rig.load();
    CHECK(rig.requests == 1);
    CHECK(rig.close_of(rig.today - DailyRig::kDay) == 20);
    CHECK(rig.close_of(rig.today) == 20);
    // Nothing more to ask: today's bar is as new as a chart needs while the session is open.
    rig.load();
    CHECK(rig.requests == 0);
}

TEST_CASE("a daily bar loaded during the session is asked for again once that has closed", "[history][daily]") {
    SECTION("closed ten minutes ago, last asked for an hour before that") {
        DailyRig rig(10);
        rig.fetched(rig.now - 70 * DailyRig::kMinute);
        rig.load();
        CHECK(rig.requests == 1);
        CHECK(rig.close_of(rig.today) == 20);
        rig.load();
        CHECK(rig.requests == 0);
    }
    SECTION("still open: the stream keeps it current, and no request is made") {
        DailyRig rig(-30);
        rig.fetched(rig.now - 70 * DailyRig::kMinute);
        rig.load();
        CHECK(rig.requests == 0);
    }
    SECTION("asked for after the close already") {
        DailyRig rig(100);
        rig.fetched(rig.now - 60 * DailyRig::kMinute);
        rig.load();
        CHECK(rig.requests == 0);
    }
}

TEST_CASE("a corrected last day is reported as revised on daily, weekly and monthly charts, so indicators follow", "[history][daily]") {
    // The count of bars stays the same, and none older than the last one on show arrives.
    const auto iv = GENERATE(Interval::D1, Interval::W1, Interval::MN1);
    INFO(interval_name(iv).toStdString());
    DailyRig rig(10);
    rig.key.interval = iv;
    rig.fetched(rig.now - 70 * DailyRig::kMinute);
    // Nothing before the first bar: a weekly or monthly chart reaches further back than the bars here.
    rig.s_market()->add_coverage(rig.hist->series_id(rig.in, SourceInterval::D1), rig.today - 20000 * DailyRig::kDay, rig.src.days.first(),
                                 store::CoverageStatus::Empty);
    rig.load();
    REQUIRE(rig.requests == 1);
    REQUIRE(rig.hist->snapshot(rig.key)->bars.last().c == 20);
    CHECK(rig.revised);
    // Asked for again and unchanged: nothing to calculate again.
    rig.hist->open(rig.key);
    spin(50);
    bool again = false;
    int updates = 0;
    QObject here;
    QObject::connect(rig.hist.get(), &history::HistoryService::series_updated, &here, [&](const SeriesKey&, bool r) {
        ++updates;
        again = again || r;
    });
    const int before = rig.src.count();
    rig.hist->reconcile(rig.in.id, rig.now - 5 * DailyRig::kMinute, rig.now);
    wait_for([&] { return rig.src.count() > before && updates >= 2; });
    CHECK(rig.src.count() == before + 1);
    CHECK(updates >= 2);
    CHECK_FALSE(again);
}

TEST_CASE("a stream gap asks an open daily chart's day again from its bar on", "[history][daily]") {
    DailyRig rig(-30);
    rig.fetched(rig.now - 40 * DailyRig::kMinute);
    rig.hist->open(rig.key);
    wait_for([&] { return rig.loaded(); });
    spin(100);
    REQUIRE(rig.src.count() == 0);
    REQUIRE(rig.close_of(rig.today) == 15);
    rig.hist->reconcile(rig.in.id, rig.now - 5 * DailyRig::kMinute, rig.now);
    wait_for([&] { return rig.close_of(rig.today) == 20; });
    CHECK(rig.close_of(rig.today) == 20);
    REQUIRE(rig.src.count() == 1);
    std::lock_guard l(rig.src.m);
    CHECK(rig.src.asked.last().from == rig.today);
}

TEST_CASE("part-day bars that an older version left behind are asked for again, once", "[history][daily]") {
    DailyRig rig(-120);
    const auto sid = rig.hist->series_id(rig.in, SourceInterval::D1);
    const Millis old = rig.today - 9 * DailyRig::kDay, older = rig.today - 40 * DailyRig::kDay;
    QVector<BarRec> bars;
    for (const Millis t : rig.src.days) {
        bars.push_back(bar(t, 10, 21, 9, t == old || t == older ? 15 : 20, 1000, DailyRig::kDay));
        if (t == old || t == older || t >= rig.today) bars.back().status = kBarProvisional;
    }
    REQUIRE(rig.s_market()->write_bars(sid, bars));
    rig.s_market()->add_coverage(sid, rig.src.days.first(), rig.now, store::CoverageStatus::Final);
    SECTION("the provider has them") {
        rig.load();
        CHECK(rig.requests == 1);  // one request for both
        CHECK(rig.close_of(old) == 20);
        CHECK(rig.close_of(older) == 20);
        rig.load();
        CHECK(rig.requests == 0);
    }
    SECTION("the request fails: asked for again at the next opening") {
        rig.src.fail_next = true;
        rig.load();
        CHECK(rig.requests == 1);
        CHECK(rig.close_of(old) == 15);
        rig.load();
        CHECK(rig.requests == 1);
        CHECK(rig.close_of(old) == 20);
    }
    SECTION("the provider doesn't: not asked at every opening") {
        rig.src.days.clear();
        rig.load();
        CHECK(rig.requests == 1);
        CHECK(rig.close_of(old) == 15);
        rig.load();
        CHECK(rig.requests == 0);
    }
}

TEST_CASE("only the series closed most recently stay in memory, and an older one opens again from the store", "[history][cache]") {
    HistRig rig;
    ScriptedHistory src;
    src.error = market::FetchError::None;
    history::HistoryService hist(*rig.s.market, rig.cal, rig.master, rig.hub);
    hist.set_provider(&src);
    constexpr int kept = history::HistoryService::kClosedKept;
    const SeriesKey stays{rig.in.id, Interval::D1, SessionMode::Regular};
    auto loaded = [&](const SeriesKey& k) { return hist.snapshot(k) && !hist.snapshot(k)->bars.isEmpty() && hist.snapshot(k)->pending.isEmpty(); };
    hist.open(stays);  // open all along: never dropped, however old
    wait_for([&] { return loaded(stays); });
    QVector<SeriesKey> keys;
    QVector<BarRec> first_bars;
    for (int i = 0; i < kept + 6; ++i) {
        Instrument in;
        in.code = QString("EVICT%1").arg(i);
        in.synthetic = true;  // no split check, which would ask the provider two seconds on
        in.id = rig.master.ensure(in);
        keys << SeriesKey{in.id, Interval::D1, SessionMode::Regular};
        hist.open(keys.back());
        wait_for([&] { return loaded(keys.back()); });
        REQUIRE(loaded(keys.back()));
        if (i == 0) first_bars = hist.snapshot(keys[0])->bars;
        hist.close(keys.back());
    }
    wait_for([&] { return hist.cached_series() == kept + 1; });
    CHECK(hist.cached_series() == kept + 1);
    CHECK(loaded(stays));
    for (int i = 0; i < 6; ++i) CHECK_FALSE(hist.snapshot(keys[i]));       // the oldest are gone
    for (int i = 6; i < keys.size(); ++i) CHECK(hist.snapshot(keys[i]));   // the newest are kept
    const int asked = src.calls;
    hist.open(keys[0]);
    wait_for([&] { return loaded(keys[0]); });
    REQUIRE(loaded(keys[0]));
    const auto again = hist.snapshot(keys[0])->bars;
    REQUIRE(again.size() == first_bars.size());
    for (int i = 0; i < again.size(); ++i) CHECK((again[i].t == first_bars[i].t && again[i].c == first_bars[i].c));
    CHECK(src.calls == asked);  // from the store
    hist.close(keys[0]);
    wait_for([&] { return hist.cached_series() == kept + 1; });  // a load is over a moment after its bars are shown
    CHECK(hist.cached_series() == kept + 1);
}

TEST_CASE("a series closed while it loads stays until the load ends, and its bars are stored", "[history][cache]") {
    HistRig rig;
    HeldHistory src;
    history::HistoryService hist(*rig.s.market, rig.cal, rig.master, rig.hub);
    hist.set_provider(&src);
    constexpr int kept = history::HistoryService::kClosedKept;
    QVector<SeriesKey> keys;
    for (int i = 0; i < kept + 4; ++i) {
        Instrument in;
        in.code = QString("LATE%1").arg(i);
        in.synthetic = true;  // no split check, which would ask the provider two seconds on
        in.id = rig.master.ensure(in);
        keys << SeriesKey{in.id, Interval::D1, SessionMode::Regular};
        hist.open(keys.back());
        hist.close(keys.back());
    }
    wait_for([&] { return src.count() == keys.size(); });
    REQUIRE(src.count() == keys.size());
    CHECK(hist.cached_series() == keys.size());  // all still loading
    for (int i = 0; i < keys.size(); ++i) src.answer(i);
    wait_for([&] { return hist.cached_series() == kept; });
    CHECK(hist.cached_series() == kept);
    CHECK(src.count() == keys.size());  // nothing closed is asked for again
    for (const auto& k : keys) {
        const auto in = rig.master.by_id(k.instrument);
        CHECK(rig.s.market->bar_count(hist.series_id(*in, SourceInterval::D1, false)) == 5);
    }
    hist.reload(keys[0]);  // dropped: a late reload doesn't bring it back
    spin(50);
    CHECK(hist.cached_series() == kept);
}

TEST_CASE("a load keeps the priority it was opened with, and a chart raises one still running", "[history][priority]") {
    HistRig rig;
    HeldHistory src;
    history::HistoryService hist(*rig.s.market, rig.cal, rig.master, rig.hub);
    hist.set_provider(&src);
    const SeriesKey key{rig.in.id, Interval::D1, SessionMode::Regular};
    SECTION("a chart's is Interactive, and a second one raises nothing") {
        hist.open(key);
        wait_for([&] { return src.count() == 1; });
        REQUIRE(src.count() == 1);
        CHECK(src.asked_priority(0) == market::Interactive);
        hist.open(key);
        hist.open(key, market::PanelRefresh);
        CHECK(src.raised_to().isEmpty());
        src.answer(0);
    }
    SECTION("a background load is raised by a chart that opens it") {
        hist.open(key, market::PanelRefresh);
        wait_for([&] { return src.count() == 1; });
        REQUIRE(src.count() == 1);
        CHECK(src.asked_priority(0) == market::PanelRefresh);
        hist.open(key, market::PanelRefresh);
        CHECK(src.raised_to().isEmpty());
        hist.open(key);
        hist.open(key);
        CHECK(src.raised_to() == QSet<int>{int(market::Interactive)});
        src.answer(0);
        spin(100);
        CHECK(src.count() == 1);  // the same request: not asked for twice
    }
    SECTION("closed and opened again by a chart before the answer") {
        hist.open(key, market::PanelRefresh);
        wait_for([&] { return src.count() == 1; });
        REQUIRE(src.count() == 1);
        hist.close(key);
        hist.open(key);
        CHECK(src.raised_to() == QSet<int>{int(market::Interactive)});
        src.answer(0);
        wait_for([&] { return hist.snapshot(key) && !hist.snapshot(key)->bars.isEmpty(); });
        CHECK_FALSE(hist.snapshot(key)->bars.isEmpty());
    }
    SECTION("opened by a chart at once, before the load has asked") {
        hist.open(key, market::PanelRefresh);
        hist.open(key);
        wait_for([&] { return src.count() == 1; });
        REQUIRE(src.count() == 1);
        spin(50);
        // Either the request itself went out as Interactive, or it was raised after.
        CHECK((src.asked_priority(0) == market::Interactive || !src.raised_to().isEmpty()));
        src.answer(0);
    }
    SECTION("later loads of a series only the background has open stay in the background") {
        const Millis to = QDateTime::currentMSecsSinceEpoch() - 86400000, from = to - 86400000;
        auto idle = [&] { return hist.snapshot(key) && hist.snapshot(key)->pending.isEmpty(); };
        // Fetches a past day again, as after a gap in the stream, and answers it.
        auto again = [&](int nth) {
            spin(50);
            hist.reconcile(rig.in.id, from, to);
            wait_for([&] { return src.count() == nth + 1; });
            REQUIRE(src.count() == nth + 1);
            const int p = src.asked_priority(nth);
            src.answer(nth);
            wait_for(idle);
            return p;
        };
        hist.open(key, market::PanelRefresh);
        wait_for([&] { return src.count() == 1; });
        REQUIRE(src.count() == 1);
        src.answer(0);
        wait_for(idle);
        CHECK(again(1) == market::PanelRefresh);
        hist.open(key);  // a chart has it open too: as for any chart
        CHECK(again(2) == market::Conversion);
        hist.close(key);
        hist.close(key);
        spin(50);
        hist.open(key, market::PanelRefresh);  // the background alone again
        CHECK(again(3) == market::PanelRefresh);
    }
    spin(100);
}

// Prints what one live trade costs on the GUI thread (docs: the history bars must not be copied). Not a pass/fail test.
TEST_CASE("the cost of a live trade on charts with a long history", "[.bench][history]") {
    const Millis now = QDateTime::currentMSecsSinceEpoch() / 60000 * 60000;
    LiveCopyRig rig(30, now, now);
    for (const Interval iv : {Interval::M1, Interval::M5}) {
        const SeriesKey key{rig.in.id, iv, SessionMode::Regular};
        rig.open(key);
        std::vector<double> us;
        for (int round = 0; round < 9; ++round) {
            const int n = 1000;
            QElapsedTimer clock;
            clock.start();
            for (int i = 0; i < n; ++i) rig.trade(rig.minute + 60000, 20 + i * 0.001);
            QCoreApplication::processEvents();
            us.push_back(double(clock.nsecsElapsed()) / 1000 / n);
        }
        std::sort(us.begin(), us.end());
        WARN(interval_name(iv).toStdString() << " chart, " << rig.hist.snapshot(key)->bars.size() << " history bars: " << us[us.size() / 2]
                                             << " us per live trade (median of " << us.size() << ")");
        rig.hist.close(key);
    }
}

TEST_CASE("the user db's v3 migration drops order_op.perm_id and keeps the journal's rows", "[store][journal]") {
    QTemporaryDir dir;
    const QString path = dir.path() + "/" + store::kUserDbFile;
    {
        // A journal as v2 left it, reduced to the tables the migrations change (synthetic rows).
        auto db = store::Db::open(path);
        REQUIRE(db);
        REQUIRE(db->exec("CREATE TABLE order_op (op_id TEXT PRIMARY KEY, kind TEXT NOT NULL, order_ref TEXT NOT NULL, "
                         "client_id INTEGER, broker_order_id TEXT, perm_id TEXT, created_at INTEGER NOT NULL);"
                         "INSERT INTO order_op VALUES ('op-1', 'place', 'ref-1', NULL, '12', NULL, 1);"
                         "CREATE TABLE order_event (id INTEGER PRIMARY KEY, order_ref TEXT, state TEXT);"
                         "CREATE TABLE watch_item (id INTEGER PRIMARY KEY, instrument_id INTEGER, symbol TEXT NOT NULL);"
                         "CREATE TABLE setting (key TEXT PRIMARY KEY, value TEXT NOT NULL);"));
        db->set_user_version(2);
    }
    auto user = store::UserStore::open(path);
    REQUIRE(user);
    std::lock_guard lock(user->mutex());
    auto& db = user->db();
    CHECK(db.user_version() == store::UserStore::known_version());  // v3, then the later migrations
    QStringList columns;
    auto info = db.prepare("SELECT name FROM pragma_table_info('order_op')");
    while (info.step()) columns << info.text(0);
    CHECK_FALSE(columns.contains("perm_id"));
    CHECK(columns.contains("client_id"));
    auto row = db.prepare("SELECT op_id, order_ref, broker_order_id FROM order_op");
    REQUIRE(row.step());
    CHECK(row.text(0) == "op-1");
    CHECK(row.text(1) == "ref-1");
    CHECK(row.text(2) == "12");
    CHECK(QFileInfo::exists(path + ".bak-v2"));  // the copy migrate() keeps of the version before
}
