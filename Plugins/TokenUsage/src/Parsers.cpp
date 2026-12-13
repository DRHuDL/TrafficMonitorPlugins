#include "Parsers.h"

#include "Utils.h"

#include <winsqlite/winsqlite3.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <unordered_set>

namespace token_usage {
namespace {

using Json = nlohmann::json;

constexpr int kCodexParserVersion = 2;
constexpr int kClaudeParserVersion = 1;
constexpr int kOpenCodeParserVersion = 1;
constexpr std::int64_t kCodexReplayPendingState = -1;
constexpr std::int64_t kCodexNativeTaskToleranceMs = 3000;

struct CompletedChunk {
    std::string content;
    std::uint64_t new_offset{};
    bool reset{};
};

std::string NormalizedPath(const std::filesystem::path& path) {
    std::error_code error;
    auto normalized = std::filesystem::weakly_canonical(path, error);
    if (error) {
        normalized = std::filesystem::absolute(path, error);
    }
    return WideToUtf8(normalized.wstring());
}

std::uint64_t JsonUnsigned(const Json& object, const char* key) {
    if (!object.is_object() || !object.contains(key)) {
        return 0;
    }
    const auto& value = object[key];
    if (value.is_number_unsigned()) {
        return value.get<std::uint64_t>();
    }
    if (value.is_number_integer()) {
        const auto signed_value = value.get<std::int64_t>();
        return signed_value > 0 ? static_cast<std::uint64_t>(signed_value) : 0;
    }
    if (value.is_string()) {
        std::uint64_t parsed = 0;
        const auto& text = value.get_ref<const std::string&>();
        const auto result = std::from_chars(text.data(), text.data() + text.size(), parsed);
        return result.ec == std::errc{} ? parsed : 0;
    }
    return 0;
}

std::string JsonString(const Json& object, const char* key) {
    if (!object.is_object() || !object.contains(key) || !object[key].is_string()) {
        return {};
    }
    return object[key].get<std::string>();
}

TokenBreakdown CodexBreakdown(const Json& usage) {
    TokenBreakdown result;
    result.input = JsonUnsigned(usage, "input_tokens");
    result.output = JsonUnsigned(usage, "output_tokens");
    result.cache_read = JsonUnsigned(usage, "cached_input_tokens");
    result.cache_write = JsonUnsigned(usage, "cache_write_input_tokens");
    result.reasoning = JsonUnsigned(usage, "reasoning_output_tokens");
    result.total = JsonUnsigned(usage, "total_tokens");
    if (result.total == 0) {
        result.total = SaturatingAdd(result.input, result.output);
    }
    return result;
}

TokenBreakdown SubtractBreakdown(const TokenBreakdown& current, const TokenBreakdown& previous) {
    const auto subtract = [](std::uint64_t value, std::uint64_t old) {
        return value >= old ? value - old : value;
    };
    return TokenBreakdown{
        subtract(current.input, previous.input),
        subtract(current.output, previous.output),
        subtract(current.cache_read, previous.cache_read),
        subtract(current.cache_write, previous.cache_write),
        subtract(current.reasoning, previous.reasoning),
        subtract(current.total, previous.total),
    };
}

TokenBreakdown ClaudeBreakdown(const Json& usage) {
    TokenBreakdown result;
    result.input = JsonUnsigned(usage, "input_tokens");
    result.output = JsonUnsigned(usage, "output_tokens");
    result.cache_write = JsonUnsigned(usage, "cache_creation_input_tokens");
    result.cache_read = JsonUnsigned(usage, "cache_read_input_tokens");
    result.total = SaturatingAdd(result.input, result.output);
    result.total = SaturatingAdd(result.total, result.cache_write);
    result.total = SaturatingAdd(result.total, result.cache_read);
    return result;
}

TokenBreakdown OpenCodeBreakdown(const Json& tokens) {
    TokenBreakdown result;
    result.input = JsonUnsigned(tokens, "input");
    result.output = JsonUnsigned(tokens, "output");
    result.reasoning = JsonUnsigned(tokens, "reasoning");
    if (tokens.contains("cache") && tokens["cache"].is_object()) {
        result.cache_read = JsonUnsigned(tokens["cache"], "read");
        result.cache_write = JsonUnsigned(tokens["cache"], "write");
    }
    result.total = JsonUnsigned(tokens, "total");
    if (result.total == 0) {
        result.total = SaturatingAdd(result.input, result.output);
        result.total = SaturatingAdd(result.total, result.cache_read);
        result.total = SaturatingAdd(result.total, result.cache_write);
    }
    return result;
}

CompletedChunk ReadCompletedChunk(const std::filesystem::path& path,
                                  const std::optional<SourceState>& existing,
                                  int parser_version) {
    std::error_code error;
    const auto file_size = std::filesystem::file_size(path, error);
    if (error) {
        throw std::runtime_error("Unable to read JSONL file size");
    }
    std::uint64_t offset = 0;
    bool reset = false;
    if (existing && existing->parser_version == parser_version && file_size >= existing->byte_offset) {
        offset = existing->byte_offset;
    } else if (existing) {
        reset = true;
    }
    if (offset >= file_size) {
        return CompletedChunk{{}, offset, reset};
    }

    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        throw std::runtime_error("Unable to open JSONL file");
    }
    stream.seekg(static_cast<std::streamoff>(offset));
    std::string content(static_cast<std::size_t>(file_size - offset), '\0');
    stream.read(content.data(), static_cast<std::streamsize>(content.size()));
    content.resize(static_cast<std::size_t>(stream.gcount()));
    const auto newline = content.find_last_of('\n');
    if (newline == std::string::npos) {
        return CompletedChunk{{}, offset, reset};
    }
    content.resize(newline + 1);
    return CompletedChunk{std::move(content), offset + newline + 1, reset};
}

template <typename Callback>
void VisitLines(const std::string& content, Callback&& callback) {
    std::size_t start = 0;
    while (start < content.size()) {
        const auto end = content.find('\n', start);
        if (end == std::string::npos) {
            break;
        }
        auto line = std::string_view(content).substr(start, end - start);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (!line.empty()) {
            callback(line);
        }
        start = end + 1;
    }
}

struct CodexReplayBoundary {
    bool candidate{};
    bool pending{};
    std::size_t native_line{};
};

std::string CodexParentSessionId(const Json& value) {
    if (JsonString(value, "type") != "session_meta" || !value.contains("payload") ||
        !value["payload"].is_object()) {
        return {};
    }
    const auto& payload = value["payload"];
    auto parent = JsonString(payload, "forked_from_id");
    if (!parent.empty() || !payload.contains("source") || !payload["source"].is_object()) {
        return parent;
    }
    const auto& source = payload["source"];
    if (!source.contains("subagent") || !source["subagent"].is_object()) {
        return {};
    }
    const auto& subagent = source["subagent"];
    if (!subagent.contains("thread_spawn") || !subagent["thread_spawn"].is_object()) {
        return {};
    }
    return JsonString(subagent["thread_spawn"], "parent_thread_id");
}

bool IsCodexTaskStarted(const Json& value) {
    return JsonString(value, "type") == "event_msg" && value.contains("payload") &&
           value["payload"].is_object() && JsonString(value["payload"], "type") == "task_started";
}

bool IsNativeCodexTaskStart(const Json& value) {
    if (!IsCodexTaskStarted(value)) {
        return false;
    }
    const auto timestamp = ParseTimestampUtcMs(JsonString(value, "timestamp")).value_or(0);
    const auto started_seconds = JsonUnsigned(value["payload"], "started_at");
    if (timestamp <= 0 || started_seconds == 0 ||
        started_seconds > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max() / 1000)) {
        return false;
    }
    const auto started = static_cast<std::int64_t>(started_seconds) * 1000;
    const auto difference = timestamp >= started ? timestamp - started : started - timestamp;
    return difference <= kCodexNativeTaskToleranceMs;
}

