// SPDX-License-Identifier: Apache-2.0
#include "store/stores.hpp"
#include "store/setting_keys.hpp"

#include <QDateTime>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QTimeZone>

#include <algorithm>

namespace swa::store {

QString iso_day(Millis utc_ms) { return QDateTime::fromMSecsSinceEpoch(utc_ms, QTimeZone::UTC).date().toString(Qt::ISODate); }

namespace {

// Fresh v1 schemas (docs/ib-alpaca-trading-plan.md). Later versions append migrations here.
const std::vector<QString> kMarketMigrations = {
    R"SQL(
CREATE TABLE instrument (id INTEGER PRIMARY KEY, symbol TEXT NOT NULL UNIQUE COLLATE NOCASE,
  kind TEXT NOT NULL, name TEXT, primary_exchange TEXT, currency TEXT DEFAULT 'USD',
  underlying_id INTEGER REFERENCES instrument(id), expiry TEXT, strike REAL, opt_right TEXT,
  multiplier REAL NOT NULL DEFAULT 1, option_root TEXT, chain_fetched_at INTEGER, session_regular TEXT,
  earliest_t INTEGER, listing_source TEXT, delisted INTEGER DEFAULT 0, synthetic INTEGER DEFAULT 0, fetched_at INTEGER);
CREATE INDEX instrument_chain ON instrument(underlying_id, expiry);
CREATE VIRTUAL TABLE instrument_fts USING fts5(symbol, name, content='instrument', content_rowid='id');
CREATE TRIGGER instrument_ai AFTER INSERT ON instrument BEGIN
  INSERT INTO instrument_fts(rowid, symbol, name) VALUES (new.id, new.symbol, new.name); END;
CREATE TRIGGER instrument_ad AFTER DELETE ON instrument BEGIN
  INSERT INTO instrument_fts(instrument_fts, rowid, symbol, name) VALUES ('delete', old.id, old.symbol, old.name); END;
CREATE TRIGGER instrument_au AFTER UPDATE ON instrument BEGIN
  INSERT INTO instrument_fts(instrument_fts, rowid, symbol, name) VALUES ('delete', old.id, old.symbol, old.name);
  INSERT INTO instrument_fts(rowid, symbol, name) VALUES (new.id, new.symbol, new.name); END;
CREATE TABLE series (id INTEGER PRIMARY KEY, instrument_id INTEGER NOT NULL REFERENCES instrument(id),
  interval TEXT NOT NULL, feed TEXT NOT NULL, price_basis TEXT NOT NULL, session_scope TEXT NOT NULL,
  adjustment TEXT NOT NULL, earliest_t INTEGER,
  UNIQUE (instrument_id, interval, feed, price_basis, session_scope, adjustment));
CREATE TABLE bar (series_id INTEGER NOT NULL, t INTEGER NOT NULL, o REAL NOT NULL, h REAL NOT NULL, l REAL NOT NULL,
  c REAL NOT NULL, v REAL, status INTEGER NOT NULL, PRIMARY KEY (series_id, t)) WITHOUT ROWID;
CREATE TABLE coverage (series_id INTEGER NOT NULL, from_t INTEGER NOT NULL, to_t INTEGER NOT NULL,
  status INTEGER NOT NULL, fetched_at INTEGER, PRIMARY KEY (series_id, from_t, status));
CREATE TABLE negative_cache (key TEXT PRIMARY KEY, expires_at INTEGER);
CREATE TABLE calendar_day (date TEXT PRIMARY KEY, open_min INTEGER, close_min INTEGER, source TEXT);
)SQL",
    // v2 (Phase 3): the per-day chain cache, keyed by provider, feed, underlying, expiry and option
    // root, and the daily open interest that comes with a contract list.
    R"SQL(
CREATE TABLE chain_fetch (provider TEXT NOT NULL, feed TEXT NOT NULL, underlying_id INTEGER NOT NULL REFERENCES instrument(id),
  expiry TEXT NOT NULL, root TEXT NOT NULL, fetched_at INTEGER NOT NULL,
  PRIMARY KEY (provider, feed, underlying_id, expiry, root));
CREATE TABLE option_oi (instrument_id INTEGER PRIMARY KEY REFERENCES instrument(id), open_interest REAL, oi_date TEXT);
)SQL"};

const std::vector<QString> kUserMigrations = {
    R"SQL(
CREATE TABLE setting (key TEXT PRIMARY KEY, value TEXT);
CREATE TABLE watchlist (id INTEGER PRIMARY KEY, name TEXT NOT NULL, position INTEGER DEFAULT 0);
CREATE TABLE watch_item (id INTEGER PRIMARY KEY, list_id INTEGER NOT NULL REFERENCES watchlist(id) ON DELETE CASCADE,
  instrument_id INTEGER, symbol TEXT NOT NULL, display_name TEXT, decimals INTEGER DEFAULT -1,
  position INTEGER DEFAULT 0, config TEXT);
CREATE TABLE trusted_plugin (path TEXT, sha256 TEXT, trusted_at INTEGER, PRIMARY KEY (path, sha256));
CREATE TABLE workspace (name TEXT PRIMARY KEY, data TEXT, saved_at INTEGER);
CREATE TABLE script (id TEXT PRIMARY KEY, dir TEXT, created_at INTEGER);
CREATE TABLE layout_template (symbol TEXT PRIMARY KEY, data TEXT, saved_at INTEGER);
CREATE TABLE broker_contract (broker TEXT NOT NULL, symbol TEXT NOT NULL COLLATE NOCASE, ref TEXT, tradable INTEGER,
  detail_json TEXT, fetched_at INTEGER, PRIMARY KEY (broker, symbol));
CREATE TABLE order_op (op_id TEXT PRIMARY KEY, kind TEXT NOT NULL, order_ref TEXT NOT NULL, replaces_ref TEXT,
  profile TEXT, broker TEXT, account TEXT, paper TEXT, client_id INTEGER, broker_order_id TEXT, perm_id TEXT,
  connection_generation INTEGER, payload_json TEXT, payload_hash TEXT, acks_json TEXT,
  created_at INTEGER NOT NULL, dispatched_at INTEGER);
CREATE INDEX order_op_ref ON order_op(order_ref);
CREATE TABLE order_event (id INTEGER PRIMARY KEY, op_id TEXT, order_ref TEXT, source TEXT NOT NULL,
  state TEXT, broker_status TEXT, filled REAL, remaining REAL, avg_fill REAL,
  exec_id TEXT, qty REAL, price REAL, commission REAL, at INTEGER, raw_json TEXT,
  UNIQUE (source, exec_id));
CREATE INDEX order_event_ref ON order_event(order_ref, id);
CREATE VIEW order_current AS
  SELECT o.order_ref,
         (SELECT e.state FROM order_event e WHERE e.order_ref = o.order_ref AND e.state IS NOT NULL ORDER BY e.id DESC LIMIT 1) AS state,
         (SELECT e.broker_status FROM order_event e WHERE e.order_ref = o.order_ref AND e.broker_status IS NOT NULL ORDER BY e.id DESC LIMIT 1) AS broker_status,
         (SELECT COALESCE(SUM(x.qty), 0) FROM order_event x WHERE x.order_ref = o.order_ref AND x.source = 'execution') AS filled,
         (SELECT CASE WHEN SUM(x.qty) > 0 THEN SUM(x.qty * x.price) / SUM(x.qty) END FROM order_event x
            WHERE x.order_ref = o.order_ref AND x.source = 'execution') AS avg_fill,
         MIN(o.created_at) AS created_at, MAX(o.created_at) AS updated_at
  FROM order_op o GROUP BY o.order_ref;
CREATE TABLE order_preview (id INTEGER PRIMARY KEY, payload_json TEXT, result_json TEXT, at INTEGER);
)SQL",
    // v2 (Phase 8): the broker's ids and the account on each event, and corrections. An execution whose `corrects`
    // names an earlier exec id replaces it: order_current sums only executions nothing replaced.
    R"SQL(
ALTER TABLE order_event ADD COLUMN account TEXT;
ALTER TABLE order_event ADD COLUMN broker_order_id TEXT;
ALTER TABLE order_event ADD COLUMN perm_ref TEXT;
ALTER TABLE order_event ADD COLUMN corrects TEXT;
CREATE INDEX order_event_corrects ON order_event(corrects);
DROP VIEW order_current;
CREATE VIEW order_current AS
  SELECT o.order_ref,
         (SELECT e.state FROM order_event e WHERE e.order_ref = o.order_ref AND e.state IS NOT NULL ORDER BY e.id DESC LIMIT 1) AS state,
         (SELECT e.broker_status FROM order_event e WHERE e.order_ref = o.order_ref AND e.broker_status IS NOT NULL ORDER BY e.id DESC LIMIT 1) AS broker_status,
         (SELECT COALESCE(SUM(x.qty), 0) FROM order_event x WHERE x.order_ref = o.order_ref AND x.source = 'execution'
            AND NOT EXISTS (SELECT 1 FROM order_event c WHERE c.source = 'execution' AND c.corrects = x.exec_id)) AS filled,
         (SELECT CASE WHEN SUM(x.qty) > 0 THEN SUM(x.qty * x.price) / SUM(x.qty) END FROM order_event x
            WHERE x.order_ref = o.order_ref AND x.source = 'execution'
            AND NOT EXISTS (SELECT 1 FROM order_event c WHERE c.source = 'execution' AND c.corrects = x.exec_id)) AS avg_fill,
         MIN(o.created_at) AS created_at, MAX(o.created_at) AS updated_at
  FROM order_op o GROUP BY o.order_ref;
)SQL",
    // v3: order_op.perm_id goes. The broker's permanent reference arrives after the op is written (IB assigns permId once
    // TWS has the order), so it was never written; every event carries it (order_event.perm_ref). order_op.client_id,
    // order_event.op_id and order_event.remaining stay: they are written from this version on.
    R"SQL(
