#pragma once
#include <sqlite3.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace montaduo::project {

class SqliteError : public std::runtime_error {
public:
    int code;
    explicit SqliteError(int c, const std::string& message) : std::runtime_error(message), code(c) {}
};

struct SqliteDeleter {
    void operator()(sqlite3* db) const {
        if (db) sqlite3_close(db);
    }
};

struct StmtDeleter {
    void operator()(sqlite3_stmt* stmt) const {
        if (stmt) sqlite3_finalize(stmt);
    }
};

using DbPtr = std::unique_ptr<sqlite3, SqliteDeleter>;
using StmtPtr = std::unique_ptr<sqlite3_stmt, StmtDeleter>;

inline void check(int rc, sqlite3* db, const char* what) {
    if (rc == SQLITE_OK || rc == SQLITE_ROW || rc == SQLITE_DONE) return;
    std::string msg = what;
    msg += ": ";
    msg += db ? sqlite3_errmsg(db) : sqlite3_errstr(rc);
    throw SqliteError(rc, msg);
}

inline DbPtr openDb(const std::string& path, bool exclusive = true) {
    sqlite3* raw = nullptr;
    int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX | SQLITE_OPEN_URI;
    int rc = sqlite3_open_v2(path.c_str(), &raw, flags, nullptr);
    DbPtr db(raw);
    if (rc != SQLITE_OK) throw SqliteError(rc, sqlite3_errmsg(raw ? raw : nullptr));
    check(sqlite3_busy_timeout(db.get(), 5000), db.get(), "busy_timeout");
    check(sqlite3_exec(db.get(), "PRAGMA foreign_keys=ON; PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;", nullptr,
                       nullptr, nullptr),
          db.get(), "pragma");
    if (exclusive) {
        // Application layer still serializes writers; this is a safety net.
        check(sqlite3_exec(db.get(), "PRAGMA locking_mode=NORMAL;", nullptr, nullptr, nullptr), db.get(), "locking");
    }
    return db;
}

inline StmtPtr prepare(sqlite3* db, std::string_view sql) {
    sqlite3_stmt* stmt = nullptr;
    check(sqlite3_prepare_v2(db, sql.data(), static_cast<int>(sql.size()), &stmt, nullptr), db, "prepare");
    return StmtPtr(stmt);
}

inline void bindText(sqlite3_stmt* stmt, int idx, const std::string& value) {
    check(sqlite3_bind_text(stmt, idx, value.c_str(), static_cast<int>(value.size()), SQLITE_TRANSIENT),
          sqlite3_db_handle(stmt), "bind_text");
}

inline void bindTextOrNull(sqlite3_stmt* stmt, int idx, const std::optional<std::string>& value) {
    if (!value) {
        check(sqlite3_bind_null(stmt, idx), sqlite3_db_handle(stmt), "bind_null");
        return;
    }
    bindText(stmt, idx, *value);
}

inline void bindInt64(sqlite3_stmt* stmt, int idx, int64_t value) {
    check(sqlite3_bind_int64(stmt, idx, value), sqlite3_db_handle(stmt), "bind_int64");
}

inline void bindDouble(sqlite3_stmt* stmt, int idx, double value) {
    check(sqlite3_bind_double(stmt, idx, value), sqlite3_db_handle(stmt), "bind_double");
}

inline std::string columnText(sqlite3_stmt* stmt, int idx) {
    const auto* t = reinterpret_cast<const char*>(sqlite3_column_text(stmt, idx));
    return t ? std::string(t) : std::string{};
}

class Transaction {
public:
    explicit Transaction(sqlite3* db) : db_(db) {
        check(sqlite3_exec(db_, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr), db_, "begin");
    }
    ~Transaction() {
        if (!done_ && db_) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        }
    }
    void commit() {
        check(sqlite3_exec(db_, "COMMIT;", nullptr, nullptr, nullptr), db_, "commit");
        done_ = true;
    }
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;

private:
    sqlite3* db_{nullptr};
    bool done_{false};
};

}  // namespace montaduo::project