CodexReplayBoundary DetectCodexReplayBoundary(const std::string& content,
                                               bool replay_pending) {
    CodexReplayBoundary result;
    result.candidate = replay_pending;
    std::size_t line_index = 0;
    bool found = false;
    VisitLines(content, [&](std::string_view line) {
        const auto current_line = line_index++;
        if (found || (line.find("session_meta") == std::string_view::npos &&
                      line.find("task_started") == std::string_view::npos)) {
            return;
        }
        const auto value = Json::parse(line, nullptr, false);
        if (value.is_discarded() || !value.is_object()) {
            return;
        }
        if (!result.candidate && !CodexParentSessionId(value).empty()) {
            result.candidate = true;
            return;
        }
        if (!result.candidate || !IsCodexTaskStarted(value)) {
            return;
        }
        if ((!replay_pending && current_line == 1) || IsNativeCodexTaskStart(value)) {
            result.native_line = current_line;
            found = true;
        }
    });
    result.pending = result.candidate && !found;
    if (result.pending) {
        result.native_line = std::numeric_limits<std::size_t>::max();
    }
    return result;
}

std::vector<std::filesystem::path> JsonlFiles(const std::vector<std::filesystem::path>& roots) {
    std::set<std::filesystem::path> files;
    for (const auto& root : roots) {
        std::error_code error;
        if (!std::filesystem::exists(root, error)) {
            continue;
        }
        for (std::filesystem::recursive_directory_iterator iterator(
                 root, std::filesystem::directory_options::skip_permission_denied, error),
             end;
             iterator != end; iterator.increment(error)) {
            if (error) {
                error.clear();
                continue;
            }
            if (iterator->is_regular_file(error) && iterator->path().extension() == L".jsonl") {
                files.insert(iterator->path());
            }
        }
    }
    return {files.begin(), files.end()};
}