ALTER TABLE order_op DROP COLUMN perm_id;
)SQL",
    // v4 (decision 0018, B10): no schema change. The journal may now hold option brackets, whose exits wait for the
    // underlying's price (order_op.payload_json's trigger, B9). A build that knows only v3 doesn't read that trigger and
    // could amend such an exit without it; a build from B10 on refuses trading on a file newer than it knows
    // (UserStore::newer_than_build). The migration also leaves user2.db.bak-v3 next to the file, as every migration does.
    R"SQL(
SELECT 1;
)SQL",
    // v5 (decision 0020, QB2): no schema change. order_op.payload_json may now hold option brackets whose exits are on the
    // option's own price (`exit_basis` "premium", no triggers). A build from before reads such an exit as a B10 exit that
    // lost its condition; this one refuses trading on a file newer than it knows. AB3's app-target brackets bump it again.
    R"SQL(
SELECT 1;
)SQL",
    // v6 (decision 0021, DE7): what nothing reads goes (the order_current view, which showed the last status reported and
    // not the order's state; stored previews; the watchlist's instrument id, which belongs to one market file), and the
    // index the start-up read finds each order's last state through. No order_op or order_event row changes.
    R"SQL(
DROP VIEW IF EXISTS order_current;
DROP TABLE IF EXISTS order_preview;
ALTER TABLE watch_item DROP COLUMN instrument_id;
CREATE INDEX order_event_state ON order_event(order_ref, id) WHERE state IS NOT NULL;
)SQL",
    // v7 (decision 0024, X2): no schema change. order_op.payload_json may now hold the two exits of a position already held,
    // a bracket with no entry (`exits_only`). A build from before reads one as a bracket that lost its entry, and doesn't
    // warn that cancelling it leaves the position with no exit; it refuses trading on a file newer than it knows.
    R"SQL(
SELECT 1;
)SQL"};


QString json_text(const QJsonObject& o) { return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)); }
QJsonObject json_obj(const QString& s) { return QJsonDocument::fromJson(s.toUtf8()).object(); }

qint64 interval_ms(SourceInterval iv) { return iv == SourceInterval::D1 ? 86400000LL : qint64(source_minutes(iv)) * 60000; }

std::optional<SourceInterval> source_from(const QString& s) {
    for (auto iv : {SourceInterval::M1, SourceInterval::M5, SourceInterval::H1, SourceInterval::D1})
        if (source_name(iv) == s) return iv;
    return std::nullopt;
}

}  // namespace

// ================================================================ StoreWriter
StoreWriter::StoreWriter(Db& db, std::recursive_mutex& db_mutex) : db_(db), db_m_(db_mutex), thread_([this] { loop(); }) {}

