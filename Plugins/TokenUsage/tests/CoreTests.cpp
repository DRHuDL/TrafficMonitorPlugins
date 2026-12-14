#include "Aggregation.h"
#include "AgentSelection.h"
#include "Database.h"
#include "HistoryLayout.h"
#include "Parsers.h"
#include "Utils.h"

#include <winsqlite/winsqlite3.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace token_usage;

namespace {

void Require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void TestFormatting() {
    Require(FormatTokenCompact(999) == L"999", "integer formatting failed");
    Require(FormatTokenCompact(1'250) == L"1.2K", "compact K formatting failed");
    Require(FormatTokenCompact(13'428'769) == L"13.4M", "compact M formatting failed");
    Require(FormatTokenExact(13'428'769) == L"13,428,769", "exact formatting failed");
}

void TestTimestamp() {
    const auto utc = ParseTimestampUtcMs("2026-07-22T16:10:30.125Z");
    const auto offset = ParseTimestampUtcMs("2026-07-23T00:10:30.125+08:00");
    Require(utc.has_value() && offset.has_value() && *utc == *offset,
            "timestamp offset normalization failed");
    Require(LocalDayFromUtcMs(*utc) == "2026-07-23", "local day conversion failed");
}

void TestAggregation() {
    std::vector<DailyUsage> daily{
        {"2025-12-31", {10, 20, 30}},
        {"2026-01-01", {1, 2, 3}},
        {"2026-01-05", {4, 5, 6}},
        {"2026-02-01", {7, 8, 9}},
    };
    const auto weeks = AggregateUsage(daily, AggregationMode::Week);
    Require(weeks.size() == 3, "ISO week grouping failed");
    Require(weeks.back().key == "2026-W01", "ISO week-year boundary failed");
    Require(weeks.back().Total() == 66, "weekly total failed");
    const auto months = AggregateUsage(daily, AggregationMode::Month);
    Require(months.size() == 3 && months.front().key == "2026-02", "month grouping failed");
    const auto days = AggregateUsage(daily, AggregationMode::Day);
    const auto years = AggregateUsage(daily, AggregationMode::Year);
    Require(days.size() == 4 && days.front().key == "2026-02-01", "day grouping failed");
    Require(years.size() == 2 && years.front().key == "2026", "year grouping failed");
    const auto sum = [](const std::vector<AggregatedUsage>& rows) {
        std::uint64_t total = 0;
        for (const auto& row : rows) {
            total = SaturatingAdd(total, row.Total());
        }
        return total;
    };
    Require(sum(days) == 105 && sum(weeks) == 105 && sum(months) == 105 && sum(years) == 105,
            "aggregation total invariant failed");
}

void TestHistoryColumnLayout() {
    const auto verify = [](int available_width, int dpi) {
        const auto layout = CalculateHistoryColumnLayout(available_width, dpi);
        const int assigned = std::accumulate(layout.widths.begin(), layout.widths.end(), 0);
        Require(assigned == available_width, "history columns do not fill the available width");
        for (const int width : layout.widths) {
            Require(width > 0, "history column collapsed completely");
        }
        Require(layout.widths[HistoryChartColumn] >= layout.widths[HistoryPeriodColumn] &&
                    layout.widths[HistoryChartColumn] >= layout.widths[HistoryAgentColumn],
                "history chart column is not prioritized");
    };

    verify(455, 96);
    verify(796, 168);
    verify(365, 96);
    verify(330, 168);
}

void TestAgentSelection() {
    const std::array<std::uint64_t, kSourceCount> values{10, 20, 30};
    Require(NormalizeAgentMask(0) == kDefaultAgentMask,
            "empty agent selection did not fall back to Codex");
    Require(SelectedAgentTotal(values, kDefaultAgentMask) == 10,
            "single-agent total failed");
    Require(SelectedAgentTotal(values, 0b011) == 30,
            "multi-agent total failed");
    Require(AgentSelectionText(0b011) == L"Codex + Claude Code",
            "multi-agent label failed");
    Require(AgentSelectionText(kAllAgentMask) == L"Codex + Claude Code + Antigravity",
            "all-agent label failed");
    Require(SelectedAgentCount(0) == 1 && SelectedAgentCount(0b011) == 2 &&
                SelectedAgentCount(kAllAgentMask) == 3,
            "selected-agent count failed");
    Require(AgentSelectionSummary(kDefaultAgentMask) == L"Codex",
            "single-agent summary failed");
    Require(AgentSelectionSummary(0b011) == L"已选 2 个 Agent",
            "multi-agent summary failed");
    Require(AgentSelectionSummary(kAllAgentMask) == L"全部 Agent",
            "all-agent summary failed");

    const std::array<std::uint64_t, kSourceCount> overflow{
        std::numeric_limits<std::uint64_t>::max(), 1, 0,
    };
    Require(SelectedAgentTotal(overflow, 0b011) == std::numeric_limits<std::uint64_t>::max(),
            "selected-agent total did not saturate");
}

void TestRefreshSlots() {
    const auto before_half_hour = ParseTimestampUtcMs("2026-07-23T12:17:00+08:00");
    const auto at_half_hour = ParseTimestampUtcMs("2026-07-23T12:30:00+08:00");
    Require(before_half_hour && at_half_hour, "refresh slot timestamp fixture failed");
    const auto first = CurrentAutoRefreshSlot(*before_half_hour);
    const auto second = CurrentAutoRefreshSlot(*at_half_hour);
    Require(first.local.minute == 0 && second.local.minute == 30,
            "half-hour refresh slot calculation failed");
    Require(NextAutoRefreshText(*before_half_hour) == L"12:30" &&
                NextAutoRefreshText(*at_half_hour) == L"13:00",
            "next refresh text failed");
}

void TestDatabase() {
    const auto root = std::filesystem::temp_directory_path() / L"TrafficMonitorTokenUsageTests";
    std::filesystem::create_directories(root);
    const auto database_path = root / L"usage-cache.db";
    std::error_code error;
    std::filesystem::remove(database_path, error);

    UsageRepository repository;
    repository.Open(database_path);
    repository.Begin();
    repository.UpsertEvent(UsageEvent{SourceKind::Codex,
                                      "event-1",
                                      *ParseTimestampUtcMs("2026-07-22T16:10:30Z"),
                                      "2026-07-23",
                                      TokenBreakdown{100, 20, 50, 0, 5, 120},
                                      "fixture.jsonl"});
    repository.UpsertEvent(UsageEvent{SourceKind::Claude,
                                      "event-2",
                                      *ParseTimestampUtcMs("2026-07-22T17:10:30Z"),
                                      "2026-07-23",
                                      TokenBreakdown{10, 5, 3, 2, 0, 20},
                                      "fixture.jsonl"});
    repository.RebuildDailyTotals();
    repository.Commit();

    const auto daily = repository.LoadDailyTotals();
    Require(daily.size() == 1, "daily row count failed");
    Require(daily[0].Total() == 140, "daily total failed");
    Require(repository.CountEvents(SourceKind::Codex) == 1, "event count failed");
    repository.SetState("last_completed_auto_slot", "20260723T0000+0480");
    Require(repository.GetState("last_completed_auto_slot") == "20260723T0000+0480",
            "plugin state failed");
}

void WriteText(const std::filesystem::path& path, const std::string& content, bool append = false) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary | (append ? std::ios::app : std::ios::trunc));
    stream << content;
}

std::uint64_t DailySourceTotal(UsageRepository& repository, const std::string& day,
                               SourceKind source) {
    for (const auto& value : repository.LoadDailyTotals()) {
        if (value.local_day == day) {
            return value.by_source[SourceIndex(source)];
        }
    }
    return 0;
}

void PutVarint(std::string& out, std::uint64_t value) {
    while (value >= 0x80) {
        out.push_back(static_cast<char>((value & 0x7F) | 0x80));
        value >>= 7;
    }
    out.push_back(static_cast<char>(value));
}

void PutVarintField(std::string& out, std::uint32_t field, std::uint64_t value) {
    PutVarint(out, static_cast<std::uint64_t>(field) << 3);
    PutVarint(out, value);
}

void PutBytesField(std::string& out, std::uint32_t field, const std::string& value) {
    PutVarint(out, (static_cast<std::uint64_t>(field) << 3) | 2);
    PutVarint(out, value.size());
    out += value;
}

// 按观察到的 Antigravity step 元数据布局编码:1=创建时间,9=用量(2 输入/3 输出/5 缓存读/7 消息 ID,9/10 为输出拆分)。
std::string AntigravityStepBlob(std::uint64_t seconds, const std::string& message_id,
                                std::uint64_t input, std::uint64_t output,
                                std::uint64_t cache_read) {
    std::string timestamp;
    PutVarintField(timestamp, 1, seconds);
    PutVarintField(timestamp, 2, 500'000'000);
    std::string usage;
    PutVarintField(usage, 1, 1437);
    PutVarintField(usage, 2, input);
    PutVarintField(usage, 3, output);
    if (cache_read > 0) {
        PutVarintField(usage, 5, cache_read);
    }
    PutBytesField(usage, 7, message_id);
    PutVarintField(usage, 9, output / 2);
    PutVarintField(usage, 10, output - output / 2);
    std::string blob;
    PutBytesField(blob, 1, timestamp);
    PutBytesField(blob, 9, usage);
    PutBytesField(blob, 12, "trajectory-id");
    return blob;
}

std::string HexLiteral(const std::string& bytes) {
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string text = "X'";
    for (const unsigned char value : bytes) {
        text.push_back(digits[value >> 4]);
        text.push_back(digits[value & 0x0F]);
    }
    text += "'";
    return text;
}

void ExecuteExternalSql(const std::filesystem::path& path, const std::string& sql) {
    sqlite3* database = nullptr;
    const auto utf8 = WideToUtf8(path.wstring());
    Require(sqlite3_open(utf8.c_str(), &database) == SQLITE_OK, "fixture database open failed");
    const int result = sqlite3_exec(database, sql.c_str(), nullptr, nullptr, nullptr);
    sqlite3_close(database);
    Require(result == SQLITE_OK, "fixture database statement failed");
}

std::string InsertStepSql(int index, const std::string& metadata) {
    return "INSERT INTO steps(idx,step_type,metadata) VALUES(" + std::to_string(index) + ",15," +
           HexLiteral(metadata) + ");";
}

void CreateAntigravityDatabase(const std::filesystem::path& path,
                               const std::vector<std::pair<int, std::string>>& steps) {
    std::string sql =
        "CREATE TABLE steps(idx integer,step_type integer NOT NULL DEFAULT 0,metadata blob,"
        "PRIMARY KEY(idx));";
    for (const auto& [index, metadata] : steps) {
        sql += InsertStepSql(index, metadata);
    }
    ExecuteExternalSql(path, sql);
}

void AppendAntigravityStep(const std::filesystem::path& path, int index,
                           const std::string& metadata) {
    ExecuteExternalSql(path, InsertStepSql(index, metadata));
}

void TestParsers() {
    const auto root = std::filesystem::temp_directory_path() / L"TrafficMonitorTokenUsageParserTests";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root);