void AddUniqueRoot(std::vector<std::filesystem::path>& roots, const std::filesystem::path& root) {
    if (root.empty()) {
        return;
    }
    const auto normalized = root.lexically_normal();
    if (std::find(roots.begin(), roots.end(), normalized) == roots.end()) {
        roots.push_back(normalized);
    }
}

std::vector<std::wstring> SplitPaths(const std::wstring& value) {
    std::vector<std::wstring> result;
    std::size_t start = 0;
    while (start <= value.size()) {
        const auto end = value.find_first_of(L",;", start);
        auto part = value.substr(start, end == std::wstring::npos ? value.size() - start : end - start);
        if (!part.empty()) {
            result.push_back(std::move(part));
        }
        if (end == std::wstring::npos) {
            break;
        }
        start = end + 1;
    }
    return result;
}

bool HasAnyRoot(const std::vector<std::filesystem::path>& roots) {
    std::error_code error;
    return std::any_of(roots.begin(), roots.end(), [&](const auto& root) {
        return std::filesystem::exists(root, error);
    });
}

std::int64_t JsonTimestampMs(const Json& object, const char* key) {
    if (!object.is_object() || !object.contains(key)) {
        return 0;
    }
    const auto& value = object[key];
    if (value.is_number_integer()) {
        return value.get<std::int64_t>();
    }
    if (value.is_number_unsigned()) {
        const auto number = value.get<std::uint64_t>();
        return number <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())
                   ? static_cast<std::int64_t>(number)
                   : 0;
    }
    if (value.is_string()) {
        return ParseTimestampUtcMs(value.get_ref<const std::string&>()).value_or(0);
    }
    return 0;
}

