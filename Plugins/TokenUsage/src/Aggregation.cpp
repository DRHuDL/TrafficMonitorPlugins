#include "Aggregation.h"

#include "Utils.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <map>
#include <tuple>

namespace token_usage {
namespace {

struct CivilDate {
    int year{};
    unsigned month{};
    unsigned day{};
};

std::int64_t DaysFromCivil(int year, unsigned month, unsigned day) {
    year -= month <= 2;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const unsigned year_of_era = static_cast<unsigned>(year - era * 400);
    const unsigned day_of_year = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const unsigned day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
    return era * 146097 + static_cast<int>(day_of_era) - 719468;
}

CivilDate CivilFromDays(std::int64_t serial) {
    serial += 719468;
    const std::int64_t era = (serial >= 0 ? serial : serial - 146096) / 146097;
    const unsigned day_of_era = static_cast<unsigned>(serial - era * 146097);
    const unsigned year_of_era =
        (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
    int year = static_cast<int>(year_of_era) + static_cast<int>(era * 400);
    const unsigned day_of_year =
        day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    const unsigned month_part = (5 * day_of_year + 2) / 153;
    const unsigned day = day_of_year - (153 * month_part + 2) / 5 + 1;
    const unsigned month = month_part < 10 ? month_part + 3 : month_part - 9;
    year += month <= 2;
    return CivilDate{year, month, day};
}

bool ParseDay(const std::string& value, CivilDate& date) {
    if (value.size() != 10) {
        return false;
    }
    return sscanf_s(value.c_str(), "%d-%u-%u", &date.year, &date.month, &date.day) == 3;
}

std::string FormatDay(CivilDate date) {
    char buffer[16]{};
    std::snprintf(buffer, sizeof(buffer), "%04d-%02u-%02u", date.year, date.month, date.day);
    return buffer;
}

int MondayWeekday(std::int64_t serial) {
    const int value = static_cast<int>((serial + 3) % 7);
    return value < 0 ? value + 7 : value;
}

std::pair<int, int> IsoWeek(CivilDate date) {
    const auto serial = DaysFromCivil(date.year, date.month, date.day);
    const int weekday = MondayWeekday(serial);
    const auto thursday = CivilFromDays(serial + (3 - weekday));
    const int iso_year = thursday.year;
    const auto january_fourth = DaysFromCivil(iso_year, 1, 4);
    const auto first_monday = january_fourth - MondayWeekday(january_fourth);
    const auto current_monday = serial - weekday;
    return {iso_year, static_cast<int>((current_monday - first_monday) / 7 + 1)};
}

std::wstring DayLabel(CivilDate date) {
    static constexpr std::array<const wchar_t*, 7> weekdays{L"一", L"二", L"三", L"四", L"五", L"六", L"日"};
    const int weekday = MondayWeekday(DaysFromCivil(date.year, date.month, date.day));
    wchar_t buffer[40]{};
    swprintf_s(buffer, L"%04d/%02u/%02u（%s）", date.year, date.month, date.day,
               weekdays[static_cast<std::size_t>(weekday)]);
    return buffer;
}

void AddDaily(AggregatedUsage& target, const DailyUsage& day) {
    for (std::size_t index = 0; index < kSourceCount; ++index) {
        target.by_source[index] = SaturatingAdd(target.by_source[index], day.by_source[index]);
    }
}

} // namespace

std::uint64_t AggregatedUsage::Total() const {
    std::uint64_t value = 0;
    for (const auto part : by_source) {
        value = SaturatingAdd(value, part);
    }
    return value;
}

std::vector<AggregatedUsage> AggregateUsage(const std::vector<DailyUsage>& daily,
                                            AggregationMode mode) {
    std::map<std::string, AggregatedUsage> groups;
    for (const auto& item : daily) {
        CivilDate date{};
        if (!ParseDay(item.local_day, date)) {
            continue;
        }

        std::string key;
        std::wstring label;
        std::string start = item.local_day;
        std::string end = item.local_day;
        if (mode == AggregationMode::Day) {
            key = item.local_day;
            label = DayLabel(date);
        } else if (mode == AggregationMode::Week) {
            const auto [iso_year, iso_week] = IsoWeek(date);
            char key_buffer[16]{};
            std::snprintf(key_buffer, sizeof(key_buffer), "%04d-W%02d", iso_year, iso_week);
            key = key_buffer;
            const auto serial = DaysFromCivil(date.year, date.month, date.day);
            const auto monday = serial - MondayWeekday(serial);
            start = FormatDay(CivilFromDays(monday));
            end = FormatDay(CivilFromDays(monday + 6));
            wchar_t label_buffer[64]{};
            swprintf_s(label_buffer, L"%04d 第%02d周 · %02u/%02u-%02u/%02u", iso_year, iso_week,
                       CivilFromDays(monday).month, CivilFromDays(monday).day,
                       CivilFromDays(monday + 6).month, CivilFromDays(monday + 6).day);
            label = label_buffer;
        } else if (mode == AggregationMode::Month) {
            char key_buffer[16]{};
            std::snprintf(key_buffer, sizeof(key_buffer), "%04d-%02u", date.year, date.month);
            key = key_buffer;
            wchar_t label_buffer[16]{};
            swprintf_s(label_buffer, L"%04d/%02u", date.year, date.month);
            label = label_buffer;
        } else {
            key = std::to_string(date.year);
            label = std::to_wstring(date.year);
        }

        auto [iterator, inserted] = groups.try_emplace(key);
        auto& group = iterator->second;
        if (inserted) {
            group.key = key;
            group.label = label;
            group.start_day = start;
            group.end_day = end;
        } else {
            group.start_day = std::min(group.start_day, start);
            group.end_day = std::max(group.end_day, end);
        }
        AddDaily(group, item);
    }

    std::vector<AggregatedUsage> result;
    result.reserve(groups.size());
    for (auto& [_, value] : groups) {
        result.push_back(std::move(value));
    }
    std::sort(result.begin(), result.end(), [](const auto& left, const auto& right) {
        return left.key > right.key;
    });
    return result;
}

} // namespace token_usage