    const auto codex_root = root / L"codex" / L"sessions";
    const auto codex_file = codex_root / L"session-a.jsonl";
    WriteText(codex_file,
              "{\"timestamp\":\"2026-07-22T16:00:00Z\",\"type\":\"event_msg\",\"payload\":{\"type\":\"token_count\",\"info\":{\"last_token_usage\":{\"input_tokens\":100,\"cached_input_tokens\":40,\"output_tokens\":20,\"reasoning_output_tokens\":5,\"total_tokens\":120},\"total_token_usage\":{\"input_tokens\":100,\"cached_input_tokens\":40,\"output_tokens\":20,\"reasoning_output_tokens\":5,\"total_tokens\":120}}}}\n"
              "{\"token_count\":bad json}\n");

    const auto claude_root = root / L"claude" / L"projects";
    const auto claude_file = claude_root / L"project-a" / L"session-a.jsonl";
    WriteText(claude_file,
              "{\"timestamp\":\"2026-07-22T17:00:00Z\",\"sessionId\":\"session-a\",\"requestId\":\"req-1\",\"message\":{\"id\":\"msg-1\",\"usage\":{\"input_tokens\":10,\"output_tokens\":5,\"cache_creation_input_tokens\":2,\"cache_read_input_tokens\":3,\"iterations\":[{\"type\":\"advisor_message\",\"model\":\"advisor\",\"input_tokens\":7,\"output_tokens\":1,\"cache_creation_input_tokens\":0,\"cache_read_input_tokens\":0}]}}}\n");

