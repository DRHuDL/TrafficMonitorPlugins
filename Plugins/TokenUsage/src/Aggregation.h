#pragma once

#include "Models.h"

#include <string>
#include <vector>

namespace token_usage {

enum class AggregationMode {
    Day,
    Week,
    Month,
    Year,
};

struct AggregatedUsage {
    std::string key;
    std::wstring label;
    std::string start_day;
    std::string end_day;
    std::array<std::uint64_t, kSourceCount> by_source{};

    [[nodiscard]] std::uint64_t Total() const;
};

std::vector<AggregatedUsage> AggregateUsage(const std::vector<DailyUsage>& daily,
                                            AggregationMode mode);

} // namespace token_usage