StoreWriter::~StoreWriter() {
    {
        std::lock_guard lock(q_m_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

bool StoreWriter::run(Job job) { return submit(std::move(job)).get(); }

std::future<bool> StoreWriter::submit(Job job) {
    auto done = std::make_shared<std::promise<bool>>();
    auto f = done->get_future();
    {
        std::lock_guard lock(q_m_);
        queue_.push_back({std::move(job), done});
    }
    cv_.notify_one();
    return f;
}

void StoreWriter::post(Job job) {
    {
        std::lock_guard lock(q_m_);
        queue_.push_back({std::move(job), nullptr});
    }
    cv_.notify_one();
}

void StoreWriter::flush() { (void)run([](Db&) {}); }

void StoreWriter::loop() {
    for (;;) {
        std::deque<Item> batch;
        bool committed = false;
        {
            std::unique_lock lock(q_m_);
            cv_.wait(lock, [this] { return stop_ || !queue_.empty(); });
            if (queue_.empty() && stop_) return;
            batch.swap(queue_);
        }
        {
            std::lock_guard lock(db_m_);
            Transaction tx(db_);
            // No transaction (another program held the lock too long): a job whose caller waits for the answer doesn't run, or an
            // order intent reported as not recorded could be in the file after all. The others are tried one by one: nobody
            // would run them again, and a fill among them must not be lost for want of a transaction.
            for (auto& it : batch)
                if (tx.begun() || !it.done) it.job(db_);
            committed = tx.commit();
        }
        ++batches_;
        jobs_ += qint64(batch.size());
        for (auto& it : batch)
            if (it.done) it.done->set_value(committed);
    }
}

// ================================================================ MarketStore
QString SeriesSpec::str() const {
    return QString("%1/%2/%3/%4/%5/%6").arg(instrument).arg(source_name(interval), feed, price_basis, session_scope, adjustment);
}

std::unique_ptr<MarketStore> MarketStore::open(const QString& path, QString* error) {
    std::unique_ptr<MarketStore> s(new MarketStore());
    s->path_ = path;
    s->db_ = Db::open(path, false, error);
    if (!s->db_) return nullptr;
    if (!migrate(*s->db_, kMarketMigrations, error)) return nullptr;
    s->writer_ = std::make_unique<StoreWriter>(*s->db_, s->m_);
    return s;
}

MarketStore::~MarketStore() { writer_.reset(); }

static const char* kInstrumentCols =
    "id, symbol, kind, name, primary_exchange, currency, underlying_id, expiry, strike, opt_right, multiplier, option_root, synthetic";

Instrument MarketStore::row_to_instrument(Stmt& s) {
    Instrument i;
    i.id = s.i64(0);
    i.code = s.text(1);
    i.kind = kind_from(s.text(2));
    i.exchange = i.kind == InstrumentKind::Option ? "USOPT" : "US";
    i.name = s.text(3);
    i.primary_exchange = s.text(4);
    i.currency = s.text(5).isEmpty() ? QString("USD") : s.text(5);
    i.underlying = s.is_null(6) ? 0 : s.i64(6);
    i.expiry = QDate::fromString(s.text(7), Qt::ISODate);
    i.strike = s.f64(8);
    const QString r = s.text(9);
    i.right = r.isEmpty() ? QChar() : r.at(0);
    i.multiplier = std::isfinite(s.f64(10)) ? s.f64(10) : 1.0;
    i.option_root = s.text(11);
    i.synthetic = s.i64(12) != 0;
    return i;
}

InstrumentId MarketStore::upsert_locked(Db& db, const Instrument& in) {
    auto s = db.prepare(
        "INSERT INTO instrument (symbol, kind, name, primary_exchange, currency, underlying_id, expiry, strike, opt_right, "
        "multiplier, option_root, synthetic, fetched_at) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13) "
        "ON CONFLICT(symbol) DO UPDATE SET kind = excluded.kind, name = COALESCE(NULLIF(excluded.name, ''), name), "
        "primary_exchange = COALESCE(NULLIF(excluded.primary_exchange, ''), primary_exchange), "
        "currency = COALESCE(NULLIF(excluded.currency, ''), currency), "
        "underlying_id = COALESCE(excluded.underlying_id, underlying_id), expiry = COALESCE(excluded.expiry, expiry), "
        "strike = COALESCE(excluded.strike, strike), opt_right = COALESCE(excluded.opt_right, opt_right), "
        "multiplier = excluded.multiplier, option_root = COALESCE(NULLIF(excluded.option_root, ''), option_root), "
        "synthetic = excluded.synthetic, fetched_at = excluded.fetched_at");
    s.bind(1, in.code).bind(2, kind_name(in.kind)).bind(3, in.name).bind(4, in.primary_exchange).bind(5, in.currency);
    if (in.underlying > 0) s.bind(6, in.underlying);
    else s.bind_null(6);  // never 0: foreign keys are on
    if (in.expiry.isValid()) s.bind(7, in.expiry.toString(Qt::ISODate));
    else s.bind_null(7);
    s.bind(8, in.strike);  // NaN binds NULL
    if (in.right.isNull()) s.bind_null(9);
    else s.bind(9, QString(in.right));
    s.bind(10, in.multiplier > 0 ? in.multiplier : 1.0).bind(11, in.option_root).bind(12, qint64(in.synthetic ? 1 : 0)).bind(13, now_ms());
    if (!s.run()) return 0;
    auto q = db.prepare("SELECT id FROM instrument WHERE symbol = ?1");
    q.bind(1, in.code);
    return q.step() ? q.i64(0) : 0;
}

InstrumentId MarketStore::upsert_instrument(const Instrument& in) {
    InstrumentId id = 0;
    writer_->run([&](Db& db) { id = upsert_locked(db, in); });
    return id;
}

void MarketStore::upsert_instruments(const QVector<Instrument>& list) {
    writer_->run([&](Db& db) {
        for (const auto& i : list) upsert_locked(db, i);
    });
}

std::optional<Instrument> MarketStore::instrument(InstrumentId id) {
    std::lock_guard lock(m_);
    auto s = db_->prepare(QString("SELECT %1 FROM instrument WHERE id = ?1").arg(kInstrumentCols));
    s.bind(1, id);
    if (!s.step()) return std::nullopt;
    return row_to_instrument(s);
}

std::optional<Instrument> MarketStore::find(const QString& symbol) {
    std::lock_guard lock(m_);
    auto s = db_->prepare(QString("SELECT %1 FROM instrument WHERE symbol = ?1").arg(kInstrumentCols));
    s.bind(1, symbol.trimmed());
    if (!s.step()) return std::nullopt;
    return row_to_instrument(s);
}

QVector<Instrument> MarketStore::options_of(InstrumentId underlying, const QDate& expiry) {
    std::lock_guard lock(m_);
    QVector<Instrument> out;
    auto s = db_->prepare(QString("SELECT %1 FROM instrument WHERE underlying_id = ?1 AND (?2 IS NULL OR expiry = ?2) "
                                  "ORDER BY expiry, strike, opt_right").arg(kInstrumentCols));
    s.bind(1, underlying);
    if (expiry.isValid()) s.bind(2, expiry.toString(Qt::ISODate));
    else s.bind_null(2);
    while (s.step()) out.push_back(row_to_instrument(s));
    return out;
}

QVector<Instrument> MarketStore::options_for_root_repair(const QStringList& roots) {
    std::lock_guard lock(m_);
    QVector<Instrument> out;
    // The root: option_root, else the compact OCC symbol without its 15-character tail (yymmdd, C or P, the strike in 8
    // digits), as ensure took it.
    QStringList marks;
    for (int i = 0; i < roots.size(); ++i) marks << QString("?%1").arg(i + 1);
    const QString in_roots = marks.isEmpty() ? QString() : QString(" OR x.root IN (%1)").arg(marks.join(", "));
    auto s = db_->prepare(QString("SELECT %1 FROM instrument WHERE id IN ("
                                  "SELECT x.id FROM (SELECT id, underlying_id, upper(COALESCE(NULLIF(option_root, ''), "
                                  "substr(symbol, 1, length(symbol) - 15))) AS root FROM instrument "
                                  "WHERE kind = 'option' AND chain_fetched_at IS NULL AND length(symbol) > 15) x "
                                  "JOIN instrument u ON u.id = x.underlying_id "
                                  "WHERE (substr(x.root, -1) GLOB '[0-9]'%2) AND upper(u.symbol) = rtrim(x.root, '0123456789'))")
                              .arg(QString(kInstrumentCols), in_roots));
    for (int i = 0; i < roots.size(); ++i) s.bind(i + 1, roots[i].toUpper());
    while (s.step()) out.push_back(row_to_instrument(s));
    return out;
}

void MarketStore::set_option_underlyings(const QVector<QPair<InstrumentId, InstrumentId>>& changes) {
    if (changes.isEmpty()) return;
    writer_->run([&](Db& db) {
        auto s = db.prepare("UPDATE instrument SET underlying_id = ?1 WHERE id = ?2 AND kind = 'option'");
        for (const auto& [option, underlying] : changes) {
            if (option <= 0 || underlying <= 0) continue;
            s.reset();
            s.bind(1, underlying).bind(2, option).run();
        }
    });
}

QVector<Instrument> MarketStore::upsert_chain(const ChainKey& key, const QVector<ChainContractRow>& contracts, Millis fetched_at) {
    QVector<Instrument> out;
    out.reserve(contracts.size());
    const QString expiry = key.expiry.toString(Qt::ISODate);
    writer_->run([&](Db& db) {
        auto oi = db.prepare("INSERT OR REPLACE INTO option_oi (instrument_id, open_interest, oi_date) VALUES (?1, ?2, ?3)");
        auto fa = db.prepare("UPDATE instrument SET chain_fetched_at = ?2 WHERE id = ?1");
        for (const auto& c : contracts) {
            Instrument in = c.instrument;
            in.underlying = key.underlying;
            in.kind = InstrumentKind::Option;
            in.exchange = "USOPT";
            in.id = upsert_locked(db, in);
            if (!in.id) continue;
            fa.reset();
            fa.bind(1, in.id).bind(2, fetched_at).run();
            if (std::isfinite(c.open_interest)) {
                oi.reset();
                oi.bind(1, in.id).bind(2, c.open_interest);
                if (c.oi_date.isValid()) oi.bind(3, c.oi_date.toString(Qt::ISODate));
                else oi.bind_null(3);
                oi.run();
            }
            out.push_back(in);
        }
        auto f = db.prepare("INSERT OR REPLACE INTO chain_fetch (provider, feed, underlying_id, expiry, root, fetched_at) "
                            "VALUES (?1, ?2, ?3, ?4, ?5, ?6)");
        f.bind(1, key.provider).bind(2, key.feed).bind(3, key.underlying).bind(4, expiry).bind(5, key.root).bind(6, fetched_at).run();
    });
    return out;
}

std::optional<Millis> MarketStore::chain_fetched_at(const ChainKey& key) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("SELECT fetched_at FROM chain_fetch WHERE provider = ?1 AND feed = ?2 AND underlying_id = ?3 AND expiry = ?4 "
                          "AND root = ?5");
    s.bind(1, key.provider).bind(2, key.feed).bind(3, key.underlying).bind(4, key.expiry.toString(Qt::ISODate)).bind(5, key.root);
    if (!s.step()) return std::nullopt;
    return s.i64(0);
}

QVector<ChainContractRow> MarketStore::chain(InstrumentId underlying, const QDate& expiry, const QString& root) {
    std::lock_guard lock(m_);
    QVector<ChainContractRow> out;
    QString cols = QString(kInstrumentCols);
    cols.replace("id, symbol", "i.id, symbol");
    auto s = db_->prepare(QString("SELECT %1, o.open_interest, o.oi_date FROM instrument i LEFT JOIN option_oi o ON o.instrument_id = i.id "
                                  "WHERE underlying_id = ?1 AND expiry = ?2 AND (?3 = '' OR option_root = ?3) "
                                  "ORDER BY strike, opt_right").arg(cols));
    s.bind(1, underlying).bind(2, expiry.toString(Qt::ISODate)).bind(3, root);
    while (s.step()) {
        ChainContractRow r;
        r.instrument = row_to_instrument(s);
        r.open_interest = s.is_null(13) ? kNaN : s.f64(13);
        r.oi_date = QDate::fromString(s.text(14), Qt::ISODate);
        out.push_back(r);
    }
    return out;
}

QVector<Instrument> MarketStore::search(const QString& raw, int limit, const SearchFilter& filter) {
    std::lock_guard lock(m_);
    QVector<Instrument> out;
    const QString q = raw.trimmed();
    if (q.isEmpty()) return out;
    const QString where_extra = filter.kind.isEmpty() ? QString() : QString(" AND i.kind = ?9");
    auto bind_filters = [&](Stmt& s) {
        if (!filter.kind.isEmpty()) s.bind(9, filter.kind.toLower());
    };
    QSet<InstrumentId> seen;
    auto collect = [&](Stmt& s) {
        while (s.step() && out.size() < limit) {
            auto i = row_to_instrument(s);
            if (seen.contains(i.id)) continue;
            seen.insert(i.id);
            out.push_back(i);
        }
    };
    QString cols;
    for (const auto& c : QString(kInstrumentCols).split(", ")) cols += (cols.isEmpty() ? "i." : ", i.") + c;
    if (q.contains('*') || q.contains('?')) {
        auto s = db_->prepare(QString("SELECT %1 FROM instrument i WHERE (upper(i.symbol) GLOB ?1 OR upper(i.name) GLOB ?1)%2 "
                                      "ORDER BY length(i.symbol), i.symbol LIMIT ?2")
                                  .arg(cols, where_extra));
        s.bind(1, q.toUpper()).bind(2, qint64(limit));
        bind_filters(s);
        collect(s);
        return out;
    }
    {  // the exact symbol first
        auto s = db_->prepare(QString("SELECT %1 FROM instrument i WHERE i.symbol = ?1%2 LIMIT ?2").arg(cols, where_extra));
        s.bind(1, q).bind(2, qint64(limit));
        bind_filters(s);
        collect(s);
    }
    if (out.size() >= limit) return out;
    {  // then symbols starting with it (stocks before options)
        auto s = db_->prepare(QString("SELECT %1 FROM instrument i WHERE upper(i.symbol) GLOB ?1%2 "
                                      "ORDER BY i.kind = 'option', length(i.symbol), i.symbol LIMIT ?2").arg(cols, where_extra));
        s.bind(1, QString(q.toUpper()).replace('[', "[[]") + "*").bind(2, qint64(limit));
        bind_filters(s);
        collect(s);
    }
    if (out.size() >= limit) return out;
    // FTS5 prefix match on words.
    QStringList terms;
    static const QRegularExpression splitter("[^\\p{L}\\p{N}]+");
    for (const auto& w : q.split(splitter, Qt::SkipEmptyParts)) terms << ("\"" + QString(w).replace("\"", "") + "\"*");
    if (terms.isEmpty()) return out;
    auto s = db_->prepare(QString("SELECT %1 FROM instrument_fts f JOIN instrument i ON i.id = f.rowid "
                                  "WHERE instrument_fts MATCH ?1%2 ORDER BY rank LIMIT ?2")
                              .arg(cols, where_extra));
    s.bind(1, terms.join(" AND ")).bind(2, qint64(limit));
    bind_filters(s);
    collect(s);
    return out;
}

int MarketStore::instrument_count() {
    std::lock_guard lock(m_);
    auto s = db_->prepare("SELECT count(*) FROM instrument");
    return s.step() ? static_cast<int>(s.i64(0)) : 0;
}

SeriesId MarketStore::series(const SeriesSpec& spec, bool create) {
    const QString k = spec.str();
    {
        std::lock_guard lock(series_m_);
        if (auto it = series_cache_.find(k); it != series_cache_.end()) return *it;
    }
    SeriesId id = 0;
    auto lookup = [&](Db& db) {
        auto q = db.prepare("SELECT id FROM series WHERE instrument_id = ?1 AND interval = ?2 AND feed = ?3 AND price_basis = ?4 "
                            "AND session_scope = ?5 AND adjustment = ?6");
        q.bind(1, spec.instrument).bind(2, source_name(spec.interval)).bind(3, spec.feed).bind(4, spec.price_basis);
        q.bind(5, spec.session_scope).bind(6, spec.adjustment);
        if (q.step()) id = q.i64(0);
    };
    {
        std::lock_guard lock(m_);
        lookup(*db_);
    }
    if (!id && create) {
        writer_->run([&](Db& db) {
            lookup(db);
            if (id) return;
            auto s = db.prepare("INSERT INTO series (instrument_id, interval, feed, price_basis, session_scope, adjustment) "
                                "VALUES (?1, ?2, ?3, ?4, ?5, ?6)");
            s.bind(1, spec.instrument).bind(2, source_name(spec.interval)).bind(3, spec.feed).bind(4, spec.price_basis);
            s.bind(5, spec.session_scope).bind(6, spec.adjustment);
            if (s.run()) id = db.last_insert_id();
        });
    }
    if (id) {
        std::lock_guard lock(series_m_);
        series_cache_[k] = id;
        series_interval_[id] = spec.interval;
    }
    return id;
}

void MarketStore::write_bars_locked(Db& db, SeriesId series, const QVector<BarRec>& bars) {
    auto s = db.prepare(
        "INSERT INTO bar (series_id, t, o, h, l, c, v, status) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8) "
        "ON CONFLICT(series_id, t) DO UPDATE SET o = excluded.o, h = excluded.h, l = excluded.l, c = excluded.c, "
        "v = excluded.v, status = excluded.status WHERE excluded.status <= bar.status");
    for (const auto& b : bars) {
        s.reset();
        s.bind(1, series).bind(2, b.t).bind(3, b.o).bind(4, b.h).bind(5, b.l).bind(6, b.c).bind(7, b.v).bind(8, qint64(b.status & kBarProvisional));
        s.run();
    }
}

bool MarketStore::write_bars(SeriesId series, const QVector<BarRec>& bars) {
    if (bars.isEmpty()) return true;
    if (!series) return false;
    return writer_->run([&](Db& db) { write_bars_locked(db, series, bars); });
}

void MarketStore::post_bars(SeriesId series, const QVector<BarRec>& bars) {
    if (bars.isEmpty() || !series) return;
    writer_->post([this, series, bars](Db& db) { write_bars_locked(db, series, bars); });
}

QVector<QPair<SeriesId, SeriesSpec>> MarketStore::series_of(InstrumentId instrument) {
    std::lock_guard lock(m_);
    QVector<QPair<SeriesId, SeriesSpec>> out;
    auto q = db_->prepare("SELECT id, interval, feed, price_basis, session_scope, adjustment FROM series WHERE instrument_id = ?1 ORDER BY id");
    q.bind(1, instrument);
    while (q.step()) {
        SeriesSpec sp;
        sp.instrument = instrument;
        sp.interval = source_from(q.text(1)).value_or(SourceInterval::D1);
        sp.feed = q.text(2);
        sp.price_basis = q.text(3);
        sp.session_scope = q.text(4);
        sp.adjustment = q.text(5);
        out.push_back({q.i64(0), sp});
    }
    return out;
}

void MarketStore::write_bars_batch(const QVector<QPair<SeriesId, QVector<BarRec>>>& batch) {
    if (batch.isEmpty()) return;
    writer_->run([&](Db& db) {
        for (const auto& [sid, bars] : batch)
            if (sid) write_bars_locked(db, sid, bars);
    });
}

QVector<BarRec> MarketStore::read_bars(SeriesId series, Millis from, Millis to, int limit, bool newest_first) {
    QVector<BarRec> out;
    if (!series) return out;
    SourceInterval iv = SourceInterval::D1;
    bool known = false;
    {
        std::lock_guard lock(series_m_);
        known = series_interval_.contains(series);
        iv = series_interval_.value(series, SourceInterval::D1);
    }
    std::lock_guard lock(m_);
    if (!known) {
        auto q = db_->prepare("SELECT interval FROM series WHERE id = ?1");
        q.bind(1, series);
        if (q.step()) iv = source_from(q.text(0)).value_or(SourceInterval::D1);
    }
    QString sql = "SELECT t, o, h, l, c, v, status FROM bar WHERE series_id = ?1 AND t >= ?2 AND t < ?3 ORDER BY t";
    if (newest_first) sql += " DESC";
    if (limit > 0) sql += " LIMIT " + QString::number(limit);
    auto s = db_->prepare(sql);
    s.bind(1, series).bind(2, from).bind(3, to);
    const qint64 dur = interval_ms(iv);
    while (s.step()) {
        BarRec b;
        b.t = s.i64(0);
        b.t_end = b.t + dur;
        b.o = s.f64(1);
        b.h = s.f64(2);
        b.l = s.f64(3);
        b.c = s.f64(4);
        b.v = s.f64(5);
        b.status = static_cast<quint16>(s.i64(6));
        out.push_back(b);
    }
    if (newest_first) std::reverse(out.begin(), out.end());
    return out;
}

std::optional<BarRec> MarketStore::last_bar(SeriesId series) {
    auto v = read_bars(series, std::numeric_limits<Millis>::min(), std::numeric_limits<Millis>::max(), 1, true);
    if (v.isEmpty()) return std::nullopt;
    return v.front();
}

std::optional<BarRec> MarketStore::first_bar(SeriesId series) {
    auto v = read_bars(series, std::numeric_limits<Millis>::min(), std::numeric_limits<Millis>::max(), 1, false);
    if (v.isEmpty()) return std::nullopt;
    return v.front();
}

qint64 MarketStore::bar_count(SeriesId series) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("SELECT count(*) FROM bar WHERE series_id = ?1");
    s.bind(1, series);
    return s.step() ? s.i64(0) : 0;
}

void MarketStore::add_coverage(SeriesId series, Millis from, Millis to, CoverageStatus status) {
    if (to <= from || !series) return;
    writer_->run([&](Db& db) {
        const qint64 st = qint64(status);
        // Merge with overlapping or adjacent rows of the same status.
        auto sel = db.prepare("SELECT from_t, to_t FROM coverage WHERE series_id = ?1 AND status = ?2 AND to_t >= ?3 AND from_t <= ?4");
        sel.bind(1, series).bind(2, st).bind(3, from).bind(4, to);
        Millis lo = from, hi = to;
        while (sel.step()) {
            lo = std::min(lo, sel.i64(0));
            hi = std::max(hi, sel.i64(1));
        }
        auto del = db.prepare("DELETE FROM coverage WHERE series_id = ?1 AND status = ?2 AND to_t >= ?3 AND from_t <= ?4");
        del.bind(1, series).bind(2, st).bind(3, from).bind(4, to).run();
        // Any other status inside [from, to) is superseded by this answer (e.g. final over provisional).
        auto sel2 = db.prepare("SELECT from_t, to_t, status, fetched_at FROM coverage WHERE series_id = ?1 AND status != ?2 "
                               "AND to_t > ?3 AND from_t < ?4");
        sel2.bind(1, series).bind(2, st).bind(3, from).bind(4, to);
        QVector<std::tuple<Millis, Millis, qint64, Millis>> keep;
        while (sel2.step()) {
            const Millis a = sel2.i64(0), b = sel2.i64(1);
            if (a < from) keep.push_back({a, from, sel2.i64(2), sel2.i64(3)});
            if (b > to) keep.push_back({to, b, sel2.i64(2), sel2.i64(3)});
        }
        auto del2 = db.prepare("DELETE FROM coverage WHERE series_id = ?1 AND status != ?2 AND to_t > ?3 AND from_t < ?4");
        del2.bind(1, series).bind(2, st).bind(3, from).bind(4, to).run();
        auto ins = db.prepare("INSERT OR REPLACE INTO coverage (series_id, from_t, to_t, status, fetched_at) VALUES (?1, ?2, ?3, ?4, ?5)");
        ins.bind(1, series).bind(2, lo).bind(3, hi).bind(4, st).bind(5, now_ms()).run();
        for (const auto& [a, b, s2, f] : keep) {
            ins.reset();
            ins.bind(1, series).bind(2, a).bind(3, b).bind(4, s2).bind(5, f).run();
        }
    });
}

QVector<Coverage> MarketStore::coverage(SeriesId series) {
    std::lock_guard lock(m_);
    QVector<Coverage> out;
    auto s = db_->prepare("SELECT from_t, to_t, status, fetched_at FROM coverage WHERE series_id = ?1 ORDER BY from_t");
    s.bind(1, series);
    while (s.step()) out.push_back({s.i64(0), s.i64(1), CoverageStatus(s.i64(2)), s.i64(3)});
    return out;
}

void MarketStore::clear_coverage(SeriesId series, Millis from, Millis to) {
    // Posted, then waited for: a posted job is still tried when the writer gets no transaction. Skipped, a corrected minute
    // would count as covered and keep its old bar.
    writer_->post([series, from, to](Db& db) {
        auto s = db.prepare("DELETE FROM coverage WHERE series_id = ?1 AND from_t >= ?2 AND to_t <= ?3");
        s.bind(1, series).bind(2, from).bind(3, to).run();
    });
    writer_->flush();
}

void MarketStore::set_instrument_earliest(InstrumentId id, Millis t) {
    writer_->run([&](Db& db) {
        auto s = db.prepare("UPDATE instrument SET earliest_t = ?2 WHERE id = ?1");
        s.bind(1, id).bind(2, t).run();
    });
}

std::optional<Millis> MarketStore::instrument_earliest(InstrumentId id) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("SELECT earliest_t FROM instrument WHERE id = ?1");
    s.bind(1, id);
    if (!s.step() || s.is_null(0)) return std::nullopt;
    return s.i64(0);
}

