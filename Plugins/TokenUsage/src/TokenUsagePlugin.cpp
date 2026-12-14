#include "TokenUsagePlugin.h"

#include "Utils.h"

#include <algorithm>
#include <array>
#include <new>
#include <sstream>

namespace token_usage {
namespace {

constexpr std::int64_t kRetryDelayMs = 60'000;

const wchar_t* SourceDisplayName(SourceKind source) {
    switch (source) {
    case SourceKind::Codex:
        return L"Codex";
    case SourceKind::Claude:
        return L"Claude Code";
    case SourceKind::Antigravity:
        return L"Antigravity";
    }
    return L"未知";
}

bool HasRefreshError(const RefreshOutcome& outcome) {
    return std::any_of(outcome.reports.begin(), outcome.reports.end(),
                       [](const ParserReport& report) { return !report.error.empty(); });
}

} // namespace

struct TokenUsagePlugin::WorkerContext {
    TokenUsagePlugin* plugin{};
    HMODULE module{};
};

TokenUsageItem::TokenUsageItem(TokenUsagePlugin& plugin, bool today)
    : plugin_(plugin), today_(today) {}

const wchar_t* TokenUsageItem::GetItemName() const {
    return today_ ? L"今日 Token" : L"历史累计 Token";
}

const wchar_t* TokenUsageItem::GetItemId() const {
    return today_ ? L"TokenUsageToday" : L"TokenUsageHistory";
}

const wchar_t* TokenUsageItem::GetItemLableText() const {
    // 任务栏前两列会因示例值预留宽度形成约六个空格的可见列间距。
    return today_ ? L"      今日T: " : L"      累计T: ";
}

const wchar_t* TokenUsageItem::GetItemValueText() const {
    thread_local std::wstring value;
    value = plugin_.ItemValue(today_);
    return value.c_str();
}

const wchar_t* TokenUsageItem::GetItemValueSampleText() const {
    return L"88888.8B";
}

int TokenUsageItem::OnMouseEvent(MouseEventType type, int, int, void* window, int) {
    if (type == MT_DBCLICKED) {
        plugin_.ShowHistory(static_cast<HWND>(window));
        return 1;
    }
    return 0;
}

TokenUsagePlugin::TokenUsagePlugin(HINSTANCE module)
    : module_(module), today_item_(*this, true), history_item_(*this, false),
      history_window_(
          module,
          [this] { return Snapshot(); },
          [this] { RequestManualRefresh(); },
          [this](std::string_view key, int fallback) { return ReadPreference(key, fallback); },
          [this](std::string_view key, int value) { WritePreference(key, value); }) {}

IPluginItem* TokenUsagePlugin::GetItem(int index) {
    switch (index) {
    case 0:
        return &today_item_;
    case 1:
        return &history_item_;
    default:
        return nullptr;
    }
}

void TokenUsagePlugin::DataRequired() {
    EnsureInitialized();
    QueueRefresh(false);
}

const wchar_t* TokenUsagePlugin::GetInfo(PluginInfoIndex index) {
    switch (index) {
    case TMI_NAME:
        return L"大模型 Token 用量";
    case TMI_DESCRIPTION:
        return L"统计 Codex、Claude Code 和 Antigravity 的本地 Token 使用量";
    case TMI_AUTHOR:
        return L"Codex";
    case TMI_COPYRIGHT:
        return L"Copyright (C) 2026";
    case TMI_VERSION:
        return L"1.3.0";
    case TMI_URL:
        return L"";
    default:
        return L"";
    }
}

const wchar_t* TokenUsagePlugin::GetTooltipInfo() {
    thread_local std::wstring tooltip;
    tooltip = BuildTooltip();
    return tooltip.c_str();
}

int TokenUsagePlugin::GetCommandCount() {
    return 3;
}

const wchar_t* TokenUsagePlugin::GetCommandName(int command_index) {
    switch (command_index) {
    case 0:
        return L"历史 Token 统计";
    case 1:
        return L"立即刷新";
    case 2:
        return L"数据源状态";
    default:
        return L"";
    }
}

void TokenUsagePlugin::OnPluginCommand(int command_index, void* window, void*) {
    switch (command_index) {
    case 0:
        ShowHistory(static_cast<HWND>(window));
        break;
    case 1:
        RequestManualRefresh();
        break;
    case 2: {
        const auto status = BuildSourceStatus();
        MessageBoxW(static_cast<HWND>(window), status.c_str(), L"大模型 Token 用量",
                    MB_OK | MB_ICONINFORMATION);
        break;
    }
    default:
        break;
    }
}

std::wstring TokenUsagePlugin::ItemValue(bool today) const {
    const auto snapshot = Snapshot();
    if (!snapshot || (!snapshot->has_data && snapshot->last_refresh_utc_ms == 0)) {
        return L"--";
    }
    return FormatTokenCompact(today ? snapshot->today_total : snapshot->history_total);
}

void TokenUsagePlugin::ShowHistory(HWND owner) {
    EnsureInitialized();
    history_window_.Show(owner);
}

void TokenUsagePlugin::RequestManualRefresh() {
    EnsureInitialized();
    QueueRefresh(true);
}

DWORD WINAPI TokenUsagePlugin::WorkerProc(void* parameter) {
    auto* context = static_cast<WorkerContext*>(parameter);
    auto* plugin = context->plugin;
    const auto module = context->module;
    delete context;
    plugin->WorkerMain();
    FreeLibraryAndExitThread(module, 0);
}

void TokenUsagePlugin::EnsureInitialized() {
    std::call_once(initialize_once_, [this] {
        auto snapshot = std::make_shared<UsageSnapshot>();
        try {
            *snapshot = service_.LoadCachedSnapshot();
        } catch (...) {
            snapshot->next_auto_refresh = NextAutoRefreshText(UtcNowMs());
        }
        std::string last_slot;
        try {
            last_slot = service_.LoadState("last_completed_auto_slot").value_or("");
        } catch (...) {
        }
        std::lock_guard lock(mutex_);
        snapshot_ = std::move(snapshot);
        last_completed_auto_slot_ = std::move(last_slot);
    });
}

void TokenUsagePlugin::QueueRefresh(bool manual) {
    const auto now = UtcNowMs();
    const auto slot = CurrentAutoRefreshSlot(now).key;
    bool launch = false;
    {
        std::lock_guard lock(mutex_);
        if (manual) {
            pending_manual_ = true;
        }
        const bool retry_allowed = manual || now >= next_retry_utc_ms_;
        if (retry_allowed && slot != last_completed_auto_slot_ && slot != active_auto_slot_ &&
            slot != pending_auto_slot_) {
            pending_auto_slot_ = slot;
        }
        if (!refreshing_ && (pending_manual_ || !pending_auto_slot_.empty())) {
            refreshing_ = true;
            SetRefreshingLocked(true);
            launch = true;
        }
    }
    if (!launch) {
        return;
    }
    history_window_.NotifyDataChanged();
    if (!LaunchWorker()) {
        {
            std::lock_guard lock(mutex_);
            refreshing_ = false;
            pending_manual_ = false;
            pending_auto_slot_.clear();
            next_retry_utc_ms_ = now + kRetryDelayMs;
            SetRefreshingLocked(false);
        }
        history_window_.NotifyDataChanged();
    }
}

bool TokenUsagePlugin::LaunchWorker() {
    HMODULE module_reference = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCWSTR>(module_), &module_reference)) {
        return false;
    }
    auto* context = new (std::nothrow) WorkerContext{this, module_reference};
    if (context == nullptr) {
        FreeLibrary(module_reference);
        return false;
    }
    const auto thread = CreateThread(nullptr, 0, WorkerProc, context, 0, nullptr);
    if (thread == nullptr) {
        delete context;
        FreeLibrary(module_reference);
        return false;
    }
    CloseHandle(thread);
    return true;
}