void ParseClaudeEnvelope(UsageRepository& repository, const Json& root, const std::string& path,
                         ParserReport& report) {
    const Json* envelope = &root;
    if (root.contains("data") && root["data"].is_object() && root["data"].contains("message") &&
        root["data"]["message"].is_object()) {
        envelope = &root["data"]["message"];
    }
    if (!envelope->contains("message") || !(*envelope)["message"].is_object()) {
        return;
    }
    const auto& message = (*envelope)["message"];
    if (!message.contains("usage") || !message["usage"].is_object()) {
        return;
    }
    const auto timestamp_text = JsonString(*envelope, "timestamp").empty()
                                    ? JsonString(root, "timestamp")
                                    : JsonString(*envelope, "timestamp");
    const auto timestamp = ParseTimestampUtcMs(timestamp_text).value_or(0);
    if (timestamp <= 0) {
        ++report.parse_errors;
        return;
    }
    const auto message_id = JsonString(message, "id");
    const auto request_id = JsonString(*envelope, "requestId").empty()
                                ? JsonString(root, "requestId")
                                : JsonString(*envelope, "requestId");
    const auto session_id = JsonString(root, "sessionId");
    const auto key_source = !message_id.empty() ? message_id
                                                 : session_id + "|" + request_id + "|" + timestamp_text;
    auto usage = ClaudeBreakdown(message["usage"]);
    if (usage.total > 0) {
        repository.UpsertEvent(UsageEvent{SourceKind::Claude,
                                          "message:" + StableHashHex(key_source),
                                          timestamp,
                                          LocalDayFromUtcMs(timestamp),
                                          usage,
                                          path});
        ++report.events_seen;
    }

    if (message["usage"].contains("iterations") && message["usage"]["iterations"].is_array()) {
        std::size_t advisor_index = 0;
        for (const auto& iteration : message["usage"]["iterations"]) {
            if (!iteration.is_object() || JsonString(iteration, "type") != "advisor_message") {
                continue;
            }
            const auto advisor = ClaudeBreakdown(iteration);
            if (advisor.total == 0) {
                continue;
            }
            repository.UpsertEvent(UsageEvent{SourceKind::Claude,
                                              "advisor:" + StableHashHex(key_source + "|" +
                                                                           std::to_string(advisor_index)),
                                              timestamp,
                                              LocalDayFromUtcMs(timestamp),
                                              advisor,
                                              path});
            ++advisor_index;
            ++report.events_seen;
        }
    }
}

class ReadOnlyDatabase {
public:
    explicit ReadOnlyDatabase(const std::filesystem::path& path) {
        const auto utf8 = WideToUtf8(path.wstring());
        if (sqlite3_open_v2(utf8.c_str(), &database_, SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX,
                            nullptr) != SQLITE_OK) {
            const std::string error = database_ == nullptr ? "OpenCode database open failed"
                                                            : sqlite3_errmsg(database_);
            if (database_ != nullptr) {
                sqlite3_close(database_);
                database_ = nullptr;
            }
            throw std::runtime_error(error);
        }
        sqlite3_busy_timeout(database_, 1000);
    }

    ~ReadOnlyDatabase() {
        if (database_ != nullptr) {
            sqlite3_close(database_);
        }
    }

    sqlite3* Get() const {
        return database_;
    }

private:
    sqlite3* database_{};
};

void ParseOpenCodeMessage(UsageRepository& repository, const std::string& id,
                          const std::string& session_id, std::int64_t row_timestamp,
                          const Json& data, const std::string& source_file, ParserReport& report) {
    if (!data.contains("tokens") || !data["tokens"].is_object()) {
        return;
    }
    auto tokens = OpenCodeBreakdown(data["tokens"]);
    if (tokens.total == 0) {
        return;
    }
    std::int64_t timestamp = row_timestamp;
    if (data.contains("time") && data["time"].is_object()) {
        timestamp = JsonTimestampMs(data["time"], "created");
    }
    if (timestamp <= 0) {
        ++report.parse_errors;
        return;
    }
    const auto key = id.empty() ? session_id + "|" + std::to_string(timestamp) : id;
    repository.UpsertEvent(UsageEvent{SourceKind::OpenCode,
                                      "message:" + StableHashHex(key),
                                      timestamp,
                                      LocalDayFromUtcMs(timestamp),
                                      tokens,
                                      source_file});
    ++report.events_seen;
}

} // namespace

