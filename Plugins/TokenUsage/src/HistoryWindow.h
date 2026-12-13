#pragma once

#include "Aggregation.h"

#include <windows.h>
#include <commctrl.h>

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace token_usage {

class HistoryWindow {
public:
    using SnapshotProvider = std::function<std::shared_ptr<const UsageSnapshot>()>;
    using RefreshAction = std::function<void()>;
    using PreferenceReader = std::function<int(std::string_view, int)>;
    using PreferenceWriter = std::function<void(std::string_view, int)>;

    HistoryWindow(HINSTANCE module, SnapshotProvider snapshot_provider,
                  RefreshAction refresh_action, PreferenceReader preference_reader,
                  PreferenceWriter preference_writer);
    ~HistoryWindow();

    void Show(HWND owner);
    void NotifyDataChanged();

private:
    static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    LRESULT HandleMessage(UINT message, WPARAM wparam, LPARAM lparam);

    void CreateControls();
    void LayoutControls();
    void LayoutListColumns();
    void ApplyFont(HWND control) const;
    void RefreshView();
    void RefreshList();
    void RefreshCalendarTitle();
    void ShowAgentMenu();
    void ToggleAgent(std::size_t source_index);
    void UpdateAgentControls();
    void SetView(int tab_index);
    void ChangeMonth(int delta);
    void DrawSummary(HDC dc);
    void DrawCalendar(HDC dc);
    void DrawOwnerControl(const DRAWITEMSTRUCT* draw_item);
    void DrawAgentButton(const DRAWITEMSTRUCT* draw_item);
    void DrawAggregationButton(const DRAWITEMSTRUCT* draw_item, int index);
    LRESULT DrawListItem(NMLVCUSTOMDRAW* custom_draw);
    void SavePreference(std::string_view key, int value) const;
    int Scale(int value) const;

    HINSTANCE module_{};
    std::atomic<HWND> window_{};
    HWND owner_{};
    HWND tab_{};
    HWND aggregation_label_{};
    std::array<HWND, 4> aggregation_buttons_{};
    HWND agent_label_{};
    HWND agent_button_{};
    HWND scale_label_{};
    HWND scale_combo_{};
    HWND list_{};
    HWND previous_month_{};
    HWND month_title_{};
    HWND next_month_{};
    HWND refresh_button_{};
    HWND close_button_{};
    HWND status_{};
    HFONT font_{};
    HFONT value_font_{};
    HFONT calendar_font_{};
    RECT summary_rect_{};
    RECT calendar_rect_{};
    int dpi_{96};
    int tab_index_{};
    int aggregation_index_{};
    int agent_mask_{1};
    int scale_index_{};
    int calendar_year_{};
    int calendar_month_{};
    std::shared_ptr<const UsageSnapshot> snapshot_;
    std::vector<AggregatedUsage> rows_;
    SnapshotProvider snapshot_provider_;
    RefreshAction refresh_action_;
    PreferenceReader preference_reader_;
    PreferenceWriter preference_writer_;
};

} // namespace token_usage
