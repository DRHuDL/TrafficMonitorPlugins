#pragma once

#include "Models.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace token_usage {

struct LocalDateTime {
    int year{};
    int month{};
    int day{};
    int hour{};
    int minute{};
    int second{};
    int utc_offset_minutes{};
};

struct AutoRefreshSlot {
    std::string key;
    LocalDateTime local;
};

std::wstring GetEnvironmentVariableString(const wchar_t* name);
std::filesystem::path GetUserProfileDirectory();
std::filesystem::path GetPluginDataDirectory();
std::string WideToUtf8(std::wstring_view value);
std::wstring Utf8ToWide(std::string_view value);
std::optional<std::int64_t> ParseTimestampUtcMs(std::string_view value);
std::string LocalDayFromUtcMs(std::int64_t timestamp_ms);
std::int64_t UtcNowMs();
LocalDateTime GetLocalDateTime(std::int64_t timestamp_ms);
AutoRefreshSlot CurrentAutoRefreshSlot(std::int64_t timestamp_ms);
std::wstring NextAutoRefreshText(std::int64_t timestamp_ms);
std::wstring FormatLocalTime(std::int64_t timestamp_ms);
std::wstring FormatTokenCompact(std::uint64_t value);
std::wstring FormatTokenExact(std::uint64_t value);
std::string StableHashHex(std::string_view value);
std::uint64_t SaturatingAdd(std::uint64_t left, std::uint64_t right);
std::int64_t FileModifiedStamp(const std::filesystem::path& path);

} // namespace token_usage

