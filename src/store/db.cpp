// SPDX-License-Identifier: Apache-2.0
#include "store/db.hpp"

#include <QFile>
#include <QDebug>

#include <cmath>

#include <sqlite3.h>

namespace swa::store {

Stmt& Stmt::operator=(Stmt&& o) noexcept {
    if (this != &o) {
        if (s_) sqlite3_finalize(s_);
        db_ = o.db_;
        s_ = o.s_;
        o.s_ = nullptr;
    }
    return *this;
}

Stmt::~Stmt() {
    if (s_) sqlite3_finalize(s_);
}

Stmt& Stmt::bind(int i, qint64 v) {
    if (s_) sqlite3_bind_int64(s_, i, v);
    return *this;
}
Stmt& Stmt::bind(int i, double v) {
    if (!s_) return *this;
    if (std::isfinite(v)) sqlite3_bind_double(s_, i, v);
    else sqlite3_bind_null(s_, i);
    return *this;
}
Stmt& Stmt::bind(int i, const QString& v) {
    if (!s_) return *this;
    const QByteArray b = v.toUtf8();
    sqlite3_bind_text(s_, i, b.constData(), b.size(), SQLITE_TRANSIENT);
    return *this;
}
Stmt& Stmt::bind_null(int i) {
    if (s_) sqlite3_bind_null(s_, i);
    return *this;
}
bool Stmt::step() {
    if (!s_) return false;
    const int rc = sqlite3_step(s_);
    if (rc == SQLITE_ROW) return true;
    failed_ = rc != SQLITE_DONE;
    if (failed_) qWarning() << "sqlite step failed:" << (db_ ? db_->last_error() : QString());
    return false;
}
bool Stmt::run() {
    if (!s_) return false;
    int rc;
    while ((rc = sqlite3_step(s_)) == SQLITE_ROW) {
    }
    if (rc != SQLITE_DONE) {
        qWarning() << "sqlite run failed:" << (db_ ? db_->last_error() : QString());
        return false;
    }
    return true;
}
void Stmt::reset() {
    if (!s_) return;
    sqlite3_reset(s_);
    sqlite3_clear_bindings(s_);
}
qint64 Stmt::i64(int c) const { return s_ ? sqlite3_column_int64(s_, c) : 0; }
double Stmt::f64(int c) const {
    if (!s_ || sqlite3_column_type(s_, c) == SQLITE_NULL) return std::nan("");
    return sqlite3_column_double(s_, c);
}
QString Stmt::text(int c) const {
    if (!s_) return {};
    const auto* t = reinterpret_cast<const char*>(sqlite3_column_text(s_, c));
    return t ? QString::fromUtf8(t, sqlite3_column_bytes(s_, c)) : QString();
}
bool Stmt::is_null(int c) const { return !s_ || sqlite3_column_type(s_, c) == SQLITE_NULL; }

std::unique_ptr<Db> Db::open(const QString& path, bool readonly, QString* error) {
    std::unique_ptr<Db> db(new Db());
    db->path_ = path;
    const int flags = (readonly ? SQLITE_OPEN_READONLY : (SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE)) | SQLITE_OPEN_FULLMUTEX;
    if (sqlite3_open_v2(path.toUtf8().constData(), &db->db_, flags, nullptr) != SQLITE_OK) {
        if (error) *error = db->db_ ? QString::fromUtf8(sqlite3_errmsg(db->db_)) : QString("cannot open database");
        return nullptr;
    }
    sqlite3_busy_timeout(db->db_, 5000);
    if (!readonly) {
        db->exec("PRAGMA journal_mode=WAL");
        db->exec("PRAGMA synchronous=NORMAL");
    }
    db->exec("PRAGMA foreign_keys=ON");
    db->exec("PRAGMA temp_store=MEMORY");
    return db;
}

Db::~Db() {
    if (db_) sqlite3_close_v2(db_);
}

bool Db::exec(const QString& sql, QString* error) {
    char* err = nullptr;
    if (sqlite3_exec(db_, sql.toUtf8().constData(), nullptr, nullptr, &err) != SQLITE_OK) {
        const QString e = err ? QString::fromUtf8(err) : QString("sqlite error");
        if (error) *error = e;
        else qWarning() << "sqlite exec failed:" << e;
        sqlite3_free(err);
        return false;
    }
    return true;
}

Stmt Db::prepare(const QString& sql) {
    sqlite3_stmt* s = nullptr;
    const QByteArray b = sql.toUtf8();
    if (sqlite3_prepare_v2(db_, b.constData(), b.size(), &s, nullptr) != SQLITE_OK) {
        qWarning() << "sqlite prepare failed:" << last_error() << sql.left(200);
        return {};
    }
    return Stmt(this, s);
}

int Db::user_version() {
    auto s = prepare("PRAGMA user_version");
    return s.step() ? static_cast<int>(s.i64(0)) : -1;
}
bool Db::set_user_version(int v) { return exec(QString("PRAGMA user_version=%1").arg(v)); }
qint64 Db::last_insert_id() const { return sqlite3_last_insert_rowid(db_); }
int Db::changes() const { return sqlite3_changes(db_); }
QString Db::last_error() const { return db_ ? QString::fromUtf8(sqlite3_errmsg(db_)) : QString(); }

Transaction::Transaction(Db& db) : db_(db), begun_(db.exec("BEGIN IMMEDIATE")) {}
Transaction::~Transaction() {
    if (begun_ && !done_) db_.exec("ROLLBACK");
}
bool Transaction::commit() {
    if (!begun_) return false;
    // A COMMIT that fails can leave the transaction open: the destructor then rolls it back, or a write reported as failed
    // would go in with a later one.
    done_ = db_.exec("COMMIT");
    return done_;
}

namespace {

// A whole copy of the store at `path`, what is still in its WAL included, through SQLite's backup: copying the file alone
// misses commits another open window keeps in the WAL. A copy that is there already goes only once the new one is whole.
// Returns the copy's path: `to`, or its .part name when an earlier copy can't be replaced (another program has it open);
// empty when there is no whole copy.
QString copy_store(const QString& path, const QString& to) {
    const QString part = to + ".part";
    QFile::remove(part);
    sqlite3 *src = nullptr, *dst = nullptr;
    bool ok = sqlite3_open_v2(path.toUtf8().constData(), &src, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK &&
              sqlite3_open_v2(part.toUtf8().constData(), &dst, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) == SQLITE_OK;
    if (ok) {
        sqlite3_busy_timeout(src, 5000);
        auto* b = sqlite3_backup_init(dst, "main", src, "main");
        ok = b && sqlite3_backup_step(b, -1) == SQLITE_DONE;
        ok = sqlite3_backup_finish(b) == SQLITE_OK && ok;
    }
    ok = sqlite3_close_v2(dst) == SQLITE_OK && ok;
    sqlite3_close_v2(src);
    if (!ok) {
        QFile::remove(part);
        return {};
    }
    QFile::remove(to);
    return QFile::rename(part, to) ? to : part;
}

}  // namespace

bool migrate(Db& db, const std::vector<QString>& migrations, QString* error, int* from_out) {
    const int known = static_cast<int>(migrations.size());
    auto fail = [&](const char* why) {
        if (error) *error = QString("%1: %2").arg(QString::fromUtf8(why), db.last_error());
        return false;
    };
    const char* const unreadable = "its version can't be read";
    const int from = db.user_version();
    if (from < 0) return fail(unreadable);
    if (from_out) *from_out = from;
    if (from >= known) return true;
    bool copied = false;
    for (int v = from; v < known; ++v) {
        Transaction tx(db);
        if (!tx.begun()) return fail("it needs an update and another program is using it. Close other windows of the app and try again");
        const int at = db.user_version();
        if (at < 0) return fail(unreadable);
        if (at > v) continue;  // another window of the app made this step while this one waited for the lock
        if (from > 0 && !copied) {
            // The lock is held, so the copy is of exactly this version.
            copied = true;
            const QString bak = db.path() + ".bak-v" + QString::number(v);
            const QString copy = copy_store(db.path(), bak);
            if (copy.isEmpty()) qWarning() << "no copy of the store from before the update:" << bak;
            else if (copy != bak) qWarning() << "the copy of the store from before the update is" << copy << "- an earlier one is in use:" << bak;
        }
        if (!db.exec(migrations[static_cast<std::size_t>(v)], error)) return false;
        if (!db.set_user_version(v + 1) || !tx.commit()) return fail("its update could not be saved");
    }
    // A newer build may have taken the file past the versions known here while this one waited: that counts as opened so.
    const int now = db.user_version();
    if (now < 0) return fail(unreadable);
    if (now > known && from_out) *from_out = now;
    return true;
}

}  // namespace swa::store
