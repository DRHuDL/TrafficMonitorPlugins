#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <numeric>

namespace token_usage {

enum HistoryColumnIndex : int {
    HistoryPeriodColumn = 0,
    HistoryAgentColumn,
    HistoryChartColumn,
    HistoryColumnCount,
};

struct HistoryColumnLayout {
    std::array<int, HistoryColumnCount> widths{};
};

inline int ScaleHistoryLayoutValue(int value, int dpi) {
    const auto effective_dpi = std::max(dpi, 1);
    return static_cast<int>((static_cast<std::int64_t>(value) * effective_dpi + 48) / 96);
}

inline HistoryColumnLayout CalculateHistoryColumnLayout(int available_width, int dpi) {
    HistoryColumnLayout result;
    if (available_width <= 0) {
        return result;
    }

    // 合计列使用稳定短表头，将更多横向空间留给多 Agent 构成趋势。
    static constexpr std::array<int, HistoryColumnCount> ideal_base{
        142, 135, 178,
    };
    static constexpr std::array<int, HistoryColumnCount> minimum_base{
        112, 105, 148,
    };

    std::array<int, HistoryColumnCount> ideal{};
    std::array<int, HistoryColumnCount> minimum{};
    for (std::size_t index = 0; index < ideal.size(); ++index) {
        ideal[index] = ScaleHistoryLayoutValue(ideal_base[index], dpi);
        minimum[index] = ScaleHistoryLayoutValue(minimum_base[index], dpi);
    }

    const auto sum = [](const auto& values) {
        return std::accumulate(values.begin(), values.end(), 0);
    };
    const int ideal_total = sum(ideal);
    const int minimum_total = sum(minimum);

    if (available_width >= ideal_total) {
        result.widths = ideal;
    } else if (available_width >= minimum_total) {
        const int available_stretch = available_width - minimum_total;
        const int ideal_stretch = ideal_total - minimum_total;
        for (std::size_t index = 0; index < result.widths.size(); ++index) {
            const int column_stretch = ideal[index] - minimum[index];
            result.widths[index] =
                minimum[index] + column_stretch * available_stretch / ideal_stretch;
        }
    } else {
        // 极窄窗口仍按比例压缩全部列，避免回退为横向滚动。
        for (std::size_t index = 0; index < result.widths.size(); ++index) {
            result.widths[index] = minimum[index] * available_width / minimum_total;
        }
    }

    const int assigned = sum(result.widths);
    result.widths[HistoryChartColumn] += std::max(0, available_width - assigned);
    return result;
}

} // namespace token_usage
