#include "database.hpp"

#include "logger.hpp"

#include <climits>
#include <utility>

namespace payment_gateway {

namespace {

constexpr int kBusyTimeoutMs = 5000;

std::string sqlite_error(sqlite3* db, const char* context) {
    std::string message = context;
    message += ": ";
    if (db != nullptr) {
        message += sqlite3_errmsg(db);
        message += " (code ";
        message += std::to_string(sqlite3_extended_errcode(db));
        message += ")";
    } else {
        message += "no connection";
    }
    return message;
}

int exec_trusted(sqlite3* db, const char* sql, std::string& error_out) {
    char* error = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &error);
    if (rc != SQLITE_OK) {
        error_out = error != nullptr ? error : sqlite3_errmsg(db);
    }
    sqlite3_free(error);
    return rc;
}

} // namespace

Database::Database(const std::string& filename) {
    // TODO: sqlite3_open_v2(), busy_timeout, connection failure cleanup.
    // A connection must belong to one worker. Initialize WAL once for file DB.
    if (filename.empty()) throw DatabaseError("open: empty database path");

    sqlite3* db = nullptr;
    const int rc = sqlite3_open_v2(filename.c_str(), &db,
                                   SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                                       SQLITE_OPEN_NOMUTEX,
                                   nullptr);
    if (rc != SQLITE_OK) {
        // sqlite3_open_v2 may allocate a handle even on failure.
        std::string message = sqlite_error(db, "open");
        sqlite3_close(db);
        throw DatabaseError(message);
    }
    db_ = db;

    sqlite3_extended_result_codes(db_, 1);
    if (sqlite3_busy_timeout(db_, kBusyTimeoutMs) != SQLITE_OK) {
        std::string message = sqlite_error(db_, "busy_timeout");
        sqlite3_close(db_);
        db_ = nullptr;
        throw DatabaseError(message);
    }
    std::string error;
    if (exec_trusted(db_, "PRAGMA foreign_keys = ON", error) != SQLITE_OK) {
        sqlite3_close(db_);
        db_ = nullptr;
        throw DatabaseError("foreign_keys: " + error);
    }
}
Database::~Database() noexcept {
    // TODO: close the owned connection; ensure all statements finalized first.
    if (db_ == nullptr) return;

    if (sqlite3_close(db_) != SQLITE_OK) {
        try {
            log("database close failed: unfinalized statement or open transaction");
        } catch (...) {
        }
        // Last resort so the handle is not leaked; the connection is released
        // once the remaining statements are finalized.
        sqlite3_close_v2(db_);
    }
    db_ = nullptr;
}
Statement Database::prepare(const std::string& sql) {
    // TODO: sqlite3_prepare_v2; reject trailing SQL beyond one statement.
    if (sql.size() > static_cast<std::size_t>(INT_MAX)) {
        throw DatabaseError("prepare: SQL text too long");
    }
    sqlite3_stmt* raw = nullptr;
    const char* tail = nullptr;
    const int rc = sqlite3_prepare_v2(db_, sql.c_str(), static_cast<int>(sql.size()),
                                      &raw, &tail);
    // Take ownership immediately so every exit path below finalizes it.
    Statement statement(raw);
    if (rc != SQLITE_OK) throw DatabaseError(sqlite_error(db_, "prepare"));
    if (raw == nullptr) throw DatabaseError("prepare: empty SQL statement");

    // Exactly one statement: anything after it other than whitespace or ';'
    // is rejected rather than silently ignored.
    if (tail != nullptr) {
        for (; *tail != '\0'; ++tail) {
            const char c = *tail;
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r' && c != ';') {
                throw DatabaseError("prepare: trailing SQL after first statement");
            }
        }
    }
    return statement;
}
void Database::execute_trusted(const std::string& sql) {
    // TODO: sqlite3_exec; for fixed, application-controlled SQL only.
    std::string error;
    if (exec_trusted(db_, sql.c_str(), error) != SQLITE_OK) {
        throw DatabaseError("execute: " + error);
    }    
}
Transaction Database::begin_transaction() {
    // TODO: BEGIN IMMEDIATE; construct a rollback-on-destruction guard.
    execute_trusted("BEGIN IMMEDIATE");
    return Transaction(*this);
}
std::int64_t Database::last_insert_id() const {
    // TODO: sqlite3_last_insert_rowid.
    return static_cast<std::int64_t>(sqlite3_last_insert_rowid(db_));
}
int Database::changes() const {
    // TODO: sqlite3_changes.
    return sqlite3_changes(db_);
}

