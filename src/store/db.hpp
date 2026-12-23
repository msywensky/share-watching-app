// SPDX-License-Identifier: Apache-2.0
// swa_store: thin RAII wrapper over SQLite (design §3.1, §6.1).
#pragma once

#include <QString>

#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;

namespace swa::store {

class Db;

class Stmt {
public:
    Stmt() = default;
    Stmt(Db* db, sqlite3_stmt* s) : db_(db), s_(s) {}
    Stmt(Stmt&& o) noexcept : db_(o.db_), s_(o.s_) { o.s_ = nullptr; }
    Stmt& operator=(Stmt&& o) noexcept;
    ~Stmt();
    bool valid() const { return s_ != nullptr; }

    Stmt& bind(int i, qint64 v);
    Stmt& bind(int i, int v) { return bind(i, static_cast<qint64>(v)); }
    Stmt& bind(int i, double v);  // non-finite binds NULL
    Stmt& bind(int i, const QString& v);
    Stmt& bind_null(int i);
    bool step();  // true = row available
    bool failed() const { return !s_ || failed_; }  // after step() returned false: an error, not the end of the rows
    bool run();   // step to completion; true on success
    void reset();
    qint64 i64(int c) const;
    double f64(int c) const;  // NULL -> NaN
    QString text(int c) const;
    bool is_null(int c) const;

private:
    Db* db_{nullptr};
    sqlite3_stmt* s_{nullptr};
    bool failed_{false};
};

class Db {
public:
    static std::unique_ptr<Db> open(const QString& path, bool readonly = false, QString* error = nullptr);
    ~Db();
    Db(const Db&) = delete;
    Db& operator=(const Db&) = delete;

    bool exec(const QString& sql, QString* error = nullptr);
    Stmt prepare(const QString& sql);
    int user_version();  // -1: it can't be read
    bool set_user_version(int v);
    qint64 last_insert_id() const;
    int changes() const;
    QString last_error() const;
    const QString& path() const { return path_; }
    sqlite3* raw() { return db_; }

private:
    Db() = default;
    sqlite3* db_{nullptr};
    QString path_;
};

class Transaction {
public:
    explicit Transaction(Db& db);
    ~Transaction();
    // False: it never started (another program held the write lock past the busy timeout). A statement run now would commit on
    // its own, so nothing that must go in whole may run.
    bool begun() const { return begun_; }
    bool commit();

private:
    Db& db_;
    bool begun_{false}, done_{false};
};

// Applies forward-only numbered migrations, each in its own transaction, all or none of it; copies the store to
// <path>.bak-v<version> first (P19). Another window may be doing the same: a step it already made is skipped.
// `from`, when given, receives the version the file had before any migration ran, or the version it has now when a newer
// build moved it past the ones known here meanwhile. False: the store must not be used; `error` says why.
bool migrate(Db& db, const std::vector<QString>& migrations, QString* error = nullptr, int* from = nullptr);

}  // namespace swa::store
