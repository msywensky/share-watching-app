// SPDX-License-Identifier: Apache-2.0
#include "store/db.hpp"

#include <QFile>
#include <QFileInfo>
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
    return s.step() ? static_cast<int>(s.i64(0)) : 0;
}
void Db::set_user_version(int v) { exec(QString("PRAGMA user_version=%1").arg(v)); }
qint64 Db::last_insert_id() const { return sqlite3_last_insert_rowid(db_); }
int Db::changes() const { return sqlite3_changes(db_); }
QString Db::last_error() const { return db_ ? QString::fromUtf8(sqlite3_errmsg(db_)) : QString(); }

Transaction::Transaction(Db& db) : db_(db) { db_.exec("BEGIN IMMEDIATE"); }
Transaction::~Transaction() {
    if (!done_) db_.exec("ROLLBACK");
}
bool Transaction::commit() {
    // A COMMIT that fails can leave the transaction open: the destructor then rolls it back, or a write reported as failed
    // would go in with a later one.
    done_ = db_.exec("COMMIT");
    return done_;
}

bool migrate(Db& db, const std::vector<QString>& migrations, QString* error, int* from_out) {
    const int from = db.user_version();
    if (from_out) *from_out = from;
    if (from >= static_cast<int>(migrations.size())) return true;
    if (from > 0 && QFileInfo::exists(db.path())) {
        db.exec("PRAGMA wal_checkpoint(TRUNCATE)");
        const QString bak = db.path() + ".bak-v" + QString::number(from);
        QFile::remove(bak);
        if (!QFile::copy(db.path(), bak)) qWarning() << "no copy of the store from before the update:" << bak;
    }
    for (int v = from; v < static_cast<int>(migrations.size()); ++v) {
        Transaction tx(db);
        if (db.user_version() > v) continue;  // another window of the app made this step while this one waited for the lock
        if (!db.exec(migrations[static_cast<std::size_t>(v)], error)) return false;
        db.set_user_version(v + 1);
        if (!tx.commit()) return false;
    }
    return true;
}

}  // namespace swa::store
