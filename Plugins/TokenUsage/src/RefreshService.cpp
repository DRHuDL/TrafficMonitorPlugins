#include "RefreshService.h"

#include "Utils.h"

#include <algorithm>
#include <stdexcept>

namespace token_usage {
namespace {

// 注意:升级此版本号会清空已缓存的全部历史,而原始日志可能已被清理、无法重建。
// 仅在统计口径变化导致旧数据失效时才允许修改;新增数据来源不需要升级。
constexpr const char* kIndexVersion = "3";

std::string LastSuccessKey(SourceKind source) {
    return std::string("source_") + SourceName(source) + "_last_success";
}

std::string ErrorKey(SourceKind source) {
    return std::string("source_") + SourceName(source) + "_error";
}

std::int64_t ParseIntegerState(const std::optional<std::string>& value) {
    if (!value || value->empty()) {
        return 0;
    }
    try {
        return std::stoll(*value);
    } catch (...) {
        return 0;
    }
}

void AddDayToSnapshot(UsageSnapshot& snapshot, const DailyUsage& day, const std::string& today) {
    for (std::size_t index = 0; index < kSourceCount; ++index) {
        snapshot.history_by_source[index] =
            SaturatingAdd(snapshot.history_by_source[index], day.by_source[index]);
        if (day.local_day == today) {
            snapshot.today_by_source[index] = day.by_source[index];
        }
    }
}

} // namespace

RefreshService::RefreshService(std::filesystem::path data_directory)
    : data_directory_(std::move(data_directory)), database_path_(data_directory_ / L"usage-cache.db") {}

UsageSnapshot RefreshService::LoadCachedSnapshot(const ParserPaths& paths) {
    UsageRepository repository;
    repository.Open(database_path_);
    return BuildSnapshot(repository, paths, nullptr, UtcNowMs());
}

RefreshOutcome RefreshService::Refresh(const ParserPaths& paths, const std::string& automatic_slot) {
    UsageRepository repository;
    repository.Open(database_path_);
    RefreshOutcome outcome;
    const auto now = UtcNowMs();

    if (repository.GetState("index_version") != kIndexVersion) {
        repository.Begin();
        try {
            repository.ResetIndex();
            repository.SetState("index_version", kIndexVersion);
            repository.Commit();
        } catch (...) {
            repository.Rollback();
            throw;
        }
    }

    const auto run_parser = [&](SourceKind source, auto&& parser) {
        auto& report = outcome.reports[SourceIndex(source)];
        try {
            repository.Begin();
            report = parser();
            repository.Commit();
            if (report.error.empty()) {
                repository.SetState(LastSuccessKey(source), std::to_string(now));
                repository.SetState(ErrorKey(source), "");
            } else {
                repository.SetState(ErrorKey(source), WideToUtf8(report.error));
            }
        } catch (const std::exception& error) {
            repository.Rollback();
            report.source = source;
            report.error = Utf8ToWide(error.what());
            repository.SetState(ErrorKey(source), error.what());
        }
    };

    run_parser(SourceKind::Codex, [&] { return ParseCodexLogs(repository, paths.codex_roots); });
    run_parser(SourceKind::Claude, [&] { return ParseClaudeLogs(repository, paths.claude_roots); });
    run_parser(SourceKind::Antigravity,
               [&] { return ParseAntigravityLogs(repository, paths.antigravity_root); });

    repository.Begin();
    try {
        repository.RebuildDailyTotals();
        repository.SetState("last_refresh_utc_ms", std::to_string(now));
        const bool successful = std::none_of(outcome.reports.begin(), outcome.reports.end(),
                                             [](const ParserReport& report) {
                                                 return !report.error.empty();
                                             });
        if (successful && !automatic_slot.empty()) {
            repository.SetState("last_completed_auto_slot", automatic_slot);
            outcome.automatic_slot_completed = true;
        }
        repository.Commit();
    } catch (...) {
        repository.Rollback();
        throw;
    }

    outcome.snapshot = BuildSnapshot(repository, paths, &outcome.reports, now);
    return outcome;
}

std::optional<std::string> RefreshService::LoadState(const std::string& key) const {
    UsageRepository repository;
    repository.Open(database_path_);
    return repository.GetState(key);
}

void RefreshService::SaveState(const std::string& key, const std::string& value) const {
    UsageRepository repository;
    repository.Open(database_path_);
    repository.SetState(key, value);
}

const std::filesystem::path& RefreshService::DatabasePath() const {
    return database_path_;
}

UsageSnapshot RefreshService::BuildSnapshot(
    UsageRepository& repository, const ParserPaths& paths,
    const std::array<ParserReport, kSourceCount>* reports, std::int64_t now_ms) {
    UsageSnapshot snapshot;
    snapshot.daily = repository.LoadDailyTotals();
    const auto today = LocalDayFromUtcMs(now_ms);
    for (const auto& day : snapshot.daily) {
        AddDayToSnapshot(snapshot, day, today);
    }
    for (std::size_t index = 0; index < kSourceCount; ++index) {
        snapshot.today_total = SaturatingAdd(snapshot.today_total, snapshot.today_by_source[index]);
        snapshot.history_total = SaturatingAdd(snapshot.history_total, snapshot.history_by_source[index]);

        const auto source = static_cast<SourceKind>(index);
        auto& status = snapshot.sources[index];
        status.source = source;
        status.event_count = repository.CountEvents(source);
        status.last_success_utc_ms = ParseIntegerState(repository.GetState(LastSuccessKey(source)));
        status.error = Utf8ToWide(repository.GetState(ErrorKey(source)).value_or(""));
        if (reports != nullptr) {
            const auto& report = (*reports)[index];
            status.available = report.available;
            status.path = DisplayPath(report);
            if (!report.error.empty()) {
                status.error = report.error;
            }
        } else if (source == SourceKind::Codex) {
            status.available = std::any_of(paths.codex_roots.begin(), paths.codex_roots.end(),
                                           [](const auto& path) { return std::filesystem::exists(path); });
            status.path = paths.codex_roots.empty() ? std::filesystem::path{} : paths.codex_roots.front();
        } else if (source == SourceKind::Claude) {
            status.available = std::any_of(paths.claude_roots.begin(), paths.claude_roots.end(),
                                           [](const auto& path) { return std::filesystem::exists(path); });
            status.path = paths.claude_roots.empty() ? std::filesystem::path{} : paths.claude_roots.front();
        } else {
            status.available = std::filesystem::exists(paths.antigravity_root);
            status.path = paths.antigravity_root;
        }
    }
    snapshot.last_refresh_utc_ms = ParseIntegerState(repository.GetState("last_refresh_utc_ms"));
    snapshot.next_auto_refresh = NextAutoRefreshText(now_ms);
    snapshot.has_data = snapshot.history_total > 0 ||
                        std::any_of(snapshot.sources.begin(), snapshot.sources.end(),
                                    [](const SourceStatus& status) { return status.event_count > 0; });
    return snapshot;
}

std::filesystem::path RefreshService::DisplayPath(const ParserReport& report) {
    for (const auto& root : report.roots) {
        if (std::filesystem::exists(root)) {
            return root;
        }
    }
    return report.roots.empty() ? std::filesystem::path{} : report.roots.front();
}

} // namespace token_usage
