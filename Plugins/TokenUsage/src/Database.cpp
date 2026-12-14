#include "Database.h"

#include "Utils.h"

#include <winsqlite/winsqlite3.h>

#include <array>
#include <limits>
#include <memory>
#include <stdexcept>

namespace token_usage {
namespace {

class Statement {
public:
    Statement(sqlite3* database, const char* sql) {
        if (sqlite3_prepare_v2(database, sql, -1, &statement_, nullptr) != SQLITE_OK) {
            throw std::runtime_error(sqlite3_errmsg(database));
        }
    }

    ~Statement() {
        sqlite3_finalize(statement_);
    }

    sqlite3_stmt* Get() const {
        return statement_;
    }

private:
    sqlite3_stmt* statement_{};
};

std::int64_t SqlInteger(std::uint64_t value) {
    if (value > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        throw std::overflow_error("Token count exceeds SQLite INTEGER range");
    }
    return static_cast<std::int64_t>(value);
}

void BindText(sqlite3_stmt* statement, int index, const std::string& value) {
    if (sqlite3_bind_text(statement, index, value.c_str(), static_cast<int>(value.size()), SQLITE_TRANSIENT) !=
        SQLITE_OK) {
        throw std::runtime_error("Failed to bind SQLite text value");
    }
}

void EnsureDone(sqlite3* database, sqlite3_stmt* statement) {
    if (sqlite3_step(statement) != SQLITE_DONE) {
        throw std::runtime_error(sqlite3_errmsg(database));
    }
}

std::uint64_t ColumnToken(sqlite3_stmt* statement, int index) {
    const auto value = sqlite3_column_int64(statement, index);
    return value < 0 ? 0 : static_cast<std::uint64_t>(value);
}

} // namespace

UsageRepository::~UsageRepository() {
    Close();
}

void UsageRepository::Open(const std::filesystem::path& database_path) {
    Close();
    std::filesystem::create_directories(database_path.parent_path());
    const auto utf8_path = WideToUtf8(database_path.wstring());
    if (sqlite3_open_v2(utf8_path.c_str(), &database_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                                                       SQLITE_OPEN_FULLMUTEX,
                        nullptr) != SQLITE_OK) {
        ThrowDatabaseError("open database");
    }
    sqlite3_busy_timeout(database_, 1500);
    Execute("PRAGMA journal_mode=WAL;");
    Execute("PRAGMA synchronous=NORMAL;");
    Execute("PRAGMA foreign_keys=ON;");
    Execute(
        "CREATE TABLE IF NOT EXISTS usage_events("
        "source TEXT NOT NULL,event_key TEXT NOT NULL,occurred_at_utc INTEGER NOT NULL,"
        "local_day TEXT NOT NULL,input_tokens INTEGER NOT NULL,output_tokens INTEGER NOT NULL,"
        "cache_read_tokens INTEGER NOT NULL,cache_write_tokens INTEGER NOT NULL,"
        "reasoning_tokens INTEGER NOT NULL,total_tokens INTEGER NOT NULL,source_file TEXT NOT NULL,"
        "PRIMARY KEY(source,event_key));");
    Execute("CREATE INDEX IF NOT EXISTS idx_usage_events_day ON usage_events(local_day,source);");
    Execute(
        "CREATE TABLE IF NOT EXISTS source_state("
        "source_file TEXT PRIMARY KEY,file_size INTEGER NOT NULL,modified_at INTEGER NOT NULL,"
        "byte_offset INTEGER NOT NULL,last_timestamp INTEGER NOT NULL,last_input INTEGER NOT NULL,"
        "last_output INTEGER NOT NULL,last_cache_read INTEGER NOT NULL,last_cache_write INTEGER NOT NULL,"
        "last_reasoning INTEGER NOT NULL,last_total INTEGER NOT NULL,parser_version INTEGER NOT NULL);");
    Execute(
        "CREATE TABLE IF NOT EXISTS daily_totals("
        "local_day TEXT NOT NULL,source TEXT NOT NULL,total_tokens INTEGER NOT NULL,"
        "PRIMARY KEY(local_day,source));");
    Execute("CREATE TABLE IF NOT EXISTS plugin_state(key TEXT PRIMARY KEY,value TEXT NOT NULL);");
}

void UsageRepository::Close() {
    if (database_ != nullptr) {
        sqlite3_close(database_);
        database_ = nullptr;
    }
}

void UsageRepository::Begin() {
    Execute("BEGIN IMMEDIATE;");
}

void UsageRepository::Commit() {
    Execute("COMMIT;");
}

void UsageRepository::Rollback() noexcept {
    if (database_ != nullptr) {
        sqlite3_exec(database_, "ROLLBACK;", nullptr, nullptr, nullptr);
    }
}

void UsageRepository::UpsertEvent(const UsageEvent& event) {
    static constexpr auto sql =
        "INSERT INTO usage_events(source,event_key,occurred_at_utc,local_day,input_tokens,"
        "output_tokens,cache_read_tokens,cache_write_tokens,reasoning_tokens,total_tokens,source_file)"
        "VALUES(?,?,?,?,?,?,?,?,?,?,?) ON CONFLICT(source,event_key) DO UPDATE SET "
        "occurred_at_utc=excluded.occurred_at_utc,local_day=excluded.local_day,"
        "input_tokens=excluded.input_tokens,output_tokens=excluded.output_tokens,"
        "cache_read_tokens=excluded.cache_read_tokens,cache_write_tokens=excluded.cache_write_tokens,"
        "reasoning_tokens=excluded.reasoning_tokens,total_tokens=excluded.total_tokens,"
        "source_file=excluded.source_file WHERE excluded.total_tokens > usage_events.total_tokens;";
    Statement statement(database_, sql);
    BindText(statement.Get(), 1, SourceName(event.source));
    BindText(statement.Get(), 2, event.event_key);
    sqlite3_bind_int64(statement.Get(), 3, event.occurred_at_utc_ms);
    BindText(statement.Get(), 4, event.local_day);
    sqlite3_bind_int64(statement.Get(), 5, SqlInteger(event.tokens.input));
    sqlite3_bind_int64(statement.Get(), 6, SqlInteger(event.tokens.output));
    sqlite3_bind_int64(statement.Get(), 7, SqlInteger(event.tokens.cache_read));
    sqlite3_bind_int64(statement.Get(), 8, SqlInteger(event.tokens.cache_write));
    sqlite3_bind_int64(statement.Get(), 9, SqlInteger(event.tokens.reasoning));
    sqlite3_bind_int64(statement.Get(), 10, SqlInteger(event.tokens.total));
    BindText(statement.Get(), 11, event.source_file);
    EnsureDone(database_, statement.Get());
}

std::optional<SourceState> UsageRepository::LoadSourceState(const std::string& source_file) {
    Statement statement(database_,
                        "SELECT file_size,modified_at,byte_offset,last_timestamp,last_input,last_output,"
                        "last_cache_read,last_cache_write,last_reasoning,last_total,parser_version "
                        "FROM source_state WHERE source_file=?;");
    BindText(statement.Get(), 1, source_file);
    if (sqlite3_step(statement.Get()) != SQLITE_ROW) {
        return std::nullopt;
    }
    SourceState state;
    state.source_file = source_file;
    state.file_size = ColumnToken(statement.Get(), 0);
    state.modified_at = sqlite3_column_int64(statement.Get(), 1);
    state.byte_offset = ColumnToken(statement.Get(), 2);
    state.last_timestamp = sqlite3_column_int64(statement.Get(), 3);
    state.last_total.input = ColumnToken(statement.Get(), 4);
    state.last_total.output = ColumnToken(statement.Get(), 5);
    state.last_total.cache_read = ColumnToken(statement.Get(), 6);
    state.last_total.cache_write = ColumnToken(statement.Get(), 7);
    state.last_total.reasoning = ColumnToken(statement.Get(), 8);
    state.last_total.total = ColumnToken(statement.Get(), 9);
    state.parser_version = sqlite3_column_int(statement.Get(), 10);
    return state;
}

void UsageRepository::SaveSourceState(const SourceState& state) {
    Statement statement(
        database_,
        "INSERT INTO source_state(source_file,file_size,modified_at,byte_offset,last_timestamp,"
        "last_input,last_output,last_cache_read,last_cache_write,last_reasoning,last_total,parser_version)"
        "VALUES(?,?,?,?,?,?,?,?,?,?,?,?) ON CONFLICT(source_file) DO UPDATE SET "
        "file_size=excluded.file_size,modified_at=excluded.modified_at,byte_offset=excluded.byte_offset,"
        "last_timestamp=excluded.last_timestamp,last_input=excluded.last_input,last_output=excluded.last_output,"
        "last_cache_read=excluded.last_cache_read,last_cache_write=excluded.last_cache_write,"
        "last_reasoning=excluded.last_reasoning,last_total=excluded.last_total,"
        "parser_version=excluded.parser_version;");
    BindText(statement.Get(), 1, state.source_file);
    sqlite3_bind_int64(statement.Get(), 2, SqlInteger(state.file_size));
    sqlite3_bind_int64(statement.Get(), 3, state.modified_at);
    sqlite3_bind_int64(statement.Get(), 4, SqlInteger(state.byte_offset));
    sqlite3_bind_int64(statement.Get(), 5, state.last_timestamp);
    sqlite3_bind_int64(statement.Get(), 6, SqlInteger(state.last_total.input));
    sqlite3_bind_int64(statement.Get(), 7, SqlInteger(state.last_total.output));
    sqlite3_bind_int64(statement.Get(), 8, SqlInteger(state.last_total.cache_read));
    sqlite3_bind_int64(statement.Get(), 9, SqlInteger(state.last_total.cache_write));
    sqlite3_bind_int64(statement.Get(), 10, SqlInteger(state.last_total.reasoning));
    sqlite3_bind_int64(statement.Get(), 11, SqlInteger(state.last_total.total));
    sqlite3_bind_int(statement.Get(), 12, state.parser_version);
    EnsureDone(database_, statement.Get());
}

void UsageRepository::RebuildDailyTotals() {
    Execute("DELETE FROM daily_totals;");
    Execute(
        "INSERT INTO daily_totals(local_day,source,total_tokens) "
        "SELECT local_day,source,SUM(total_tokens) FROM usage_events GROUP BY local_day,source;");
}

std::vector<DailyUsage> UsageRepository::LoadDailyTotals() {
    Statement statement(database_,
                        "SELECT local_day,source,total_tokens FROM daily_totals ORDER BY local_day;");
    std::vector<DailyUsage> result;
    while (sqlite3_step(statement.Get()) == SQLITE_ROW) {
        const auto* day_text = reinterpret_cast<const char*>(sqlite3_column_text(statement.Get(), 0));
        const auto* source_text = reinterpret_cast<const char*>(sqlite3_column_text(statement.Get(), 1));
        if (day_text == nullptr || source_text == nullptr) {
            continue;
        }
        if (result.empty() || result.back().local_day != day_text) {
            result.push_back(DailyUsage{day_text, {}});
        }
        const std::string source(source_text);
        std::size_t index = kSourceCount;
        if (source == "codex") {
            index = SourceIndex(SourceKind::Codex);
        } else if (source == "claude") {
            index = SourceIndex(SourceKind::Claude);
        } else if (source == "antigravity") {
            index = SourceIndex(SourceKind::Antigravity);
        }
        if (index < kSourceCount) {
            result.back().by_source[index] = ColumnToken(statement.Get(), 2);
        }
    }
    return result;
}

std::uint64_t UsageRepository::CountEvents(SourceKind source) {
    Statement statement(database_, "SELECT COUNT(*) FROM usage_events WHERE source=?;");
    BindText(statement.Get(), 1, SourceName(source));
    return sqlite3_step(statement.Get()) == SQLITE_ROW ? ColumnToken(statement.Get(), 0) : 0;
}

std::optional<std::string> UsageRepository::GetState(const std::string& key) {
    Statement statement(database_, "SELECT value FROM plugin_state WHERE key=?;");
    BindText(statement.Get(), 1, key);
    if (sqlite3_step(statement.Get()) != SQLITE_ROW) {
        return std::nullopt;
    }
    const auto* value = reinterpret_cast<const char*>(sqlite3_column_text(statement.Get(), 0));
    return value == nullptr ? std::optional<std::string>{} : std::string(value);
}

void UsageRepository::SetState(const std::string& key, const std::string& value) {
    Statement statement(database_,
                        "INSERT INTO plugin_state(key,value) VALUES(?,?) ON CONFLICT(key) DO UPDATE SET "
                        "value=excluded.value;");
    BindText(statement.Get(), 1, key);
    BindText(statement.Get(), 2, value);
    EnsureDone(database_, statement.Get());
}

void UsageRepository::DeleteEventsForSourceFile(SourceKind source, const std::string& source_file) {
    Statement statement(database_, "DELETE FROM usage_events WHERE source=? AND source_file=?;");
    BindText(statement.Get(), 1, SourceName(source));
    BindText(statement.Get(), 2, source_file);
    EnsureDone(database_, statement.Get());
}

void UsageRepository::ResetIndex() {
    Execute("DELETE FROM usage_events;");
    Execute("DELETE FROM source_state;");
    Execute("DELETE FROM daily_totals;");
}

void UsageRepository::Execute(const char* sql) {
    char* error = nullptr;
    const int result = sqlite3_exec(database_, sql, nullptr, nullptr, &error);
    if (result != SQLITE_OK) {
        const std::string message = error == nullptr ? "SQLite operation failed" : error;
        sqlite3_free(error);
        throw std::runtime_error(message);
    }
}

[[noreturn]] void UsageRepository::ThrowDatabaseError(const std::string& operation) const {
    const std::string detail = database_ == nullptr ? "unknown SQLite error" : sqlite3_errmsg(database_);
    throw std::runtime_error(operation + ": " + detail);
}

} // namespace token_usage