void MarketStore::write_calendar_days(const QVector<CalendarDay>& days) {
    if (days.isEmpty()) return;
    writer_->run([&](Db& db) {
        auto s = db.prepare("INSERT OR REPLACE INTO calendar_day (date, open_min, close_min, source) VALUES (?1, ?2, ?3, ?4)");
        for (const auto& d : days) {
            s.reset();
            s.bind(1, d.date.toString(Qt::ISODate)).bind(2, qint64(d.open_min)).bind(3, qint64(d.close_min)).bind(4, d.source).run();
        }
    });
}

QVector<CalendarDay> MarketStore::calendar_days(const QDate& from, const QDate& to) {
    std::lock_guard lock(m_);
    QVector<CalendarDay> out;
    auto s = db_->prepare("SELECT date, open_min, close_min, source FROM calendar_day WHERE date >= ?1 AND date <= ?2 ORDER BY date");
    s.bind(1, from.isValid() ? from.toString(Qt::ISODate) : QString("0000-00-00"));
    s.bind(2, to.isValid() ? to.toString(Qt::ISODate) : QString("9999-99-99"));
    while (s.step()) out.push_back({QDate::fromString(s.text(0), Qt::ISODate), int(s.i64(1)), int(s.i64(2)), s.text(3)});
    return out;
}

