#include "Utils.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <iomanip>
#include <limits>
#include <sstream>
#include <system_error>

namespace token_usage {
namespace {

constexpr std::int64_t kUnixEpochFileTime = 116444736000000000LL;

bool ParseNumber(std::string_view text, int& value) {
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

std::int64_t FileTimeToUnixMs(const FILETIME& file_time) {
    ULARGE_INTEGER value{};
    value.LowPart = file_time.dwLowDateTime;
    value.HighPart = file_time.dwHighDateTime;
    return (static_cast<std::int64_t>(value.QuadPart) - kUnixEpochFileTime) / 10'000;
}

FILETIME UnixMsToFileTime(std::int64_t timestamp_ms) {
    const auto ticks = static_cast<std::uint64_t>(timestamp_ms * 10'000 + kUnixEpochFileTime);
    ULARGE_INTEGER value{};
    value.QuadPart = ticks;
    return FILETIME{value.LowPart, value.HighPart};
}

int UtcOffsetMinutes(const SYSTEMTIME& utc, const SYSTEMTIME& local) {
    FILETIME utc_as_file{};
    FILETIME local_as_file{};
    if (!SystemTimeToFileTime(&utc, &utc_as_file) || !SystemTimeToFileTime(&local, &local_as_file)) {
        return 0;
    }
    return static_cast<int>((FileTimeToUnixMs(local_as_file) - FileTimeToUnixMs(utc_as_file)) / 60'000);
}

} // namespace

std::uint64_t DailyUsage::Total() const {
    std::uint64_t value = 0;
    for (const auto part : by_source) {
        value = SaturatingAdd(value, part);
    }
    return value;
}

std::wstring GetEnvironmentVariableString(const wchar_t* name) {
    const DWORD length = GetEnvironmentVariableW(name, nullptr, 0);
    if (length == 0) {
        return {};
    }
    std::wstring value(length, L'\0');
    const DWORD written = GetEnvironmentVariableW(name, value.data(), length);
    if (written == 0 || written >= length) {
        return {};
    }
    value.resize(written);
    return value;
}

std::filesystem::path GetUserProfileDirectory() {
    auto profile = GetEnvironmentVariableString(L"USERPROFILE");
    return profile.empty() ? std::filesystem::current_path() : std::filesystem::path(profile);
}

std::filesystem::path GetPluginDataDirectory() {
    auto local_app_data = GetEnvironmentVariableString(L"LOCALAPPDATA");
    auto root = local_app_data.empty() ? GetUserProfileDirectory() / L"AppData" / L"Local"
                                       : std::filesystem::path(local_app_data);
    return root / L"TrafficMonitorTokenUsage";
}

std::string WideToUtf8(std::wstring_view value) {
    if (value.empty()) {
        return {};
    }
    const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                                            static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (length <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
                        result.data(), length, nullptr, nullptr);
    return result;
}

std::wstring Utf8ToWide(std::string_view value) {
    if (value.empty()) {
        return {};
    }
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                                            static_cast<int>(value.size()), nullptr, 0);
    if (length <= 0) {
        return {};
    }
    std::wstring result(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
                        result.data(), length);
    return result;
}

std::optional<std::int64_t> ParseTimestampUtcMs(std::string_view value) {
    if (value.size() < 19) {
        return std::nullopt;
    }
    SYSTEMTIME time{};
    int year = 0;
    int month = 0;
    int day = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
    if (!ParseNumber(value.substr(0, 4), year) || value[4] != '-' ||
        !ParseNumber(value.substr(5, 2), month) || value[7] != '-' ||
        !ParseNumber(value.substr(8, 2), day) || (value[10] != 'T' && value[10] != ' ') ||
        !ParseNumber(value.substr(11, 2), hour) || value[13] != ':' ||
        !ParseNumber(value.substr(14, 2), minute) || value[16] != ':' ||
        !ParseNumber(value.substr(17, 2), second)) {
        return std::nullopt;
    }

    time.wYear = static_cast<WORD>(year);
    time.wMonth = static_cast<WORD>(month);
    time.wDay = static_cast<WORD>(day);
    time.wHour = static_cast<WORD>(hour);
    time.wMinute = static_cast<WORD>(minute);
    time.wSecond = static_cast<WORD>(second);

    std::size_t position = 19;
    int milliseconds = 0;
    if (position < value.size() && value[position] == '.') {
        ++position;
        int digits = 0;
        while (position < value.size() && value[position] >= '0' && value[position] <= '9') {
            if (digits < 3) {
                milliseconds = milliseconds * 10 + (value[position] - '0');
            }
            ++digits;
            ++position;
        }
        while (digits < 3) {
            milliseconds *= 10;
            ++digits;
        }
    }
    time.wMilliseconds = static_cast<WORD>(milliseconds);

    int offset_minutes = 0;
    if (position < value.size() && (value[position] == '+' || value[position] == '-')) {
        const int sign = value[position] == '-' ? -1 : 1;
        if (position + 6 > value.size()) {
            return std::nullopt;
        }
        int offset_hour = 0;
        int offset_minute = 0;
        if (!ParseNumber(value.substr(position + 1, 2), offset_hour) || value[position + 3] != ':' ||
            !ParseNumber(value.substr(position + 4, 2), offset_minute)) {
            return std::nullopt;
        }
        offset_minutes = sign * (offset_hour * 60 + offset_minute);
    }

    FILETIME file_time{};
    if (!SystemTimeToFileTime(&time, &file_time)) {
        return std::nullopt;
    }
    return FileTimeToUnixMs(file_time) - static_cast<std::int64_t>(offset_minutes) * 60'000;
}

LocalDateTime GetLocalDateTime(std::int64_t timestamp_ms) {
    const FILETIME utc_file = UnixMsToFileTime(timestamp_ms);
    FILETIME local_file{};
    SYSTEMTIME utc{};
    SYSTEMTIME local{};
    FileTimeToSystemTime(&utc_file, &utc);
    FileTimeToLocalFileTime(&utc_file, &local_file);
    FileTimeToSystemTime(&local_file, &local);
    return LocalDateTime{
        local.wYear,
        local.wMonth,
        local.wDay,
        local.wHour,
        local.wMinute,
        local.wSecond,
        UtcOffsetMinutes(utc, local),
    };
}

std::string LocalDayFromUtcMs(std::int64_t timestamp_ms) {
    const auto value = GetLocalDateTime(timestamp_ms);
    std::ostringstream stream;
    stream << std::setfill('0') << std::setw(4) << value.year << '-' << std::setw(2) << value.month
           << '-' << std::setw(2) << value.day;
    return stream.str();
}

std::int64_t UtcNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

AutoRefreshSlot CurrentAutoRefreshSlot(std::int64_t timestamp_ms) {
    auto local = GetLocalDateTime(timestamp_ms);
    local.minute = local.minute < 30 ? 0 : 30;
    local.second = 0;
    std::ostringstream stream;
    stream << std::setfill('0') << std::setw(4) << local.year << std::setw(2) << local.month
           << std::setw(2) << local.day << 'T' << std::setw(2) << local.hour << std::setw(2)
           << local.minute << (local.utc_offset_minutes >= 0 ? '+' : '-') << std::setw(4)
           << std::abs(local.utc_offset_minutes);
    return AutoRefreshSlot{stream.str(), local};
}

std::wstring NextAutoRefreshText(std::int64_t timestamp_ms) {
    auto local = GetLocalDateTime(timestamp_ms);
    int next_hour = local.hour;
    int next_minute = 0;
    if (local.minute < 30) {
        next_minute = 30;
    } else {
        next_hour = (next_hour + 1) % 24;
    }
    wchar_t buffer[16]{};
    swprintf_s(buffer, L"%02d:%02d", next_hour, next_minute);
    return buffer;
}

std::wstring FormatLocalTime(std::int64_t timestamp_ms) {
    if (timestamp_ms <= 0) {
        return L"--";
    }
    const auto local = GetLocalDateTime(timestamp_ms);
    wchar_t buffer[32]{};
    swprintf_s(buffer, L"%04d/%02d/%02d %02d:%02d", local.year, local.month, local.day,
               local.hour, local.minute);
    return buffer;
}

std::wstring FormatTokenCompact(std::uint64_t value) {
    static constexpr std::array<const wchar_t*, 4> suffixes{L"", L"K", L"M", L"B"};
    double display = static_cast<double>(value);
    std::size_t suffix = 0;
    while (display >= 1000.0 && suffix + 1 < suffixes.size()) {
        display /= 1000.0;
        ++suffix;
    }
    std::wostringstream stream;
    if (suffix == 0) {
        stream << value;
    } else {
        stream << std::fixed << std::setprecision(1) << display << suffixes[suffix];
    }
    return stream.str();
}

std::wstring FormatTokenExact(std::uint64_t value) {
    const std::wstring digits = std::to_wstring(value);
    std::wstring result;
    result.reserve(digits.size() + digits.size() / 3);
    for (std::size_t index = 0; index < digits.size(); ++index) {
        if (index > 0 && (digits.size() - index) % 3 == 0) {
            result.push_back(L',');
        }
        result.push_back(digits[index]);
    }
    return result;
}

std::string StableHashHex(std::string_view value) {
    std::uint64_t hash = 14695981039346656037ULL;
    for (const unsigned char byte : value) {
        hash ^= byte;
        hash *= 1099511628211ULL;
    }
    std::ostringstream stream;
    stream << std::hex << std::setfill('0') << std::setw(16) << hash;
    return stream.str();
}

std::uint64_t SaturatingAdd(std::uint64_t left, std::uint64_t right) {
    if (right > std::numeric_limits<std::uint64_t>::max() - left) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return left + right;
}

std::int64_t FileModifiedStamp(const std::filesystem::path& path) {
    std::error_code error;
    const auto modified = std::filesystem::last_write_time(path, error);
    return error ? 0 : static_cast<std::int64_t>(modified.time_since_epoch().count());
}

} // namespace token_usage

