#include "Parsers.h"

#include "Utils.h"

#include <winsqlite/winsqlite3.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <fstream>
#include <limits>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <unordered_set>

namespace token_usage {
namespace {

using Json = nlohmann::json;

constexpr int kCodexParserVersion = 2;
constexpr int kClaudeParserVersion = 1;
constexpr int kAntigravityParserVersion = 1;
// 已入库的 step 之前多回看这么多条,覆盖"较早的回复稍后才写入用量"的情况;重复事件由事件键去重。
constexpr std::int64_t kAntigravityRescanSteps = 20;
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
            const std::string error = database_ == nullptr ? "SQLite database open failed"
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

// ---- Antigravity ----
// Antigravity 把每个会话存成一个 SQLite 库(~/.gemini/antigravity/conversations/<id>.db)。
// steps.metadata 是 protobuf,没有公开 schema,以下字段含义来自对本机数据的观察:
//   字段 1  = 创建时间(Timestamp: 1 秒 / 2 纳秒)
//   字段 9  = 模型用量:2 输入、3 输出、4 缓存写入、5 缓存读取、7 消息 ID
//             (9/10 是输出的子拆分,其和恒等于 3,已包含在输出内,不能重复累加)
// 父/子会话库会复制同一批历史消息,因此事件键只使用消息 ID,不带库名。

struct ProtoField {
    std::uint32_t number{};
    int wire{};
    std::uint64_t value{};
    std::string_view bytes;
};

class ProtoReader {
public:
    explicit ProtoReader(std::string_view data) : data_(data) {}

    bool Next(ProtoField& field) {
        if (position_ >= data_.size()) {
            return false;
        }
        std::uint64_t key = 0;
        if (!Varint(key)) {
            failed_ = true;
            return false;
        }
        field = ProtoField{static_cast<std::uint32_t>(key >> 3), static_cast<int>(key & 7), 0, {}};
        switch (field.wire) {
        case 0:
            failed_ = !Varint(field.value);
            return !failed_;
        case 1:
            return Take(8, field.bytes);
        case 2: {
            std::uint64_t length = 0;
            if (!Varint(length) || length > data_.size() - position_) {
                failed_ = true;
                return false;
            }
            return Take(static_cast<std::size_t>(length), field.bytes);
        }
        case 5:
            return Take(4, field.bytes);
        default:
            failed_ = true;
            return false;
        }
    }

    bool Failed() const {
        return failed_;
    }

private:
    bool Varint(std::uint64_t& value) {
        value = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            if (position_ >= data_.size()) {
                return false;
            }
            const auto byte = static_cast<unsigned char>(data_[position_++]);
            value |= static_cast<std::uint64_t>(byte & 0x7F) << shift;
            if ((byte & 0x80) == 0) {
                return true;
            }
        }
        return false;
    }

    bool Take(std::size_t count, std::string_view& out) {
        if (count > data_.size() - position_) {
            failed_ = true;
            return false;
        }
        out = data_.substr(position_, count);
        position_ += count;
        return true;
    }