    // Antigravity:父会话库 + 子会话库(复制了同一条消息),验证跨库去重。
    const auto antigravity_root = root / L"antigravity";
    const auto conversations = antigravity_root / L"conversations";
    std::filesystem::create_directories(conversations);
    // 1784750400 = 2026-07-22T20:00:00Z。msg-a:输入 10 + 输出 10 + 缓存读 50 = 70;msg-b = 3。
    const auto parent_database = conversations / L"parent.db";
    CreateAntigravityDatabase(
        parent_database,
        {{0, AntigravityStepBlob(1784750400, "msg-a", 10, 10, 50)},
         {1, "\x0a\x02\x08\x01"},  // 没有用量的 step(例如工具调用)。
         {2, AntigravityStepBlob(1784750401, "msg-b", 1, 2, 0)},
         {3, "\xff"}});             // 损坏的 protobuf,只应计入解析错误。
    CreateAntigravityDatabase(conversations / L"child.db",
                              {{0, AntigravityStepBlob(1784750400, "msg-a", 10, 10, 50)}});

    UsageRepository repository;
    repository.Open(root / L"cache.db");
    repository.Begin();
    const auto codex_report = ParseCodexLogs(repository, {codex_root});
    const auto claude_report = ParseClaudeLogs(repository, {claude_root});
    const auto antigravity_report = ParseAntigravityLogs(repository, antigravity_root);
    repository.RebuildDailyTotals();
    repository.Commit();