ParserPaths DiscoverParserPaths() {
    ParserPaths paths;
    const auto profile = GetUserProfileDirectory();

    auto codex_home = GetEnvironmentVariableString(L"CODEX_HOME");
    const auto codex_root = codex_home.empty() ? profile / L".codex" : std::filesystem::path(codex_home);
    AddUniqueRoot(paths.codex_roots, codex_root / L"sessions");
    AddUniqueRoot(paths.codex_roots, codex_root / L"archived_sessions");

    const auto claude_config = GetEnvironmentVariableString(L"CLAUDE_CONFIG_DIR");
    for (const auto& configured : SplitPaths(claude_config)) {
        const std::filesystem::path root(configured);
        AddUniqueRoot(paths.claude_roots, root.filename() == L"projects" ? root : root / L"projects");
    }
    const auto xdg_config = GetEnvironmentVariableString(L"XDG_CONFIG_HOME");
    if (!xdg_config.empty()) {
        AddUniqueRoot(paths.claude_roots, std::filesystem::path(xdg_config) / L"claude" / L"projects");
    }
    AddUniqueRoot(paths.claude_roots, profile / L".config" / L"claude" / L"projects");
    AddUniqueRoot(paths.claude_roots, profile / L".claude" / L"projects");

    const auto opencode_data = GetEnvironmentVariableString(L"OPENCODE_DATA_DIR");
    paths.opencode_root = opencode_data.empty() ? profile / L".local" / L"share" / L"opencode"
                                                 : std::filesystem::path(opencode_data);
    return paths;
}

ParserReport ParseCodexLogs(UsageRepository& repository,
                            const std::vector<std::filesystem::path>& roots) {
    ParserReport report{SourceKind::Codex, roots};
    report.available = HasAnyRoot(roots);
    if (!report.available) {
        return report;
    }
    for (const auto& path : JsonlFiles(roots)) {
        try {
            const auto source_file = NormalizedPath(path);
            const auto existing = repository.LoadSourceState(source_file);
            const auto chunk = ReadCompletedChunk(path, existing, kCodexParserVersion);
            if (chunk.content.empty()) {
                continue;
            }
            if (chunk.reset) {
                repository.DeleteEventsForSourceFile(SourceKind::Codex, source_file);
            }
            ++report.files_scanned;
            const bool replay_pending = !chunk.reset && existing &&
                                        existing->last_timestamp == kCodexReplayPendingState;
            const auto replay = (!existing || chunk.reset || replay_pending)
                                    ? DetectCodexReplayBoundary(chunk.content, replay_pending)
                                    : CodexReplayBoundary{};
            TokenBreakdown previous = chunk.reset || !existing ? TokenBreakdown{} : existing->last_total;
            std::size_t line_index = 0;
            VisitLines(chunk.content, [&](std::string_view line) {
                const auto current_line = line_index++;
                if (line.find("\"token_count\"") == std::string_view::npos) {
                    return;
                }
                const auto value = Json::parse(line, nullptr, false);
                if (value.is_discarded()) {
                    ++report.parse_errors;
                    return;
                }
                if (JsonString(value, "type") != "event_msg" || !value.contains("payload") ||
                    !value["payload"].is_object() || JsonString(value["payload"], "type") != "token_count") {
                    return;
                }
                const auto& payload = value["payload"];
                if (!payload.contains("info") || !payload["info"].is_object()) {
                    return;
                }
                const auto& info = payload["info"];
                TokenBreakdown usage;
                TokenBreakdown cumulative = previous;
                const auto previous_total = previous;
                const bool has_last = info.contains("last_token_usage") &&
                                      info["last_token_usage"].is_object();
                const bool has_cumulative = info.contains("total_token_usage") &&
                                            info["total_token_usage"].is_object();
                if (has_cumulative) {
                    cumulative = CodexBreakdown(info["total_token_usage"]);
                    if (previous.total == 0 && has_last) {
                        usage = CodexBreakdown(info["last_token_usage"]);
                    } else if (cumulative.total != previous.total) {
                        usage = SubtractBreakdown(cumulative, previous);
                    }
                    previous = cumulative;
                } else if (has_last) {
                    usage = CodexBreakdown(info["last_token_usage"]);
                }
                const bool inherited = replay.candidate && current_line < replay.native_line;
                if (inherited || usage.total == 0) {
                    return;
                }
                const auto timestamp_text = JsonString(value, "timestamp");
                const auto timestamp = ParseTimestampUtcMs(timestamp_text).value_or(0);
                if (timestamp <= 0) {
                    ++report.parse_errors;
                    return;
                }
                const auto session = WideToUtf8(path.stem().wstring());
                std::string event_material;
                if (has_cumulative && cumulative.total >= previous_total.total) {
                    event_material = session + "|range|" + std::to_string(previous_total.total) + "|" +
                                     std::to_string(cumulative.total);
                } else {
                    event_material = session + "|reset|" + timestamp_text + "|" +
                                     std::to_string(usage.total);
                }
                repository.UpsertEvent(UsageEvent{SourceKind::Codex,
                                                  "token:" + StableHashHex(event_material),
                                                  timestamp,
                                                  LocalDayFromUtcMs(timestamp),
                                                  usage,
                                                  source_file});
                ++report.events_seen;
            });
            std::error_code error;
            const auto file_size = std::filesystem::file_size(path, error);
            repository.SaveSourceState(SourceState{source_file,
                                                   error ? chunk.new_offset : file_size,
                                                   FileModifiedStamp(path),
                                                   chunk.new_offset,
                                                   replay.pending ? kCodexReplayPendingState : 0,
                                                   previous,
                                                   kCodexParserVersion});
        } catch (const std::exception& error) {
            ++report.parse_errors;
            report.error = Utf8ToWide(error.what());
        }
    }
    return report;
}