    std::string_view data_;
    std::size_t position_{};
    bool failed_{};
};

struct AntigravityStep {
    std::int64_t timestamp_ms{};
    std::string message_id;
    TokenBreakdown tokens;
    bool has_usage{};
};

// 解码失败返回 std::nullopt;没有用量的 step(工具调用等)返回 has_usage=false。
std::optional<AntigravityStep> DecodeAntigravityStep(std::string_view metadata) {
    AntigravityStep step;
    ProtoReader reader(metadata);
    ProtoField field;
    while (reader.Next(field)) {
        if (field.number == 1 && field.wire == 2) {
            ProtoReader inner(field.bytes);
            ProtoField part;
            std::uint64_t seconds = 0;
            std::uint64_t nanos = 0;
            while (inner.Next(part)) {
                if (part.wire != 0) {
                    continue;
                }
                if (part.number == 1) {
                    seconds = part.value;
                } else if (part.number == 2) {
                    nanos = part.value;
                }
            }
            if (seconds > 0 && seconds < 4'102'444'800ULL) {
                step.timestamp_ms = static_cast<std::int64_t>(seconds * 1000 + nanos / 1'000'000);
            }
        } else if (field.number == 9 && field.wire == 2) {
            ProtoReader inner(field.bytes);
            ProtoField part;
            while (inner.Next(part)) {
                if (part.wire == 0) {
                    switch (part.number) {
                    case 2:
                        step.tokens.input = part.value;
                        break;
                    case 3:
                        step.tokens.output = part.value;
                        break;
                    case 4:
                        step.tokens.cache_write = part.value;
                        break;
                    case 5:
                        step.tokens.cache_read = part.value;
                        break;
                    default:
                        break;
                    }
                } else if (part.wire == 2 && part.number == 7) {
                    step.message_id.assign(part.bytes);
                }
            }
            if (inner.Failed()) {
                return std::nullopt;
            }
            step.tokens.total = SaturatingAdd(
                SaturatingAdd(step.tokens.input, step.tokens.output),
                SaturatingAdd(step.tokens.cache_write, step.tokens.cache_read));
            step.has_usage = step.tokens.total > 0;
        }
    }
    if (reader.Failed()) {
        return std::nullopt;
    }
    return step;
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

    // ANTIGRAVITY_HOME 是本插件自定义的覆盖项,Antigravity 本身不提供对应变量。
    const auto antigravity_home = GetEnvironmentVariableString(L"ANTIGRAVITY_HOME");
    paths.antigravity_root = antigravity_home.empty()
                                 ? profile / L".gemini" / L"antigravity"
                                 : std::filesystem::path(antigravity_home);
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

ParserReport ParseAntigravityLogs(UsageRepository& repository, const std::filesystem::path& root) {
    ParserReport report{SourceKind::Antigravity, {root}};
    const auto conversations = root / L"conversations";
    std::error_code error;
    report.available = std::filesystem::exists(conversations, error);
    if (!report.available) {
        return report;
    }

    std::vector<std::filesystem::path> databases;
    for (std::filesystem::directory_iterator iterator(conversations, error), end; iterator != end;
         iterator.increment(error)) {
        if (error) {
            error.clear();
            continue;
        }
        if (iterator->is_regular_file(error) && iterator->path().extension() == L".db") {
            databases.push_back(iterator->path());
        }
    }

    for (const auto& path : databases) {
        try {
            const auto source_file = NormalizedPath(path);
            const auto existing = repository.LoadSourceState(source_file);
            std::int64_t first_index = 0;
            std::int64_t next_index = 0;
            std::int64_t last_timestamp = 0;
            if (existing && existing->parser_version == kAntigravityParserVersion) {
                next_index = static_cast<std::int64_t>(existing->byte_offset);
                first_index = std::max<std::int64_t>(0, next_index - kAntigravityRescanSteps);
                last_timestamp = existing->last_timestamp;
            } else if (existing) {
                repository.DeleteEventsForSourceFile(SourceKind::Antigravity, source_file);
            }

            ReadOnlyDatabase database(path);
            sqlite3_stmt* statement = nullptr;
            if (sqlite3_prepare_v2(database.Get(),
                                   "SELECT idx,metadata FROM steps WHERE idx>=? ORDER BY idx;", -1,
                                   &statement, nullptr) != SQLITE_OK) {
                const std::string message = sqlite3_errmsg(database.Get());
                if (message.starts_with("no such table")) {
                    continue; // 会话库刚创建,尚未写入 steps 表。
                }
                throw std::runtime_error(message);
            }
            sqlite3_bind_int64(statement, 1, first_index);
            const auto stem = WideToUtf8(path.stem().wstring());
            while (sqlite3_step(statement) == SQLITE_ROW) {
                const auto index = sqlite3_column_int64(statement, 0);
                const auto* blob = static_cast<const char*>(sqlite3_column_blob(statement, 1));
                const auto size = sqlite3_column_bytes(statement, 1);
                if (blob == nullptr || size <= 0) {
                    continue;
                }
                const auto step = DecodeAntigravityStep(
                    std::string_view(blob, static_cast<std::size_t>(size)));
                if (!step) {
                    ++report.parse_errors;
                    continue;
                }
                if (!step->has_usage) {
                    continue;
                }
                if (step->timestamp_ms <= 0) {
                    ++report.parse_errors;
                    continue;
                }
                const auto key = step->message_id.empty()
                                     ? "step:" + StableHashHex(stem + "|" + std::to_string(index))
                                     : "msg:" + StableHashHex(step->message_id);
                repository.UpsertEvent(UsageEvent{SourceKind::Antigravity,
                                                  key,
                                                  step->timestamp_ms,
                                                  LocalDayFromUtcMs(step->timestamp_ms),
                                                  step->tokens,
                                                  source_file});
                ++report.events_seen;
                next_index = std::max(next_index, index + 1);
                last_timestamp = std::max(last_timestamp, step->timestamp_ms);
            }
            sqlite3_finalize(statement);
            ++report.files_scanned;
            std::error_code size_error;
            const auto file_size = std::filesystem::file_size(path, size_error);
            repository.SaveSourceState(SourceState{source_file,
                                                   size_error ? 0 : file_size,
                                                   FileModifiedStamp(path),
                                                   static_cast<std::uint64_t>(next_index),
                                                   last_timestamp,
                                                   {},
                                                   kAntigravityParserVersion});
        } catch (const std::exception& database_error) {
            ++report.parse_errors;
            report.error = Utf8ToWide(database_error.what());
        }
    }
    return report;
}

} // namespace token_usage
