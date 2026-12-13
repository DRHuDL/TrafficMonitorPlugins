#pragma once

#include "Models.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

struct sqlite3;

namespace token_usage {

class UsageRepository {
public:
    UsageRepository() = default;
    ~UsageRepository();
    UsageRepository(const UsageRepository&) = delete;
    UsageRepository& operator=(const UsageRepository&) = delete;

    void Open(const std::filesystem::path& database_path);
    void Close();
    void Begin();
    void Commit();
    void Rollback() noexcept;
    void UpsertEvent(const UsageEvent& event);
    std::optional<SourceState> LoadSourceState(const std::string& source_file);
    void SaveSourceState(const SourceState& state);
    void RebuildDailyTotals();
    std::vector<DailyUsage> LoadDailyTotals();
    std::uint64_t CountEvents(SourceKind source);
    std::optional<std::string> GetState(const std::string& key);
    void SetState(const std::string& key, const std::string& value);
    void DeleteEventsForSourceFile(SourceKind source, const std::string& source_file);
    void ResetIndex();

private:
    void Execute(const char* sql);
    [[noreturn]] void ThrowDatabaseError(const std::string& operation) const;

    sqlite3* database_{};
};

} // namespace token_usage