void MarketStore::negative_put(const QString& key, Millis expires_at) {
    writer_->run([&](Db& db) {
        auto s = db.prepare("INSERT OR REPLACE INTO negative_cache (key, expires_at) VALUES (?1, ?2)");
        s.bind(1, key).bind(2, expires_at).run();
    });
}

bool MarketStore::negative_has(const QString& key) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("SELECT expires_at FROM negative_cache WHERE key = ?1");
    s.bind(1, key);
    return s.step() && s.i64(0) > now_ms();
}

QVector<MarketStore::UsageRow> MarketStore::usage() {
    std::lock_guard lock(m_);
    QVector<UsageRow> out;
    auto s = db_->prepare("SELECT i.id, i.symbol, count(b.t) FROM instrument i JOIN series r ON r.instrument_id = i.id "
                          "JOIN bar b ON b.series_id = r.id GROUP BY i.id ORDER BY 3 DESC");
    while (s.step()) out.push_back({s.i64(0), s.text(1), s.i64(2)});
    return out;
}

void MarketStore::purge_instrument(InstrumentId id) {
    writer_->run([&](Db& db) {
        auto b = db.prepare("DELETE FROM bar WHERE series_id IN (SELECT id FROM series WHERE instrument_id = ?1)");
        b.bind(1, id).run();
        auto c = db.prepare("DELETE FROM coverage WHERE series_id IN (SELECT id FROM series WHERE instrument_id = ?1)");
        c.bind(1, id).run();
    });
}