ParserReport ParseClaudeLogs(UsageRepository& repository,
                             const std::vector<std::filesystem::path>& roots) {
    ParserReport report{SourceKind::Claude, roots};
    report.available = HasAnyRoot(roots);
    if (!report.available) {
        return report;
    }
    for (const auto& path : JsonlFiles(roots)) {
        try {
            const auto source_file = NormalizedPath(path);
            const auto existing = repository.LoadSourceState(source_file);
            const auto chunk = ReadCompletedChunk(path, existing, kClaudeParserVersion);
            if (chunk.content.empty()) {
                continue;
            }
            ++report.files_scanned;
            VisitLines(chunk.content, [&](std::string_view line) {
                if (line.find("\"usage\"") == std::string_view::npos) {
                    return;
                }
                const auto value = Json::parse(line, nullptr, false);
                if (value.is_discarded()) {
                    ++report.parse_errors;
                    return;
                }
                ParseClaudeEnvelope(repository, value, source_file, report);
            });
            std::error_code error;
            const auto file_size = std::filesystem::file_size(path, error);
            repository.SaveSourceState(SourceState{source_file,
                                                   error ? chunk.new_offset : file_size,
                                                   FileModifiedStamp(path),
                                                   chunk.new_offset,
                                                   0,
                                                   {},
                                                   kClaudeParserVersion});
        } catch (const std::exception& error) {
            ++report.parse_errors;
            report.error = Utf8ToWide(error.what());
        }
    }
    return report;
}