Statement::Statement(sqlite3_stmt* statement) noexcept : statement_(statement) {}
Statement::~Statement() noexcept {
    // TODO: sqlite3_finalize(statement_). Must not throw.
    sqlite3_finalize(statement_);
}
Statement::Statement(Statement&& other) noexcept : statement_(other.statement_) {
    other.statement_ = nullptr;
}
Statement& Statement::operator=(Statement&& other) noexcept {
    // TODO: finalize currently owned statement before taking other's pointer.
    if (this != &other) {
        sqlite3_finalize(statement_);
        statement_ = other.statement_;
        other.statement_ = nullptr;
    }
    return *this;
}

namespace {

void check_bind(sqlite3_stmt* statement, int rc, const char* context) {
    if (rc != SQLITE_OK) {
        throw DatabaseError(sqlite_error(sqlite3_db_handle(statement), context));
    }
}

void check_index(sqlite3_stmt* statement, int index) {
    if (statement == nullptr) throw DatabaseError("bind: statement was moved from");
    if (index < 1 || index > sqlite3_bind_parameter_count(statement)) {
        throw DatabaseError("bind: parameter index out of range");
    }
}

int named_index(sqlite3_stmt* statement, std::string_view name) {
    if (statement == nullptr) throw DatabaseError("bind: statement was moved from");
    // sqlite3_bind_parameter_index needs a NUL-terminated name, including
    // its prefix character (":stan").
    const std::string key(name);
    const int index = sqlite3_bind_parameter_index(statement, key.c_str());
    if (index == 0) throw DatabaseError("bind: unknown parameter name " + key);
    return index;
}

} // namespace

void Statement::bind(int index, std::int64_t value) {
    // TODO: sqlite3_bind_int64; validate index and return code.
    check_index(statement_, index);
    check_bind(statement_,
               sqlite3_bind_int64(statement_, index, static_cast<sqlite3_int64>(value)),
               "bind int64");
}
void Statement::bind(int index, std::string_view value) {
    // TODO: sqlite3_bind_text(..., SQLITE_TRANSIENT), length check.
    check_index(statement_, index);
    if (value.size() > static_cast<std::size_t>(INT_MAX)) {
        throw DatabaseError("bind text: value too long");
    }
    // An explicit length is used because string_view is not NUL-terminated.
    // SQLITE_TRANSIENT makes SQLite copy the bytes before returning.
    check_bind(statement_,
               sqlite3_bind_text(statement_, index, value.data(),
                                 static_cast<int>(value.size()), SQLITE_TRANSIENT),
               "bind text");
}
void Statement::bind_null(int index) {
    // TODO: sqlite3_bind_null.
    check_index(statement_, index);
    check_bind(statement_, sqlite3_bind_null(statement_, index), "bind NULL");
}
void Statement::bind(std::string_view name, std::int64_t value) {
    // TODO: sqlite3_bind_parameter_index; reuse typed positional overload.
    bind(named_index(statement_, name), value);
}
void Statement::bind(std::string_view name, std::string_view value) {
    // TODO: sqlite3_bind_parameter_index; reuse typed positional overload.
    bind(named_index(statement_, name), value);
}
bool Statement::step() {
    // TODO: sqlite3_step: SQLITE_ROW/SQLITE_DONE/errors.
    if (statement_ == nullptr) throw DatabaseError("step: statement was moved from");
    const int rc = sqlite3_step(statement_);
    if (rc == SQLITE_ROW) return true;
    if (rc == SQLITE_DONE) return false;
    // SQLITE_BUSY here means the busy timeout already expired.
    throw DatabaseError(sqlite_error(sqlite3_db_handle(statement_), "step"));
}

