#pragma once

#include "HistoryWindow.h"
#include "PluginInterface.h"
#include "RefreshService.h"

#include <windows.h>

#include <memory>
#include <mutex>
#include <string>

namespace token_usage {

class TokenUsagePlugin;

class TokenUsageItem final : public IPluginItem {
public:
    TokenUsageItem(TokenUsagePlugin& plugin, bool today);

    const wchar_t* GetItemName() const override;
    const wchar_t* GetItemId() const override;
    const wchar_t* GetItemLableText() const override;
    const wchar_t* GetItemValueText() const override;
    const wchar_t* GetItemValueSampleText() const override;
    int OnMouseEvent(MouseEventType type, int x, int y, void* window, int flag) override;

private:
    TokenUsagePlugin& plugin_;
    bool today_{};
};

class TokenUsagePlugin final : public ITMPlugin {
public:
    explicit TokenUsagePlugin(HINSTANCE module);

    IPluginItem* GetItem(int index) override;
    void DataRequired() override;
    const wchar_t* GetInfo(PluginInfoIndex index) override;
    const wchar_t* GetTooltipInfo() override;
    int GetCommandCount() override;
    const wchar_t* GetCommandName(int command_index) override;
    void OnPluginCommand(int command_index, void* window, void* parameter) override;

    std::wstring ItemValue(bool today) const;
    void ShowHistory(HWND owner);
    void RequestManualRefresh();

private:
    struct WorkerContext;

    static DWORD WINAPI WorkerProc(void* parameter);
    void EnsureInitialized();
    void QueueRefresh(bool manual);
    bool LaunchWorker();
    void WorkerMain();
    std::shared_ptr<const UsageSnapshot> Snapshot() const;
    std::wstring BuildTooltip() const;
    std::wstring BuildSourceStatus() const;
    int ReadPreference(std::string_view key, int fallback) const;
    void WritePreference(std::string_view key, int value) const;
    void SetRefreshingLocked(bool refreshing);

    HINSTANCE module_{};
    RefreshService service_;
    TokenUsageItem today_item_;
    TokenUsageItem history_item_;
    HistoryWindow history_window_;
    mutable std::mutex mutex_;
    std::once_flag initialize_once_;
    std::shared_ptr<const UsageSnapshot> snapshot_;
    std::string last_completed_auto_slot_;
    std::string pending_auto_slot_;
    std::string active_auto_slot_;
    std::int64_t next_retry_utc_ms_{};
    bool pending_manual_{};
    bool refreshing_{};
};

} // namespace token_usage
