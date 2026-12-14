#pragma once

#include "Aggregation.h"
#include "HistoryLayout.h"

#include <windows.h>
#include <commctrl.h>

#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace token_usage {

// 窗口配色。浅色/深色各一套,随系统"应用模式"切换。
struct HistoryPalette {
    COLORREF background{};
    COLORREF surface{};      // 卡片、表头
    COLORREF surface_strong{};
    COLORREF border{};
    COLORREF text{};
    COLORREF muted{};
    COLORREF accent{};
    COLORREF accent_soft{};  // 今日行、选中行
    COLORREF segment_track{};
    COLORREF segment_active{};
    COLORREF hover{};
    COLORREF empty_cell{};
    COLORREF rise{};
    COLORREF fall{};
    COLORREF heat_text_mid{};
    COLORREF heat_text_high{};
    COLORREF caption{};
    std::array<COLORREF, kSourceCount> source{};
};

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
    struct CalendarGeometry {
        int first_column{};
        int day_count{};
        int rows{};
        int header_height{};
        int cell_width{};
        int cell_height{};
        RECT grid{};
    };

    static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK ListSubclassProc(HWND window, UINT message, WPARAM wparam,
                                             LPARAM lparam, UINT_PTR id, DWORD_PTR data);
    LRESULT HandleMessage(UINT message, WPARAM wparam, LPARAM lparam);
    LRESULT HandleListMessage(HWND window, UINT message, WPARAM wparam, LPARAM lparam);

    void CreateFonts();
    void DestroyFonts();
    void CreateControls();
    void ApplyTheme();
    void LayoutControls();
    void LayoutListColumns();
    void UpdateVisibility();
    void RebuildRowImageList();
    void RefreshView();
    void RefreshList();
    void RebuildDailyMap();
    void ToggleAgent(std::size_t source_index);
    void SetView(int tab_index);
    void ChangeMonth(int delta);
    void GoToCurrentMonth();
    void UpdateRefreshAnimation();
    void ShakeChip(std::size_t source_index);

    void Paint(HDC dc, const RECT& client);
    void DrawToolbarTracks(HDC dc);
    void DrawKpiCards(HDC dc);
    void DrawKpiCard(HDC dc, const RECT& rect, const wchar_t* label, const std::wstring& value,
                     const std::wstring& delta, COLORREF delta_color);
    void DrawPanelFrame(HDC dc);
    void DrawListHeader(HDC dc);
    void DrawCalendar(HDC dc);
    void DrawFooter(HDC dc);
    void DrawOwnerControl(const DRAWITEMSTRUCT* item);
    LRESULT DrawListRow(NMLVCUSTOMDRAW* custom_draw);

    CalendarGeometry MakeCalendarGeometry() const;
    RECT CalendarCellRect(const CalendarGeometry& geometry, int position) const;
    std::string CalendarHitTest(POINT point) const;
    std::wstring DetailText(const std::wstring& title,
                            const std::array<std::uint64_t, kSourceCount>& values) const;
    void UpdateHover(POINT client_point);
    void SetHotRow(int row, POINT screen_point);
    void ShowTip(const std::wstring& text, POINT screen_point);
    void HideTip();
    void SavePreference(std::string_view key, int value) const;
    int Scale(int value) const;
    float Scale(float value) const;
    double DisplayRatioFor(std::uint64_t value, std::uint64_t maximum, std::uint64_t p95) const;

    HINSTANCE module_{};
    std::atomic<HWND> window_{};
    HWND owner_{};
    std::array<HWND, 2> view_buttons_{};
    std::array<HWND, 4> aggregation_buttons_{};
    std::array<HWND, kSourceCount> chip_buttons_{};
    HWND previous_month_{};
    HWND next_month_{};
    HWND refresh_button_{};
    HWND scale_button_{};
    HWND home_button_{};
    HWND list_{};
    HWND tip_{};
    HWND button_tips_{};

    HFONT font_{};
    HFONT font_semibold_{};
    HFONT font_small_{};
    HFONT font_tiny_{};
    HFONT font_kpi_{};
    ULONG_PTR gdiplus_token_{};

    HistoryPalette palette_{};
    bool dark_{};
    HistoryColumnLayout columns_{};

    RECT view_track_{};
    RECT aggregation_track_{};
    RECT month_title_rect_{};
    std::array<RECT, 3> kpi_rects_{};
    RECT panel_rect_{};
    RECT list_header_rect_{};
    RECT calendar_rect_{};
    RECT footer_rect_{};
    std::array<RECT, kSourceCount> chip_rects_{};
    std::string today_key_;

    int dpi_{96};
    int tab_index_{};
    int aggregation_index_{};
    int agent_mask_{1};
    int scale_index_{};
    int calendar_year_{};
    int calendar_month_{};
    std::string selected_day_;
    std::string hot_day_;
    int hot_row_{-1};
    bool tip_visible_{};
    bool tracking_mouse_{};
    float refresh_angle_{};
    std::array<int, kSourceCount> chip_shake_{};

    std::shared_ptr<const UsageSnapshot> snapshot_;
    std::vector<AggregatedUsage> rows_;
    std::vector<std::uint64_t> row_values_;
    std::uint64_t row_maximum_{};
    std::uint64_t row_p95_{};
    std::map<std::string, std::array<std::uint64_t, kSourceCount>> daily_map_;

    SnapshotProvider snapshot_provider_;
    RefreshAction refresh_action_;
    PreferenceReader preference_reader_;
    PreferenceWriter preference_writer_;
};

} // namespace token_usage