void MarketStore::prune(SourceInterval iv, Millis older_than) {
    writer_->run([&](Db& db) {
        const QString sub = "(SELECT id FROM series WHERE interval = ?1)";
        auto s = db.prepare("DELETE FROM bar WHERE series_id IN " + sub + " AND t < ?2");
        s.bind(1, source_name(iv)).bind(2, older_than).run();
        auto c = db.prepare("DELETE FROM coverage WHERE series_id IN " + sub + " AND to_t <= ?2");
        c.bind(1, source_name(iv)).bind(2, older_than).run();
        auto c2 = db.prepare("UPDATE coverage SET from_t = ?2 WHERE series_id IN " + sub + " AND from_t < ?2");
        c2.bind(1, source_name(iv)).bind(2, older_than).run();
    });
}

void MarketStore::optimize() {
    std::lock_guard lock(m_);
    db_->exec("PRAGMA optimize");
}

void MarketStore::vacuum() {
    writer_->flush();
    std::lock_guard lock(m_);
    db_->exec("VACUUM");
}

qint64 MarketStore::file_size() const { return QFileInfo(path_).size() + QFileInfo(path_ + "-wal").size(); }

// ================================================================ UserStore
int UserStore::known_version() { return int(kUserMigrations.size()); }

std::unique_ptr<UserStore> UserStore::open(const QString& path, QString* error) {
    std::unique_ptr<UserStore> s(new UserStore());
    s->db_ = Db::open(path, false, error);
    if (!s->db_) return nullptr;
    // The version migrate() read and migrated from: one read, so the guard and the migrations can't see different files.
    if (!migrate(*s->db_, kUserMigrations, error, &s->opened_version_)) return nullptr;
    if (!s->load_settings(error)) return nullptr;
    s->writer_ = std::make_unique<StoreWriter>(*s->db_, s->m_);
    return s;
}

