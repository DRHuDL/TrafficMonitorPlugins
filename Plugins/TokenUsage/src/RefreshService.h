#pragma once

#include "Parsers.h"
#include "Utils.h"

#include <filesystem>
#include <optional>
#include <string>

namespace token_usage {

struct RefreshOutcome {
    UsageSnapshot snapshot;
    std::array<ParserReport, kSourceCount> reports;
    bool automatic_slot_completed{};
};

class RefreshService {
public:
    explicit RefreshService(std::filesystem::path data_directory = GetPluginDataDirectory());

    UsageSnapshot LoadCachedSnapshot(const ParserPaths& paths = DiscoverParserPaths());
    RefreshOutcome Refresh(const ParserPaths& paths, const std::string& automatic_slot = {});
    std::optional<std::string> LoadState(const std::string& key) const;
    void SaveState(const std::string& key, const std::string& value) const;
    [[nodiscard]] const std::filesystem::path& DatabasePath() const;

private:
    UsageSnapshot BuildSnapshot(UsageRepository& repository, const ParserPaths& paths,
                                const std::array<ParserReport, kSourceCount>* reports,
                                std::int64_t now_ms);
    static std::filesystem::path DisplayPath(const ParserReport& report);

    std::filesystem::path data_directory_;
    std::filesystem::path database_path_;
};

} // namespace token_usage
