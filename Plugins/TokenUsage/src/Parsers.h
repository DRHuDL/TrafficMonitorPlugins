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
    std::filesystem::path opencode_root;
};

ParserPaths DiscoverParserPaths();
ParserReport ParseCodexLogs(UsageRepository& repository,
                            const std::vector<std::filesystem::path>& roots);
ParserReport ParseClaudeLogs(UsageRepository& repository,
                             const std::vector<std::filesystem::path>& roots);
ParserReport ParseOpenCodeLogs(UsageRepository& repository, const std::filesystem::path& root);

} // namespace token_usage