UserStore::~UserStore() { writer_.reset(); }

namespace {
// A setting's stored text is a JSON array of its one value; nullopt when it isn't.
std::optional<QVariant> setting_value(const QString& text) {
    const auto doc = QJsonDocument::fromJson(text.toUtf8());
    if (!doc.isArray() || doc.array().isEmpty()) return std::nullopt;
    return doc.array().at(0).toVariant();
}
}  // namespace

// False when the table can't be read to its end: the safeguards it holds would read as their defaults.
bool UserStore::load_settings(QString* error) {
    auto s = db_->prepare("SELECT key, value FROM setting");
    while (s.step()) {
        if (auto v = setting_value(s.text(1))) settings_.insert(s.text(0), std::move(*v));
        else unreadable_.insert(s.text(0));
    }
    if (s.failed() && error) *error = "the settings can't be read: " + db_->last_error();
    return !s.failed();
}

bool UserStore::has_setting(const QString& key) {
    std::lock_guard lock(settings_m_);
    return settings_.contains(key) || unreadable_.contains(key);
}

void UserStore::remove_setting(const QString& key) {
    std::lock_guard lock(settings_m_);
    settings_.remove(key);
    unreadable_.remove(key);
    unsaved_.remove(key);
    writer_->post([key](Db& db) {
        auto s = db.prepare("DELETE FROM setting WHERE key = ?1");
        s.bind(1, key).run();
    });
}

QStringList UserStore::unsaved_settings() {
    std::lock_guard lock(settings_m_);
    QStringList out(unsaved_.cbegin(), unsaved_.cend());
    out.sort();
    return out;
}

bool UserStore::saved(const QString& key, bool ok) {
    std::lock_guard lock(settings_m_);
    if (ok) unsaved_.remove(key);
    else unsaved_.insert(key);
    if (!ok) qWarning() << "setting not saved:" << key;
    return ok;
}

QVariant UserStore::setting(const QString& key, const QVariant& fallback) {
    std::lock_guard lock(settings_m_);
    return settings_.value(key, fallback);
}

bool UserStore::set_setting(const QString& key, const QVariant& value) {
    QJsonArray a;
    a.append(QJsonValue::fromVariant(value));
    const QString text = QString::fromUtf8(QJsonDocument(a).toJson(QJsonDocument::Compact));
    // As it reads back from its text, so a read gives the same type before and after a restart.
    const QVariant stored = setting_value(text).value_or(QVariant());
    const auto wrote = std::make_shared<bool>(false);
    // By value: the job outlives this call.
    auto job = [key, text, wrote](Db& db) {
        auto s = db.prepare("INSERT OR REPLACE INTO setting (key, value) VALUES (?1, ?2)");
        *wrote = s.bind(1, key).bind(2, text).run();
        if (!*wrote) qWarning() << "setting not saved:" << key;
    };
    std::future<bool> committed;
    {
        // The map and the queue change together, so two threads writing one key leave the file with what a read returns.
        std::lock_guard lock(settings_m_);
        if (const auto it = settings_.constFind(key); it != settings_.cend() && *it == stored && !unsaved_.contains(key)) return true;
        settings_.insert(key, stored);
        unreadable_.remove(key);
        if (keys::waits(key)) committed = writer_->submit(std::move(job));
        else writer_->post(std::move(job));
    }
    if (!committed.valid()) return true;
    const bool ok = committed.get();
    return saved(key, ok && *wrote);
}

bool UserStore::set_setting_entry(const QString& key, const QString& entry, const QVariant& value) {
    const auto wrote = std::make_shared<bool>(false);
    std::future<bool> committed;
    {
        std::lock_guard lock(settings_m_);
        auto map = settings_.value(key).toMap();
        map.insert(entry, value);
        settings_.insert(key, map);
        unreadable_.remove(key);
        committed = writer_->submit([key, entry, value, wrote](Db& db) {
            QVariantMap in_file;
            {
                auto s = db.prepare("SELECT value FROM setting WHERE key = ?1");
                if (s.bind(1, key).step()) in_file = setting_value(s.text(0)).value_or(QVariant()).toMap();
                if (s.failed()) return;  // never write over entries that can't be read now
            }
            in_file.insert(entry, value);
            const QJsonArray a{QJsonValue::fromVariant(in_file)};
            auto s = db.prepare("INSERT OR REPLACE INTO setting (key, value) VALUES (?1, ?2)");
            *wrote = s.bind(1, key).bind(2, QString::fromUtf8(QJsonDocument(a).toJson(QJsonDocument::Compact))).run();
        });
    }
    const bool ok = committed.get();
    return saved(key, ok && *wrote);
}

QVector<Watchlist> UserStore::watchlists() {
    std::lock_guard lock(m_);
    QVector<Watchlist> out;
    auto s = db_->prepare("SELECT id, name, position FROM watchlist ORDER BY position, id");
    while (s.step()) out.push_back({s.i64(0), s.text(1), static_cast<int>(s.i64(2))});
    return out;
}

qint64 UserStore::add_watchlist(const QString& name) {
    qint64 id = 0;
    writer_->run([&](Db& db) {
        auto s = db.prepare("INSERT INTO watchlist (name, position) VALUES (?1, (SELECT COALESCE(MAX(position), 0) + 1 FROM watchlist))");
        if (s.bind(1, name).run()) id = db.last_insert_id();  // 0: not saved, the caller says so
    });
    return id;
}

