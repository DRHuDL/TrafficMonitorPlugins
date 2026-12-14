#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace token_usage {

enum class SourceKind : std::uint8_t {
    Codex = 0,
    Claude = 1,
    Antigravity = 2,
};

inline constexpr std::size_t kSourceCount = 3;

inline const char* SourceName(SourceKind source) {
    switch (source) {
    case SourceKind::Codex:
        return "codex";
    case SourceKind::Claude:
        return "claude";
    case SourceKind::Antigravity:
        return "antigravity";
    }
    return "unknown";
}

inline std::size_t SourceIndex(SourceKind source) {
    return static_cast<std::size_t>(source);
}

struct TokenBreakdown {
    std::uint64_t input{};
    std::uint64_t output{};
    std::uint64_t cache_read{};
    std::uint64_t cache_write{};
    std::uint64_t reasoning{};
    std::uint64_t total{};
};

struct UsageEvent {
    SourceKind source{};
    std::string event_key;
    std::int64_t occurred_at_utc_ms{};
    std::string local_day;
    TokenBreakdown tokens;
    std::string source_file;
};

struct SourceState {
    std::string source_file;
    std::uint64_t file_size{};
    std::int64_t modified_at{};
    std::uint64_t byte_offset{};
    std::int64_t last_timestamp{};
    TokenBreakdown last_total;
    int parser_version{};
};

struct SourceStatus {
    SourceKind source{};
    std::filesystem::path path;
    std::uint64_t event_count{};
    std::int64_t last_success_utc_ms{};
    std::wstring error;
    bool available{};
};

struct DailyUsage {
    std::string local_day;
    std::array<std::uint64_t, kSourceCount> by_source{};

    [[nodiscard]] std::uint64_t Total() const;
};

struct UsageSnapshot {
    std::uint64_t today_total{};
    std::uint64_t history_total{};
    std::array<std::uint64_t, kSourceCount> today_by_source{};
    std::array<std::uint64_t, kSourceCount> history_by_source{};
    std::array<SourceStatus, kSourceCount> sources{};
    std::vector<DailyUsage> daily;
    std::int64_t last_refresh_utc_ms{};
    std::wstring next_auto_refresh;
    bool refreshing{};
    bool has_data{};
};

} // namespace token_usage