namespace {

void check_column(sqlite3_stmt* statement, int column) {
    if (statement == nullptr) throw DatabaseError("column: statement was moved from");
    if (column < 0 || column >= sqlite3_column_count(statement)) {
        throw DatabaseError("column: index out of range");
    }
}

} // namespace

std::int64_t Statement::column_int64(int column) const {
    check_column(statement_, column);
    return static_cast<std::int64_t>(sqlite3_column_int64(statement_, column));
}
std::string Statement::column_text(int column) const {
    check_column(statement_, column);
    const auto* text = sqlite3_column_text(statement_, column);
    if (text == nullptr) return {}; // NULL column; use column_is_null() to tell apart
    // Ask for the length after column_text so the byte count matches the
    // converted value. Copy now: the pointer dies on the next step/reset.
    const int bytes = sqlite3_column_bytes(statement_, column);
    return std::string(reinterpret_cast<const char*>(text), static_cast<std::size_t>(bytes));
}
bool Statement::column_is_null(int column) const {
    check_column(statement_, column);
    return sqlite3_column_type(statement_, column) == SQLITE_NULL;
}
void Statement::reset() {
    // TODO: sqlite3_reset + sqlite3_clear_bindings; check errors.
    if (statement_ == nullptr) throw DatabaseError("reset: statement was moved from");
    // sqlite3_reset returns the error of the previous step, if any; the
    // statement is still reset, so the bindings are cleared regardless.
    const int rc = sqlite3_reset(statement_);
    sqlite3_clear_bindings(statement_);
    if (rc != SQLITE_OK) {
        throw DatabaseError(sqlite_error(sqlite3_db_handle(statement_), "reset"));
    }
}

Transaction::Transaction(Database& database) : database_(&database), active_(true) {}
Transaction::~Transaction() noexcept {
    // TODO: ROLLBACK if active_ (must not throw; log safely if necessary).
    if (!active_ || database_ == nullptr) return;
    active_ = false;
    // autocommit != 0 means SQLite already ended the transaction itself
    // (for example after SQLITE_FULL or an I/O error): nothing to undo.
    if (sqlite3_get_autocommit(database_->db_) != 0) return;
    std::string error;
    if (exec_trusted(database_->db_, "ROLLBACK", error) != SQLITE_OK) {
        // A destructor must not throw: report and continue.
        try {
            log("database rollback failed: " + error);
        } catch (...) {
        }
    }
}
Transaction::Transaction(Transaction&& other) noexcept
    : database_(other.database_), active_(other.active_) {
    other.database_ = nullptr; other.active_ = false;
}
Transaction& Transaction::operator=(Transaction&& other) noexcept {
    // TODO: rollback own active transaction before taking ownership.
    if (this != &other) {
        if (active_ && database_ != nullptr && sqlite3_get_autocommit(database_->db_) == 0) {
            std::string error;
            exec_trusted(database_->db_, "ROLLBACK", error);
        }
        database_ = other.database_;
        active_ = other.active_;
        other.database_ = nullptr;
        other.active_ = false;
    }
    return *this;
}
void Transaction::commit() {
    // TODO: COMMIT; mark inactive only after successful commit.
    if (!active_ || database_ == nullptr) throw DatabaseError("commit: no active transaction");
    std::string error;
    if (exec_trusted(database_->db_, "COMMIT", error) != SQLITE_OK) {
        // Still active: if the caller does not retry, the destructor rolls back.
        throw DatabaseError("commit: " + error);
    }
    active_ = false;
}
void Transaction::rollback() {
    // TODO: ROLLBACK; mark inactive after successful rollback.
    if (!active_ || database_ == nullptr) throw DatabaseError("rollback: no active transaction");
    std::string error;
    const int rc = exec_trusted(database_->db_, "ROLLBACK", error);
    if (rc != SQLITE_OK && sqlite3_get_autocommit(database_->db_) == 0) {
        throw DatabaseError("rollback: " + error);
    }
    // Either ROLLBACK succeeded or SQLite already ended the transaction.
    active_ = false;
}

} // namespace payment_gateway