QVector<WatchItem> UserStore::watch_items(qint64 list_id) {
    std::lock_guard lock(m_);
    QVector<WatchItem> out;
    auto s = db_->prepare("SELECT id, list_id, symbol, display_name, decimals, position, config FROM watch_item "
                          "WHERE list_id = ?1 ORDER BY position, id");
    s.bind(1, list_id);
    while (s.step())
        out.push_back({s.i64(0), s.i64(1), s.text(2), s.text(3), static_cast<int>(s.i64(4)),
                       static_cast<int>(s.i64(5)), json_obj(s.text(6))});
    return out;
}

qint64 UserStore::add_watch_item(const WatchItem& i) {
    qint64 id = 0;
    writer_->run([&](Db& db) {
        auto s = db.prepare("INSERT INTO watch_item (list_id, symbol, display_name, decimals, position, config) "
                            "VALUES (?1, ?2, ?3, ?4, (SELECT COALESCE(MAX(position), 0) + 1 FROM watch_item WHERE list_id = ?1), ?5)");
        s.bind(1, i.list_id).bind(2, i.symbol).bind(3, i.display_name).bind(4, qint64(i.decimals)).bind(5, json_text(i.config));
        if (s.run()) id = db.last_insert_id();
    });
    return id;
}

void UserStore::update_watch_item(const WatchItem& i) {
    writer_->run([&](Db& db) {
        auto s = db.prepare("UPDATE watch_item SET symbol = ?2, display_name = ?3, decimals = ?4, config = ?5 WHERE id = ?1");
        s.bind(1, i.id).bind(2, i.symbol).bind(3, i.display_name).bind(4, qint64(i.decimals)).bind(5, json_text(i.config));
        s.run();
    });
}

void UserStore::remove_watch_item(qint64 id) {
    writer_->run([&](Db& db) {
        auto s = db.prepare("DELETE FROM watch_item WHERE id = ?1");
        s.bind(1, id).run();
    });
}

void UserStore::reorder_watch_items(qint64 list_id, const QVector<qint64>& ids) {
    writer_->run([&](Db& db) {
        auto s = db.prepare("UPDATE watch_item SET position = ?2 WHERE id = ?1 AND list_id = ?3");
        for (int k = 0; k < ids.size(); ++k) {
            s.reset();
            s.bind(1, ids[k]).bind(2, qint64(k)).bind(3, list_id).run();
        }
    });
}

std::optional<QJsonObject> UserStore::layout_template(const QString& symbol) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("SELECT data FROM layout_template WHERE symbol = ?1");
    s.bind(1, symbol);
    if (!s.step()) return std::nullopt;
    return json_obj(s.text(0));
}

void UserStore::save_layout_template(const QString& symbol, const QJsonObject& setup) {
    const QString text = json_text(setup);
    writer_->run([&](Db& db) {
        auto s = db.prepare("INSERT OR REPLACE INTO layout_template (symbol, data, saved_at) VALUES (?1, ?2, ?3)");
        s.bind(1, symbol).bind(2, text).bind(3, now_ms()).run();
    });
}

void UserStore::delete_layout_template(const QString& symbol) {
    writer_->run([&](Db& db) {
        auto s = db.prepare("DELETE FROM layout_template WHERE symbol = ?1");
        s.bind(1, symbol).run();
    });
}

bool UserStore::is_trusted(const QString& path, const QString& sha256) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("SELECT 1 FROM trusted_plugin WHERE path = ?1 AND sha256 = ?2");
    s.bind(1, path).bind(2, sha256);
    return s.step();
}

void UserStore::trust(const QString& path, const QString& sha256) {
    writer_->run([&](Db& db) {
        auto s = db.prepare("INSERT OR REPLACE INTO trusted_plugin (path, sha256, trusted_at) VALUES (?1, ?2, ?3)");
        s.bind(1, path).bind(2, sha256).bind(3, now_ms()).run();
    });
}

void UserStore::save_workspace(const QString& name, const QJsonObject& ws) {
    const QString text = json_text(ws);
    writer_->run([&](Db& db) {
        auto s = db.prepare("INSERT OR REPLACE INTO workspace (name, data, saved_at) VALUES (?1, ?2, ?3)");
        s.bind(1, name).bind(2, text).bind(3, now_ms()).run();
    });
}

std::optional<QJsonObject> UserStore::workspace(const QString& name) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("SELECT data FROM workspace WHERE name = ?1");
    s.bind(1, name);
    if (!s.step()) return std::nullopt;
    return json_obj(s.text(0));
}

QStringList UserStore::workspace_names() {
    std::lock_guard lock(m_);
    QStringList out;
    auto s = db_->prepare("SELECT name FROM workspace WHERE name NOT LIKE '\\_\\_%' ESCAPE '\\' ORDER BY name");
    while (s.step()) out << s.text(0);
    return out;
}

void UserStore::register_script(const QString& id, const QString& dir) {
    writer_->run([&](Db& db) {
        auto s = db.prepare("INSERT OR REPLACE INTO script (id, dir, created_at) VALUES (?1, ?2, ?3)");
        s.bind(1, id).bind(2, dir).bind(3, now_ms()).run();
    });
}

QVector<QPair<QString, QString>> UserStore::scripts() {
    std::lock_guard lock(m_);
    QVector<QPair<QString, QString>> out;
    auto s = db_->prepare("SELECT id, dir FROM script ORDER BY id");
    while (s.step()) out.push_back({s.text(0), s.text(1)});
    return out;
}

void UserStore::unregister_script(const QString& id) {
    writer_->run([&](Db& db) {
        auto s = db.prepare("DELETE FROM script WHERE id = ?1");
        s.bind(1, id).run();
    });
}

std::optional<BrokerContractRow> UserStore::broker_contract(const QString& broker, const QString& symbol) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("SELECT broker, symbol, ref, tradable, detail_json, fetched_at FROM broker_contract WHERE broker = ?1 AND symbol = ?2");
    s.bind(1, broker).bind(2, symbol);
    if (!s.step()) return std::nullopt;
    return BrokerContractRow{s.text(0), s.text(1), s.text(2), s.i64(3) != 0, json_obj(s.text(4)), s.i64(5)};
}

void UserStore::put_broker_contract(const BrokerContractRow& r) { put_broker_contracts({r}); }

void UserStore::put_broker_contracts(const QVector<BrokerContractRow>& rows) {
    if (rows.isEmpty()) return;
    writer_->run([&](Db& db) {  // one transaction for a burst
        auto s = db.prepare("INSERT OR REPLACE INTO broker_contract (broker, symbol, ref, tradable, detail_json, fetched_at) "
                            "VALUES (?1, ?2, ?3, ?4, ?5, ?6)");
        const Millis now = now_ms();
        for (const auto& r : rows) {
            s.reset();
            s.bind(1, r.broker).bind(2, r.symbol).bind(3, r.ref).bind(4, qint64(r.tradable ? 1 : 0)).bind(5, json_text(r.detail));
            s.bind(6, r.fetched_at ? r.fetched_at : now).run();
        }
    });
}

void UserStore::clear_broker_contracts(const QString& broker) {
    writer_->run([&](Db& db) { db.prepare("DELETE FROM broker_contract WHERE broker = ?1").bind(1, broker).run(); });
}

}  // namespace swa::store