ParserReport ParseOpenCodeLogs(UsageRepository& repository, const std::filesystem::path& root) {
    ParserReport report{SourceKind::OpenCode, {root}};
    std::error_code error;
    report.available = std::filesystem::exists(root, error);
    if (!report.available) {
        return report;
    }

    std::vector<std::filesystem::path> databases;
    for (std::filesystem::directory_iterator iterator(root, error), end; iterator != end;
         iterator.increment(error)) {
        if (error) {
            error.clear();
            continue;
        }
        const auto name = iterator->path().filename().wstring();
        if (iterator->is_regular_file(error) && iterator->path().extension() == L".db" &&
            (name == L"opencode.db" || name.starts_with(L"opencode-"))) {
            databases.push_back(iterator->path());
        }
    }

    std::unordered_set<std::string> database_ids;
    for (const auto& path : databases) {
        try {
            const auto source_file = NormalizedPath(path);
            const auto existing = repository.LoadSourceState(source_file);
            const auto start_timestamp = existing ? std::max<std::int64_t>(0, existing->last_timestamp - 300'000) : 0;
            ReadOnlyDatabase database(path);
            sqlite3_stmt* statement = nullptr;
            const char* sql =
                "SELECT id,session_id,time_created,data FROM message WHERE time_created>=? "
                "ORDER BY time_created,id;";
            if (sqlite3_prepare_v2(database.Get(), sql, -1, &statement, nullptr) != SQLITE_OK) {
                throw std::runtime_error(sqlite3_errmsg(database.Get()));
            }
            sqlite3_bind_int64(statement, 1, start_timestamp);
            std::int64_t last_timestamp = existing ? existing->last_timestamp : 0;
            while (sqlite3_step(statement) == SQLITE_ROW) {
                const auto* id_text = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0));
                const auto* session_text = reinterpret_cast<const char*>(sqlite3_column_text(statement, 1));
                const auto timestamp = sqlite3_column_int64(statement, 2);
                const auto* data_text = reinterpret_cast<const char*>(sqlite3_column_text(statement, 3));
                const std::string id = id_text == nullptr ? "" : id_text;
                database_ids.insert(id);
                if (data_text == nullptr) {
                    ++report.parse_errors;
                    continue;
                }
                const auto data = Json::parse(data_text, nullptr, false);
                if (data.is_discarded()) {
                    ++report.parse_errors;
                    continue;
                }
                ParseOpenCodeMessage(repository, id, session_text == nullptr ? "" : session_text,
                                     timestamp, data, source_file, report);
                last_timestamp = std::max(last_timestamp, timestamp);
            }
            sqlite3_finalize(statement);
            ++report.files_scanned;
            std::error_code size_error;
            const auto size = std::filesystem::file_size(path, size_error);
            repository.SaveSourceState(SourceState{source_file,
                                                   size_error ? 0 : size,
                                                   FileModifiedStamp(path),
                                                   0,
                                                   last_timestamp,
                                                   {},
                                                   kOpenCodeParserVersion});
        } catch (const std::exception& database_error) {
            ++report.parse_errors;
            report.error = Utf8ToWide(database_error.what());
        }
    }

    const auto legacy_root = root / L"storage" / L"message";
    if (std::filesystem::exists(legacy_root, error)) {
        for (std::filesystem::recursive_directory_iterator iterator(
                 legacy_root, std::filesystem::directory_options::skip_permission_denied, error),
             end;
             iterator != end; iterator.increment(error)) {
            if (error) {
                error.clear();
                continue;
            }
            if (!iterator->is_regular_file(error) || iterator->path().extension() != L".json") {
                continue;
            }
            try {
                std::ifstream stream(iterator->path(), std::ios::binary);
                const Json data = Json::parse(stream, nullptr, false);
                if (data.is_discarded()) {
                    ++report.parse_errors;
                    continue;
                }
                const auto id = JsonString(data, "id").empty()
                                    ? WideToUtf8(iterator->path().stem().wstring())
                                    : JsonString(data, "id");
                if (database_ids.contains(id)) {
                    continue;
                }
                const auto session = JsonString(data, "sessionID");
                const auto timestamp = data.contains("time") && data["time"].is_object()
                                           ? JsonTimestampMs(data["time"], "created")
                                           : 0;
                ParseOpenCodeMessage(repository, id, session, timestamp, data,
                                     NormalizedPath(iterator->path()), report);
                ++report.files_scanned;
            } catch (const std::exception& file_error) {
                ++report.parse_errors;
                report.error = Utf8ToWide(file_error.what());
            }
        }
    }
    return report;
}

} // namespace token_usage