void TokenUsagePlugin::WorkerMain() {
    for (;;) {
        std::string automatic_slot;
        bool manual = false;
        {
            std::lock_guard lock(mutex_);
            automatic_slot.swap(pending_auto_slot_);
            active_auto_slot_ = automatic_slot;
            manual = pending_manual_;
            pending_manual_ = false;
        }
        if (!manual && automatic_slot.empty()) {
            break;
        }

        try {
            const auto outcome = service_.Refresh(DiscoverParserPaths(), automatic_slot);
            const bool failed = HasRefreshError(outcome);
            {
                std::lock_guard lock(mutex_);
                auto next = std::make_shared<UsageSnapshot>(outcome.snapshot);
                next->refreshing = true;
                snapshot_ = std::move(next);
                if (outcome.automatic_slot_completed) {
                    last_completed_auto_slot_ = automatic_slot;
                }
                next_retry_utc_ms_ = failed ? UtcNowMs() + kRetryDelayMs : 0;
                active_auto_slot_.clear();
            }
        } catch (const std::exception& error) {
            std::lock_guard lock(mutex_);
            auto next = snapshot_ ? std::make_shared<UsageSnapshot>(*snapshot_)
                                  : std::make_shared<UsageSnapshot>();
            next->refreshing = true;
            next->sources[SourceIndex(SourceKind::Codex)].error = Utf8ToWide(error.what());
            snapshot_ = std::move(next);
            next_retry_utc_ms_ = UtcNowMs() + kRetryDelayMs;
            active_auto_slot_.clear();
        } catch (...) {
            std::lock_guard lock(mutex_);
            next_retry_utc_ms_ = UtcNowMs() + kRetryDelayMs;
            active_auto_slot_.clear();
        }
        history_window_.NotifyDataChanged();

        std::lock_guard lock(mutex_);
        if (pending_manual_ || !pending_auto_slot_.empty()) {
            continue;
        }
        refreshing_ = false;
        SetRefreshingLocked(false);
        break;
    }
    history_window_.NotifyDataChanged();
}