    Require(codex_report.events_seen == 1 && codex_report.parse_errors == 1,
            "Codex parser fixture failed");
    Require(claude_report.events_seen == 2, "Claude advisor parser fixture failed");
    Require(antigravity_report.available && antigravity_report.files_scanned == 2 &&
                antigravity_report.events_seen == 3 && antigravity_report.parse_errors == 1 &&
                antigravity_report.error.empty(),
            "Antigravity database parser fixture failed");
    Require(repository.CountEvents(SourceKind::Codex) == 1, "Codex event persistence failed");
    Require(repository.CountEvents(SourceKind::Claude) == 2, "Claude event persistence failed");
    // 父子库中的同一条消息只计一次;输出的 9/10 拆分字段不得重复累加。
    Require(repository.CountEvents(SourceKind::Antigravity) == 2,
            "Antigravity cross-database dedupe failed");
    Require(DailySourceTotal(repository, "2026-07-23", SourceKind::Antigravity) == 73 ||
                DailySourceTotal(repository, "2026-07-22", SourceKind::Antigravity) == 73,
            "Antigravity token total failed");

    repository.Begin();
    ParseCodexLogs(repository, {codex_root});
    ParseClaudeLogs(repository, {claude_root});
    ParseAntigravityLogs(repository, antigravity_root);
    repository.RebuildDailyTotals();
    repository.Commit();
    Require(repository.CountEvents(SourceKind::Codex) == 1 &&
                repository.CountEvents(SourceKind::Claude) == 2 &&
                repository.CountEvents(SourceKind::Antigravity) == 2,
            "parser idempotency failed");

    // 增量:会话库追加新 step 后只多出一条事件。
    AppendAntigravityStep(parent_database, 4, AntigravityStepBlob(1784750402, "msg-c", 4, 4, 0));
    repository.Begin();
    ParseAntigravityLogs(repository, antigravity_root);
    repository.Commit();
    Require(repository.CountEvents(SourceKind::Antigravity) == 3,
            "Antigravity incremental parsing failed");

    WriteText(codex_file,
              "{\"timestamp\":\"2026-07-22T16:30:00Z\",\"type\":\"event_msg\",\"payload\":{\"type\":\"token_count\",\"info\":{\"last_token_usage\":{\"input_tokens\":30,\"output_tokens\":10,\"total_tokens\":40},\"total_token_usage\":{\"input_tokens\":130,\"output_tokens\":30,\"total_tokens\":160}}}}\n",
              true);
    repository.Begin();
    ParseCodexLogs(repository, {codex_root});
    repository.RebuildDailyTotals();
    repository.Commit();
    Require(repository.CountEvents(SourceKind::Codex) == 2, "Codex incremental append failed");

}

