#pragma once

#include "Database.h"

#include <filesystem>
#include <string>
#include <vector>

namespace token_usage {

struct ParserReport {
    SourceKind source{};
    std::vector<std::filesystem::path> roots;
    std::uint64_t events_seen{};
    std::uint64_t files_scanned{};
    std::uint64_t parse_errors{};
    bool available{};
    std::wstring error;
};

struct ParserPaths {
    std::vector<std::filesystem::path> codex_roots;
    std::vector<std::filesystem::path> claude_roots;
    // Antigravity 数据根目录(含 conversations\*.db),默认 %USERPROFILE%\.gemini\antigravity。
    std::filesystem::path antigravity_root;
};

ParserPaths DiscoverParserPaths();
ParserReport ParseCodexLogs(UsageRepository& repository,
                            const std::vector<std::filesystem::path>& roots);
ParserReport ParseClaudeLogs(UsageRepository& repository,
                             const std::vector<std::filesystem::path>& roots);
ParserReport ParseAntigravityLogs(UsageRepository& repository, const std::filesystem::path& root);

} // namespace token_usage