std::shared_ptr<const UsageSnapshot> TokenUsagePlugin::Snapshot() const {
    std::lock_guard lock(mutex_);
    return snapshot_;
}

std::wstring TokenUsagePlugin::BuildTooltip() const {
    const auto snapshot = Snapshot();
    if (!snapshot) {
        return L"大模型 Token 用量\n正在初始化";
    }
    std::wostringstream text;
    text << L"大模型 Token 用量\n"
         << L"今日 " << FormatTokenExact(snapshot->today_total) << L"  ·  历史累计 "
         << FormatTokenExact(snapshot->history_total) << L"\n";
    if (snapshot->refreshing) {
        text << L"正在刷新  ·  ";
    } else {
        text << L"更新于 " << FormatLocalTime(snapshot->last_refresh_utc_ms) << L"  ·  ";
    }
    text << L"下次 " << NextAutoRefreshText(UtcNowMs());
    return text.str();
}

std::wstring TokenUsagePlugin::BuildSourceStatus() const {
    const auto snapshot = Snapshot();
    if (!snapshot) {
        return L"正在初始化";
    }
    std::wostringstream text;
    for (std::size_t index = 0; index < kSourceCount; ++index) {
        const auto& status = snapshot->sources[index];
        text << SourceDisplayName(status.source) << L"\r\n"
             << L"  历史 Token: " << FormatTokenExact(snapshot->history_by_source[index]) << L"\r\n"
             << L"  事件数: " << FormatTokenExact(status.event_count) << L"\r\n"
             << L"  最近成功: " << FormatLocalTime(status.last_success_utc_ms) << L"\r\n"
             << L"  路径: " << (status.path.empty() ? L"--" : status.path.wstring()) << L"\r\n";
        if (!status.error.empty()) {
            text << L"  错误: " << status.error << L"\r\n";
        }
        text << L"\r\n";
    }
    text << L"索引: " << service_.DatabasePath().wstring();
    return text.str();
}

int TokenUsagePlugin::ReadPreference(std::string_view key, int fallback) const {
    try {
        const auto value = service_.LoadState(std::string(key));
        return value ? std::stoi(*value) : fallback;
    } catch (...) {
        return fallback;
    }
}

void TokenUsagePlugin::WritePreference(std::string_view key, int value) const {
    service_.SaveState(std::string(key), std::to_string(value));
}

void TokenUsagePlugin::SetRefreshingLocked(bool refreshing) {
    auto next = snapshot_ ? std::make_shared<UsageSnapshot>(*snapshot_)
                          : std::make_shared<UsageSnapshot>();
    next->refreshing = refreshing;
    next->next_auto_refresh = NextAutoRefreshText(UtcNowMs());
    snapshot_ = std::move(next);
}

} // namespace token_usage