void TestCodexReplayAccounting() {
    const auto root = std::filesystem::temp_directory_path() / L"TrafficMonitorTokenUsageReplayTests";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    const auto codex_root = root / L"sessions";
    std::filesystem::create_directories(codex_root);

    const auto structural = codex_root / L"structural-fork.jsonl";
    const auto structural_start = *ParseTimestampUtcMs("2026-07-22T17:00:05Z") / 1000;
    WriteText(structural,
              "{\"timestamp\":\"2026-07-22T17:00:00Z\",\"type\":\"session_meta\",\"payload\":{\"id\":\"child\",\"forked_from_id\":\"parent\",\"source\":{\"subagent\":{\"thread_spawn\":{\"parent_thread_id\":\"parent\"}}}}}\n"
              "{\"timestamp\":\"2026-07-22T17:00:00Z\",\"type\":\"session_meta\",\"payload\":{\"id\":\"parent\",\"source\":\"vscode\"}}\n"
              "{\"timestamp\":\"2026-07-22T17:00:00Z\",\"type\":\"event_msg\",\"payload\":{\"type\":\"task_started\",\"started_at\":" +
                  std::to_string(structural_start - 3600) +
                  "}}\n"
              "{\"timestamp\":\"2026-07-22T17:00:01Z\",\"type\":\"event_msg\",\"payload\":{\"type\":\"token_count\",\"info\":{\"last_token_usage\":{\"input_tokens\":100,\"output_tokens\":20,\"total_tokens\":120},\"total_token_usage\":{\"input_tokens\":100,\"output_tokens\":20,\"total_tokens\":120}}}}\n"
              "{\"timestamp\":\"2026-07-22T17:00:03Z\",\"type\":\"event_msg\",\"payload\":{\"type\":\"token_count\",\"info\":{\"last_token_usage\":{\"input_tokens\":5,\"output_tokens\":1,\"total_tokens\":6},\"total_token_usage\":{\"input_tokens\":105,\"output_tokens\":21,\"total_tokens\":126}}}}\n"
              "{\"timestamp\":\"2026-07-22T17:00:05Z\",\"type\":\"event_msg\",\"payload\":{\"type\":\"task_started\",\"started_at\":" +
                  std::to_string(structural_start) +
                  "}}\n"
              "{\"timestamp\":\"2026-07-22T17:00:06Z\",\"type\":\"event_msg\",\"payload\":{\"type\":\"token_count\",\"info\":{\"last_token_usage\":{\"input_tokens\":7,\"output_tokens\":2,\"total_tokens\":9},\"total_token_usage\":{\"input_tokens\":112,\"output_tokens\":23,\"total_tokens\":135}}}}\n");

    const auto repeated = codex_root / L"repeated-total.jsonl";
    WriteText(repeated,
              "{\"timestamp\":\"2026-07-22T18:00:00Z\",\"type\":\"session_meta\",\"payload\":{\"id\":\"normal\",\"source\":\"vscode\"}}\n"
              "{\"timestamp\":\"2026-07-22T18:00:01Z\",\"type\":\"event_msg\",\"payload\":{\"type\":\"token_count\",\"info\":{\"last_token_usage\":{\"input_tokens\":80,\"output_tokens\":20,\"total_tokens\":100},\"total_token_usage\":{\"input_tokens\":80,\"output_tokens\":20,\"total_tokens\":100}}}}\n"
              "{\"timestamp\":\"2026-07-22T18:00:02Z\",\"type\":\"event_msg\",\"payload\":{\"type\":\"token_count\",\"info\":{\"last_token_usage\":{\"input_tokens\":80,\"output_tokens\":20,\"total_tokens\":100},\"total_token_usage\":{\"input_tokens\":80,\"output_tokens\":20,\"total_tokens\":100}}}}\n"
              "{\"timestamp\":\"2026-07-22T18:00:03Z\",\"type\":\"event_msg\",\"payload\":{\"type\":\"token_count\",\"info\":{\"last_token_usage\":{\"input_tokens\":4,\"output_tokens\":1,\"total_tokens\":5},\"total_token_usage\":{\"input_tokens\":84,\"output_tokens\":21,\"total_tokens\":105}}}}\n");

    const auto fresh = codex_root / L"fresh-fork.jsonl";
    const auto fresh_start = *ParseTimestampUtcMs("2026-07-22T18:30:00Z") / 1000;
    WriteText(fresh,
              "{\"timestamp\":\"2026-07-22T18:30:00Z\",\"type\":\"session_meta\",\"payload\":{\"id\":\"fresh\",\"forked_from_id\":\"parent\"}}\n"
              "{\"timestamp\":\"2026-07-22T18:30:00Z\",\"type\":\"event_msg\",\"payload\":{\"type\":\"task_started\",\"started_at\":" +
                  std::to_string(fresh_start - 6) +
                  "}}\n"
              "{\"timestamp\":\"2026-07-22T18:30:10Z\",\"type\":\"event_msg\",\"payload\":{\"type\":\"token_count\",\"info\":{\"last_token_usage\":{\"input_tokens\":25,\"output_tokens\":5,\"total_tokens\":30},\"total_token_usage\":{\"input_tokens\":25,\"output_tokens\":5,\"total_tokens\":30}}}}\n");

    const auto pending = codex_root / L"pending-fork.jsonl";
    const auto pending_start = *ParseTimestampUtcMs("2026-07-22T19:00:05Z") / 1000;
    WriteText(pending,
              "{\"timestamp\":\"2026-07-22T19:00:00Z\",\"type\":\"session_meta\",\"payload\":{\"id\":\"pending\",\"forked_from_id\":\"parent\"}}\n"
              "{\"timestamp\":\"2026-07-22T19:00:00Z\",\"type\":\"session_meta\",\"payload\":{\"id\":\"parent\"}}\n"
              "{\"timestamp\":\"2026-07-22T19:00:01Z\",\"type\":\"event_msg\",\"payload\":{\"type\":\"token_count\",\"info\":{\"last_token_usage\":{\"input_tokens\":100,\"output_tokens\":20,\"total_tokens\":120},\"total_token_usage\":{\"input_tokens\":100,\"output_tokens\":20,\"total_tokens\":120}}}}\n");

    UsageRepository repository;
    repository.Open(root / L"cache.db");
    repository.Begin();
    ParseCodexLogs(repository, {codex_root});
    repository.RebuildDailyTotals();
    repository.Commit();
    Require(repository.CountEvents(SourceKind::Codex) == 4,
            "Codex structural replay or repeated-total accounting failed");
    Require(DailySourceTotal(repository, "2026-07-23", SourceKind::Codex) == 144,
            "Codex corrected total failed");

    WriteText(pending,
              "{\"timestamp\":\"2026-07-22T19:00:05Z\",\"type\":\"event_msg\",\"payload\":{\"type\":\"task_started\",\"started_at\":" +
                  std::to_string(pending_start) +
                  "}}\n"
              "{\"timestamp\":\"2026-07-22T19:00:06Z\",\"type\":\"event_msg\",\"payload\":{\"type\":\"token_count\",\"info\":{\"last_token_usage\":{\"input_tokens\":5,\"output_tokens\":2,\"total_tokens\":7},\"total_token_usage\":{\"input_tokens\":105,\"output_tokens\":22,\"total_tokens\":127}}}}\n",
              true);
    repository.Begin();
    ParseCodexLogs(repository, {codex_root});
    repository.RebuildDailyTotals();
    repository.Commit();
    Require(repository.CountEvents(SourceKind::Codex) == 5,
            "Codex pending replay append failed");
    Require(DailySourceTotal(repository, "2026-07-23", SourceKind::Codex) == 151,
            "Codex pending replay delta failed");
}

} // namespace

int wmain() {
    try {
        TestFormatting();
        TestTimestamp();
        TestAggregation();
        TestHistoryColumnLayout();
        TestAgentSelection();
        TestRefreshSlots();
        TestDatabase();
        TestParsers();
        TestCodexReplayAccounting();
        std::wcout << L"TokenUsageCoreTests: PASS\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "TokenUsageCoreTests: FAIL: " << error.what() << '\n';
        return 1;
    }
}
