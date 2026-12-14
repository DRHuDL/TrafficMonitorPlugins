#pragma once

#include "Models.h"

#include <array>
#include <cstdint>
#include <limits>
#include <string>

namespace token_usage {

inline constexpr int kDefaultAgentMask = 1 << static_cast<int>(SourceKind::Codex);
inline constexpr int kAllAgentMask = static_cast<int>((1U << kSourceCount) - 1U);

inline int NormalizeAgentMask(int mask) {
    const int normalized = mask & kAllAgentMask;
    return normalized == 0 ? kDefaultAgentMask : normalized;
}

inline std::uint64_t SelectedAgentTotal(
    const std::array<std::uint64_t, kSourceCount>& values, int mask) {
    const int normalized = NormalizeAgentMask(mask);
    std::uint64_t total = 0;
    for (std::size_t index = 0; index < values.size(); ++index) {
        if ((normalized & (1 << index)) == 0) {
            continue;
        }
        if (values[index] > std::numeric_limits<std::uint64_t>::max() - total) {
            return std::numeric_limits<std::uint64_t>::max();
        }
        total += values[index];
    }
    return total;
}

inline int SelectedAgentCount(int mask) {
    const int normalized = NormalizeAgentMask(mask);
    int count = 0;
    for (std::size_t index = 0; index < kSourceCount; ++index) {
        if ((normalized & (1 << index)) != 0) {
            ++count;
        }
    }
    return count;
}

inline std::wstring AgentSelectionText(int mask) {
    static constexpr std::array<const wchar_t*, kSourceCount> names{
        L"Codex", L"Claude Code", L"Antigravity",
    };

    const int normalized = NormalizeAgentMask(mask);
    std::wstring text;
    for (std::size_t index = 0; index < names.size(); ++index) {
        if ((normalized & (1 << index)) == 0) {
            continue;
        }
        if (!text.empty()) {
            text += L" + ";
        }
        text += names[index];
    }
    return text;
}

inline std::wstring AgentSelectionSummary(int mask) {
    const int normalized = NormalizeAgentMask(mask);
    const int count = SelectedAgentCount(normalized);
    if (normalized == kAllAgentMask) {
        return L"全部 Agent";
    }
    if (count == 1) {
        return AgentSelectionText(normalized);
    }
    return L"已选 " + std::to_wstring(count) + L" 个 Agent";
}

} // namespace token_usage
