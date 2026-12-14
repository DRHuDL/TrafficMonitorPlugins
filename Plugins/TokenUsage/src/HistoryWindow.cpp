#include "HistoryWindow.h"

#include "AgentSelection.h"
#include "HistoryLayout.h"
#include "Resource.h"
#include "Utils.h"

#include <dwmapi.h>
#include <uxtheme.h>
#include <windowsx.h>

#include <algorithm>
// gdiplus.h 依赖 min/max,而工程定义了 NOMINMAX。
namespace Gdiplus {
using std::max;
using std::min;
} // namespace Gdiplus
#include <unknwn.h>
#include <objidl.h>
#include <gdiplus.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <cwchar>

namespace token_usage {
namespace {

constexpr wchar_t kWindowClass[] = L"TrafficMonitorTokenUsageHistoryWindow";
constexpr UINT kDataChangedMessage = WM_APP + 42;
constexpr UINT kGetAgentMaskMessage = WM_APP + 43;  // 供 UI 测试读取当前 Agent 选择
constexpr UINT kGetViewMessage = WM_APP + 44;       // 供 UI 测试读取当前视图
constexpr UINT kListResizedMessage = WM_APP + 45;
constexpr UINT kSetThemeMessage = WM_APP + 46;      // 供 UI 测试强制切换主题(wparam: 0 浅色 / 1 深色)
constexpr UINT_PTR kRefreshTimer = 1;
constexpr UINT_PTR kShakeTimer = 2;

constexpr int kBaseWindowWidth = 520;
constexpr int kBaseWindowHeight = 424;
constexpr int kMinimumWindowWidth = 510;
constexpr int kMinimumWindowHeight = 340;

constexpr DWORD kImmersiveDarkModeAttribute = 20;
constexpr DWORD kCaptionColorAttribute = 35;
constexpr DWORD kCaptionTextColorAttribute = 36;

constexpr std::array<const wchar_t*, kSourceCount> kChipNames{L"Codex", L"Claude", L"Antigravity"};
constexpr std::array<const wchar_t*, kSourceCount> kSourceFullNames{
    L"Codex", L"Claude Code", L"Antigravity",
};
constexpr std::array<const wchar_t*, 4> kAggregationNames{L"日", L"周", L"月", L"年"};
constexpr std::array<const wchar_t*, 3> kScaleNames{L"自适应", L"对数", L"线性"};
constexpr std::array<const wchar_t*, 7> kWeekdayNames{L"周一", L"周二", L"周三", L"周四",
                                                      L"周五", L"周六", L"周日"};

enum ControlId : int {
    IdScale = 103,
    IdList = 104,
    IdPreviousMonth = 105,
    IdNextMonth = 106,
    IdRefresh = 107,
    IdHome = 108,
    IdAggregationDay = 110,
    IdAggregationWeek,
    IdAggregationMonth,
    IdAggregationYear,
    IdViewList = 120,
    IdViewCalendar = 121,
    IdAgentCodex = 200,
    IdAgentClaude,
    IdAgentAntigravity,
};

// ---------- 配色 ----------

HistoryPalette MakePalette(bool dark) {
    HistoryPalette p;
    if (!dark) {
        p.background = RGB(255, 255, 255);
        p.surface = RGB(245, 247, 248);
        p.surface_strong = RGB(232, 236, 238);
        p.border = RGB(221, 227, 231);
        p.text = RGB(27, 36, 41);
        p.muted = RGB(104, 118, 127);
        p.accent = RGB(28, 134, 167);
        p.accent_soft = RGB(227, 242, 247);
        p.segment_track = RGB(238, 241, 243);
        p.segment_active = RGB(255, 255, 255);
        p.hover = RGB(240, 244, 246);
        p.empty_cell = RGB(247, 249, 250);
        p.rise = RGB(217, 83, 79);
        p.fall = RGB(58, 157, 93);
        p.heat_text_mid = RGB(15, 47, 58);
        p.heat_text_high = RGB(255, 255, 255);
        p.caption = RGB(243, 245, 246);
        p.source = {RGB(28, 134, 167), RGB(215, 147, 46), RGB(75, 155, 109)};
    } else {
        p.background = RGB(29, 33, 37);
        p.surface = RGB(38, 43, 48);
        p.surface_strong = RGB(50, 57, 64);
        p.border = RGB(54, 62, 69);
        p.text = RGB(230, 235, 238);
        p.muted = RGB(142, 154, 163);
        p.accent = RGB(63, 176, 212);
        p.accent_soft = RGB(33, 64, 76);
        p.segment_track = RGB(42, 48, 54);
        p.segment_active = RGB(59, 68, 76);
        p.hover = RGB(42, 48, 54);
        p.empty_cell = RGB(26, 29, 32);
        p.rise = RGB(240, 116, 111);
        p.fall = RGB(95, 194, 131);
        p.heat_text_mid = RGB(255, 255, 255);
        p.heat_text_high = RGB(8, 23, 29);
        p.caption = RGB(21, 24, 27);
        p.source = {RGB(63, 176, 212), RGB(232, 170, 76), RGB(95, 191, 138)};
    }
    return p;
}

bool SystemUsesDarkApps() {
    DWORD value = 1;
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value,
                     &size) == ERROR_SUCCESS) {
        return value == 0;
    }
    return false;
}

// ---------- 绘制工具 ----------

COLORREF Blend(COLORREF background, COLORREF foreground, double amount) {
    amount = std::clamp(amount, 0.0, 1.0);
    const auto channel = [amount](BYTE from, BYTE to) {
        return static_cast<BYTE>(std::lround(from + (to - from) * amount));
    };
    return RGB(channel(GetRValue(background), GetRValue(foreground)),
               channel(GetGValue(background), GetGValue(foreground)),
               channel(GetBValue(background), GetBValue(foreground)));
}

void FillSolid(HDC dc, const RECT& rect, COLORREF color) {
    const auto brush = CreateSolidBrush(color);
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
}

void DrawBorder(HDC dc, const RECT& rect, COLORREF color) {
    const auto brush = CreateSolidBrush(color);
    FrameRect(dc, &rect, brush);
    DeleteObject(brush);
}

Gdiplus::Color ToColor(COLORREF color, BYTE alpha = 255) {
    return Gdiplus::Color(alpha, GetRValue(color), GetGValue(color), GetBValue(color));
}

void BuildRoundPath(Gdiplus::GraphicsPath& path, float x, float y, float width, float height,
                    float radius) {
    const float diameter = std::min({radius * 2.0f, width, height});
    if (diameter <= 0.5f) {
        path.AddRectangle(Gdiplus::RectF(x, y, width, height));
        return;
    }
    path.AddArc(x, y, diameter, diameter, 180, 90);
    path.AddArc(x + width - diameter, y, diameter, diameter, 270, 90);
    path.AddArc(x + width - diameter, y + height - diameter, diameter, diameter, 0, 90);
    path.AddArc(x, y + height - diameter, diameter, diameter, 90, 90);
    path.CloseFigure();
}

void FillRound(HDC dc, const RECT& rect, int radius, COLORREF color) {
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::GraphicsPath path;
    BuildRoundPath(path, static_cast<float>(rect.left), static_cast<float>(rect.top),
                   static_cast<float>(rect.right - rect.left),
                   static_cast<float>(rect.bottom - rect.top), static_cast<float>(radius));
    Gdiplus::SolidBrush brush(ToColor(color));
    graphics.FillPath(&brush, &path);
}

void StrokeRound(HDC dc, const RECT& rect, int radius, COLORREF color, float width = 1.0f) {
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::GraphicsPath path;
    const float half = width / 2.0f;
    BuildRoundPath(path, rect.left + half, rect.top + half,
                   static_cast<float>(rect.right - rect.left) - width,
                   static_cast<float>(rect.bottom - rect.top) - width,
                   std::max(0.0f, static_cast<float>(radius) - half));
    Gdiplus::Pen pen(ToColor(color), width);
    graphics.DrawPath(&pen, &path);
}

void FillCircle(HDC dc, float cx, float cy, float radius, COLORREF color) {
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::SolidBrush brush(ToColor(color));
    graphics.FillEllipse(&brush, cx - radius, cy - radius, radius * 2, radius * 2);
}

void StrokeCircle(HDC dc, float cx, float cy, float radius, COLORREF color, float width) {
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::Pen pen(ToColor(color), width);
    const float inset = width / 2.0f;
    graphics.DrawEllipse(&pen, cx - radius + inset, cy - radius + inset,
                         (radius - inset) * 2, (radius - inset) * 2);
}

void DrawChevron(HDC dc, const RECT& rect, bool left, COLORREF color, float scale) {
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::Pen pen(ToColor(color), 1.6f * scale);
    pen.SetLineCap(Gdiplus::LineCapRound, Gdiplus::LineCapRound, Gdiplus::DashCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    const float cx = (rect.left + rect.right) / 2.0f;
    const float cy = (rect.top + rect.bottom) / 2.0f;
    const float dx = 2.2f * scale;
    const float dy = 4.0f * scale;
    const float direction = left ? 1.0f : -1.0f;
    const Gdiplus::PointF points[3] = {
        {cx + dx * direction, cy - dy},
        {cx - dx * direction, cy},
        {cx + dx * direction, cy + dy},
    };
    graphics.DrawLines(&pen, points, 3);
}

void DrawRefreshIcon(HDC dc, const RECT& rect, COLORREF color, float scale, float angle) {
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    const float cx = (rect.left + rect.right) / 2.0f;
    const float cy = (rect.top + rect.bottom) / 2.0f;
    const float radius = 5.6f * scale;
    graphics.TranslateTransform(cx, cy);
    graphics.RotateTransform(angle);
    Gdiplus::Pen pen(ToColor(color), 1.6f * scale);
    pen.SetLineCap(Gdiplus::LineCapRound, Gdiplus::LineCapRound, Gdiplus::DashCapRound);
    graphics.DrawArc(&pen, -radius, -radius, radius * 2, radius * 2, 40.0f, 280.0f);
    constexpr float kPi = 3.14159265f;
    const float end = 320.0f * kPi / 180.0f;
    const Gdiplus::PointF tip_base(radius * std::cos(end), radius * std::sin(end));
    const Gdiplus::PointF tangent(-std::sin(end), std::cos(end));
    const Gdiplus::PointF normal(std::cos(end), std::sin(end));
    const float size = 3.3f * scale;
    const Gdiplus::PointF points[3] = {
        {tip_base.X + tangent.X * size * 1.5f, tip_base.Y + tangent.Y * size * 1.5f},
        {tip_base.X + normal.X * size, tip_base.Y + normal.Y * size},
        {tip_base.X - normal.X * size, tip_base.Y - normal.Y * size},
    };
    Gdiplus::SolidBrush brush(ToColor(color));
    graphics.FillPolygon(&brush, points, 3);
}

void DrawLabel(HDC dc, HFONT font, COLORREF color, RECT rect, UINT flags,
               const std::wstring& text) {
    const auto old_font = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text.c_str(), -1, &rect, flags | DT_NOPREFIX | DT_SINGLELINE);
    SelectObject(dc, old_font);
}

int TextWidth(HDC dc, HFONT font, const std::wstring& text) {
    const auto old_font = SelectObject(dc, font);
    SIZE extent{};
    GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &extent);
    SelectObject(dc, old_font);
    return extent.cx;
}

// 双缓冲:先画到内存位图,析构时一次性拷回,避免闪烁。区域必须从 (0,0) 起(客户区/按钮)。
class BufferedPaint {
public:
    BufferedPaint(HDC target, const RECT& area) : target_(target), area_(area) {
        width_ = std::max<LONG>(1, area.right - area.left);
        height_ = std::max<LONG>(1, area.bottom - area.top);
        dc_ = CreateCompatibleDC(target);
        bitmap_ = CreateCompatibleBitmap(target, width_, height_);
        old_bitmap_ = SelectObject(dc_, bitmap_);
    }
    ~BufferedPaint() {
        BitBlt(target_, area_.left, area_.top, width_, height_, dc_, area_.left, area_.top,
               SRCCOPY);
        SelectObject(dc_, old_bitmap_);
        DeleteObject(bitmap_);
        DeleteDC(dc_);
    }
    BufferedPaint(const BufferedPaint&) = delete;
    BufferedPaint& operator=(const BufferedPaint&) = delete;
    HDC dc() const {
        return dc_;
    }

private:
    HDC target_{};
    RECT area_{};
    LONG width_{};
    LONG height_{};
    HDC dc_{};
    HBITMAP bitmap_{};
    HGDIOBJ old_bitmap_{};
};

std::wstring WindowText(HWND control) {
    const int length = GetWindowTextLengthW(control);
    std::wstring text(static_cast<std::size_t>(std::max(length, 0)) + 1, L'\0');
    GetWindowTextW(control, text.data(), static_cast<int>(text.size()));
    text.resize(static_cast<std::size_t>(std::max(length, 0)));
    return text;
}

// ---------- 日期工具 ----------

int DaysInMonth(int year, int month) {
    static constexpr std::array<int, 12> days{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month == 2 && (year % 400 == 0 || (year % 4 == 0 && year % 100 != 0))) {
        return 29;
    }
    return days[static_cast<std::size_t>(month - 1)];
}

int MondayBasedWeekday(int year, int month, int day) {
    static constexpr std::array<int, 12> offsets{0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (month < 3) {
        --year;
    }
    const int sunday_based =
        (year + year / 4 - year / 100 + year / 400 + offsets[static_cast<std::size_t>(month - 1)] + day) % 7;
    return (sunday_based + 6) % 7;
}

std::string DayKey(int year, int month, int day) {
    char buffer[16]{};
    sprintf_s(buffer, "%04d-%02d-%02d", year, month, day);
    return buffer;
}

bool ParseDayKey(const std::string& key, int& year, int& month, int& day) {
    return key.size() == 10 && sscanf_s(key.c_str(), "%d-%d-%d", &year, &month, &day) == 3;
}

std::string PreviousDayKey(const std::string& key) {
    int year = 0;
    int month = 0;
    int day = 0;
    if (!ParseDayKey(key, year, month, day)) {
        return {};
    }
    if (--day < 1) {
        if (--month < 1) {
            month = 12;
            --year;
        }
        day = DaysInMonth(year, month);
    }
    return DayKey(year, month, day);
}

std::uint64_t Percentile95(std::vector<std::uint64_t> values) {
    values.erase(std::remove(values.begin(), values.end(), std::uint64_t{0}), values.end());
    if (values.empty()) {
        return 0;
    }
    std::sort(values.begin(), values.end());
    return values[std::min(values.size() - 1, static_cast<std::size_t>(values.size() * 0.95))];
}

int InitialDpi(HWND owner) {
    const auto dpi = owner != nullptr ? GetDpiForWindow(owner) : GetDpiForSystem();
    return dpi == 0 ? USER_DEFAULT_SCREEN_DPI : static_cast<int>(dpi);
}

RECT MonitorWorkArea(HWND owner) {
    const auto monitor = owner != nullptr
                             ? MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST)
                             : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO info{sizeof(info)};
    if (monitor != nullptr && GetMonitorInfoW(monitor, &info)) {
        return info.rcWork;
    }
    RECT work_area{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work_area, 0);
    return work_area;
}

} // namespace

HistoryWindow::HistoryWindow(HINSTANCE module, SnapshotProvider snapshot_provider,
                             RefreshAction refresh_action, PreferenceReader preference_reader,
                             PreferenceWriter preference_writer)
    : module_(module), snapshot_provider_(std::move(snapshot_provider)),
      refresh_action_(std::move(refresh_action)), preference_reader_(std::move(preference_reader)),
      preference_writer_(std::move(preference_writer)) {
    tab_index_ = std::clamp(preference_reader_("history_tab", 0), 0, 1);
    aggregation_index_ = std::clamp(preference_reader_("history_aggregation", 0), 0, 3);
    agent_mask_ = NormalizeAgentMask(preference_reader_("history_agent_mask", kDefaultAgentMask));
    // 比例含义已变(0=自适应 1=对数 2=线性),使用新键避免误读旧值。
    scale_index_ = std::clamp(preference_reader_("history_scale_v2", 0), 0, 2);
    const auto now = GetLocalDateTime(UtcNowMs());
    calendar_year_ = now.year;
    calendar_month_ = now.month;
}

HistoryWindow::~HistoryWindow() {
    DestroyFonts();
}

void HistoryWindow::Show(HWND owner) {
    if (const auto existing = window_.load(); existing != nullptr) {
        ShowWindow(existing, SW_RESTORE);
        SetForegroundWindow(existing);
        return;
    }

    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES | ICC_WIN95_CLASSES};
    InitCommonControlsEx(&controls);

    WNDCLASSEXW window_class{sizeof(window_class)};
    window_class.lpfnWndProc = WindowProc;
    window_class.hInstance = module_;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.hIcon = LoadIconW(module_, MAKEINTRESOURCEW(IDI_HISTORY_STATISTICS));
    window_class.hIconSm = window_class.hIcon;
    window_class.hbrBackground = nullptr;
    window_class.lpszClassName = kWindowClass;
    RegisterClassExW(&window_class);

    owner_ = owner;
    dpi_ = InitialDpi(owner);
    const RECT work_area = MonitorWorkArea(owner);
    const int work_left = static_cast<int>(work_area.left);
    const int work_top = static_cast<int>(work_area.top);
    const int work_right = static_cast<int>(work_area.right);
    const int work_bottom = static_cast<int>(work_area.bottom);
    const int width = std::min(ScaleHistoryLayoutValue(kBaseWindowWidth, dpi_),
                               work_right - work_left);
    const int height = std::min(ScaleHistoryLayoutValue(kBaseWindowHeight, dpi_),
                                work_bottom - work_top);
    int x = work_left + (work_right - work_left - width) / 2;
    int y = work_top + (work_bottom - work_top - height) / 2;
    if (owner != nullptr) {
        RECT owner_rect{};
        if (GetWindowRect(owner, &owner_rect)) {
            x = owner_rect.left + (owner_rect.right - owner_rect.left - width) / 2;
            y = owner_rect.top + (owner_rect.bottom - owner_rect.top - height) / 2;
            x = std::clamp(x, work_left, std::max(work_left, work_right - width));
            y = std::clamp(y, work_top, std::max(work_top, work_bottom - height));
        }
    }

    const auto window = CreateWindowExW(
        WS_EX_CONTROLPARENT, kWindowClass, L"历史 Token 统计",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, x, y, width, height, owner,
        nullptr, module_, this);
    if (window != nullptr) {
        ShowWindow(window, SW_SHOW);
        UpdateWindow(window);
        SetForegroundWindow(window);
    }
}

void HistoryWindow::NotifyDataChanged() {
    if (const auto window = window_.load(); window != nullptr) {
        PostMessageW(window, kDataChangedMessage, 0, 0);
    }
}

LRESULT CALLBACK HistoryWindow::WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* instance = reinterpret_cast<HistoryWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        instance = static_cast<HistoryWindow*>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(instance));
        instance->window_.store(window);
    }
    return instance == nullptr ? DefWindowProcW(window, message, wparam, lparam)
                               : instance->HandleMessage(message, wparam, lparam);
}

LRESULT CALLBACK HistoryWindow::ListSubclassProc(HWND window, UINT message, WPARAM wparam,
                                                 LPARAM lparam, UINT_PTR id, DWORD_PTR data) {
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(window, ListSubclassProc, id);
        return DefSubclassProc(window, message, wparam, lparam);
    }
    auto* instance = reinterpret_cast<HistoryWindow*>(data);
    return instance->HandleListMessage(window, message, wparam, lparam);
}

LRESULT HistoryWindow::HandleListMessage(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    const LRESULT result = DefSubclassProc(window, message, wparam, lparam);
    switch (message) {
    case WM_MOUSEMOVE: {
        if (!tracking_mouse_) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
            tracking_mouse_ = TrackMouseEvent(&track) != FALSE;
        }
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        LVHITTESTINFO hit{};
        hit.pt = point;
        const int row = ListView_HitTest(window, &hit);
        ClientToScreen(window, &point);
        SetHotRow(row, point);
        break;
    }
    case WM_MOUSELEAVE:
        tracking_mouse_ = false;
        SetHotRow(-1, POINT{});
        break;
    case WM_MOUSEWHEEL:
    case WM_VSCROLL:
    case WM_KEYDOWN:
        HideTip();
        break;
    case WM_SIZE:
        PostMessageW(window_.load(), kListResizedMessage, 0, 0);
        break;
    default:
        break;
    }
    return result;
}

LRESULT HistoryWindow::HandleMessage(UINT message, WPARAM wparam, LPARAM lparam) {
    const auto window = window_.load();
    switch (message) {
    case WM_CREATE: {
        dpi_ = static_cast<int>(GetDpiForWindow(window));
        Gdiplus::GdiplusStartupInput startup_input;
        Gdiplus::GdiplusStartup(&gdiplus_token_, &startup_input, nullptr);
        dark_ = SystemUsesDarkApps();
        palette_ = MakePalette(dark_);
        CreateFonts();
        CreateControls();
        ApplyTheme();
        RefreshView();
        LayoutControls();
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(window, &paint);
        RECT client{};
        GetClientRect(window, &client);
        {
            BufferedPaint buffer(dc, client);
            Paint(buffer.dc(), client);
        }
        EndPaint(window, &paint);
        return 0;
    }
    case WM_SIZE:
        LayoutControls();
        return 0;
    case kListResizedMessage:
        LayoutListColumns();
        return 0;
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
        info->ptMinTrackSize.x = Scale(kMinimumWindowWidth);
        info->ptMinTrackSize.y = Scale(kMinimumWindowHeight);
        return 0;
    }
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wparam);
        const auto* suggested = reinterpret_cast<RECT*>(lparam);
        SetWindowPos(window, nullptr, suggested->left, suggested->top,
                     suggested->right - suggested->left, suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        DestroyFonts();
        CreateFonts();
        SendMessageW(list_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        SendMessageW(tip_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        SendMessageW(button_tips_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        RebuildRowImageList();
        LayoutControls();
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (lparam != 0 &&
            wcscmp(reinterpret_cast<const wchar_t*>(lparam), L"ImmersiveColorSet") == 0) {
            dark_ = SystemUsesDarkApps();
            palette_ = MakePalette(dark_);
            ApplyTheme();
        }
        break;
    case WM_COMMAND: {
        const int id = LOWORD(wparam);
        switch (id) {
        case IdViewList:
        case IdViewCalendar:
            SetView(id - IdViewList);
            return 0;
        case IdAggregationDay:
        case IdAggregationWeek:
        case IdAggregationMonth:
        case IdAggregationYear:
            aggregation_index_ = id - IdAggregationDay;
            SavePreference("history_aggregation", aggregation_index_);
            for (const auto button : aggregation_buttons_) {
                InvalidateRect(button, nullptr, FALSE);
            }
            RefreshList();
            return 0;
        case IdAgentCodex:
        case IdAgentClaude:
        case IdAgentAntigravity:
            ToggleAgent(static_cast<std::size_t>(id - IdAgentCodex));
            return 0;
        case IdScale:
            scale_index_ = (scale_index_ + 1) % 3;
            SavePreference("history_scale_v2", scale_index_);
            SetWindowTextW(scale_button_, (std::wstring(L"趋势比例:") + kScaleNames[scale_index_]).c_str());
            InvalidateRect(scale_button_, nullptr, FALSE);
            InvalidateRect(list_, nullptr, TRUE);
            InvalidateRect(window, &calendar_rect_, FALSE);
            return 0;
        case IdPreviousMonth:
            ChangeMonth(-1);
            return 0;
        case IdNextMonth:
            ChangeMonth(1);
            return 0;
        case IdHome:
            GoToCurrentMonth();
            return 0;
        case IdRefresh:
            refresh_action_();
            return 0;
        default:
            break;
        }
        break;
    }
    case WM_DRAWITEM:
        DrawOwnerControl(reinterpret_cast<const DRAWITEMSTRUCT*>(lparam));
        return TRUE;
    case WM_NOTIFY: {
        const auto* header = reinterpret_cast<NMHDR*>(lparam);
        if (header->hwndFrom == list_ && header->code == NM_CUSTOMDRAW) {
            return DrawListRow(reinterpret_cast<NMLVCUSTOMDRAW*>(lparam));
        }
        break;
    }
    case WM_MOUSEMOVE: {
        if (!tracking_mouse_) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
            tracking_mouse_ = TrackMouseEvent(&track) != FALSE;
        }
        UpdateHover(POINT{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
        return 0;
    }
    case WM_MOUSELEAVE:
        tracking_mouse_ = false;
        if (!hot_day_.empty()) {
            hot_day_.clear();
            InvalidateRect(window, &calendar_rect_, FALSE);
        }
        HideTip();
        return 0;
    case WM_LBUTTONDOWN:
        if (tab_index_ == 1) {
            const auto key = CalendarHitTest(POINT{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
            if (!key.empty()) {
                selected_day_ = key == selected_day_ ? std::string{} : key;
                InvalidateRect(window, &calendar_rect_, FALSE);
                InvalidateRect(window, &footer_rect_, FALSE);
            }
        }
        return 0;
    case WM_TIMER:
        if (wparam == kRefreshTimer) {
            refresh_angle_ = std::fmod(refresh_angle_ + 20.0f, 360.0f);
            InvalidateRect(refresh_button_, nullptr, FALSE);
        } else if (wparam == kShakeTimer) {
            bool active = false;
            for (std::size_t index = 0; index < kSourceCount; ++index) {
                auto& frame = chip_shake_[index];
                if (frame <= 0) {
                    continue;
                }
                --frame;
                const int offset = frame == 0 ? 0 : ((frame / 2) % 2 == 0 ? -Scale(3) : Scale(3));
                const RECT& base = chip_rects_[index];
                SetWindowPos(chip_buttons_[index], nullptr, base.left + offset, base.top, 0, 0,
                             SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                active = active || frame > 0;
            }
            if (!active) {
                KillTimer(window, kShakeTimer);
            }
        }
        return 0;
    case kDataChangedMessage:
        RefreshView();
        return 0;
    case kGetAgentMaskMessage:
        return agent_mask_;
    case kGetViewMessage:
        return tab_index_;
    case kSetThemeMessage:
        dark_ = wparam != 0;
        palette_ = MakePalette(dark_);
        ApplyTheme();
        return 0;
    case WM_CLOSE:
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        KillTimer(window, kRefreshTimer);
        KillTimer(window, kShakeTimer);
        rows_.clear();
        snapshot_.reset();
        owner_ = nullptr;
        DestroyFonts();
        if (gdiplus_token_ != 0) {
            Gdiplus::GdiplusShutdown(gdiplus_token_);
            gdiplus_token_ = 0;
        }
        window_.store(nullptr);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

void HistoryWindow::CreateFonts() {
    const auto make = [this](int pixels, int weight) {
        return CreateFontW(-MulDiv(pixels, dpi_, 96), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                           CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    };
    font_ = make(12, FW_NORMAL);
    font_semibold_ = make(12, FW_SEMIBOLD);
    font_small_ = make(11, FW_NORMAL);
    font_tiny_ = make(10, FW_NORMAL);
    font_kpi_ = make(17, FW_SEMIBOLD);
}

void HistoryWindow::DestroyFonts() {
    for (HFONT* font : {&font_, &font_semibold_, &font_small_, &font_tiny_, &font_kpi_}) {
        if (*font != nullptr) {
            DeleteObject(*font);
            *font = nullptr;
        }
    }
}

void HistoryWindow::CreateControls() {
    const auto parent = window_.load();
    const auto make_button = [&](const wchar_t* text, int id) {
        return CreateWindowExW(0, L"BUTTON", text,
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0,
                               parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), module_,
                               nullptr);
    };

    view_buttons_[0] = make_button(L"列表", IdViewList);
    view_buttons_[1] = make_button(L"日历", IdViewCalendar);
    for (std::size_t index = 0; index < aggregation_buttons_.size(); ++index) {
        aggregation_buttons_[index] =
            make_button(kAggregationNames[index], IdAggregationDay + static_cast<int>(index));
    }
    for (std::size_t index = 0; index < kSourceCount; ++index) {
        chip_buttons_[index] =
            make_button(kChipNames[index], IdAgentCodex + static_cast<int>(index));
    }
    previous_month_ = make_button(L"上个月", IdPreviousMonth);
    next_month_ = make_button(L"下个月", IdNextMonth);
    refresh_button_ = make_button(L"立即刷新", IdRefresh);
    scale_button_ = make_button(L"", IdScale);
    SetWindowTextW(scale_button_, (std::wstring(L"趋势比例:") + kScaleNames[scale_index_]).c_str());
    home_button_ = make_button(L"回到本月", IdHome);

    list_ = CreateWindowExW(0, WC_LISTVIEWW, L"",
                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL |
                                LVS_SHOWSELALWAYS | LVS_NOCOLUMNHEADER,
                            0, 0, 0, 0, parent, reinterpret_cast<HMENU>(IdList), module_, nullptr);
    ListView_SetExtendedListViewStyle(list_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    LVCOLUMNW column{LVCF_WIDTH};
    column.cx = Scale(300);
    ListView_InsertColumn(list_, 0, &column);
    SendMessageW(list_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    SetWindowSubclass(list_, ListSubclassProc, 1, reinterpret_cast<DWORD_PTR>(this));
    RebuildRowImageList();

    // 悬停明细:跟随鼠标的跟踪式 Tooltip。
    tip_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
                           WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP, CW_USEDEFAULT, CW_USEDEFAULT,
                           CW_USEDEFAULT, CW_USEDEFAULT, parent, nullptr, module_, nullptr);
    TTTOOLINFOW tool{sizeof(tool)};
    tool.uFlags = TTF_TRACK | TTF_ABSOLUTE;
    tool.hwnd = parent;
    tool.uId = 1;
    tool.lpszText = const_cast<wchar_t*>(L"");
    SendMessageW(tip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
    SendMessageW(tip_, TTM_SETMAXTIPWIDTH, 0, Scale(300));
    SendMessageW(tip_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);

    // 工具栏按钮提示。
    button_tips_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
                                   WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP, CW_USEDEFAULT,
                                   CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, parent, nullptr,
                                   module_, nullptr);
    const auto add_tip = [&](HWND control, const wchar_t* text) {
        TTTOOLINFOW info{sizeof(info)};
        info.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        info.hwnd = parent;
        info.uId = reinterpret_cast<UINT_PTR>(control);
        info.lpszText = const_cast<wchar_t*>(text);
        SendMessageW(button_tips_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&info));
    };
    add_tip(refresh_button_, L"立即刷新");
    add_tip(previous_month_, L"上个月");
    add_tip(next_month_, L"下个月");
    add_tip(scale_button_, L"点击切换趋势比例:自适应 / 对数 / 线性");
    add_tip(chip_buttons_[0], L"Codex(点击显示/隐藏)");
    add_tip(chip_buttons_[1], L"Claude Code(点击显示/隐藏)");
    add_tip(chip_buttons_[2], L"Antigravity(点击显示/隐藏)");
    SendMessageW(button_tips_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);

    SetView(tab_index_);
}

void HistoryWindow::RebuildRowImageList() {
    if (list_ == nullptr) {
        return;
    }
    // 空图像列表仅用于撑开行高。
    const auto images = ImageList_Create(1, Scale(25), ILC_COLOR32, 1, 0);
    const auto previous = ListView_SetImageList(list_, images, LVSIL_SMALL);
    if (previous != nullptr) {
        ImageList_Destroy(previous);
    }
}

void HistoryWindow::ApplyTheme() {
    const auto window = window_.load();
    if (window == nullptr) {
        return;
    }
    const BOOL dark = dark_ ? TRUE : FALSE;
    DwmSetWindowAttribute(window, kImmersiveDarkModeAttribute, &dark, sizeof(dark));
    const COLORREF caption = palette_.caption;
    DwmSetWindowAttribute(window, kCaptionColorAttribute, &caption, sizeof(caption));
    const COLORREF caption_text = palette_.text;
    DwmSetWindowAttribute(window, kCaptionTextColorAttribute, &caption_text, sizeof(caption_text));

    if (list_ != nullptr) {
        SetWindowTheme(list_, dark_ ? L"DarkMode_Explorer" : L"Explorer", nullptr);
        ListView_SetBkColor(list_, palette_.background);
        ListView_SetTextBkColor(list_, palette_.background);
        ListView_SetTextColor(list_, palette_.text);
    }
    for (const HWND tip : {tip_, button_tips_}) {
        if (tip == nullptr) {
            continue;
        }
        // 关闭视觉样式后 Tooltip 才允许自定义颜色。
        SetWindowTheme(tip, L"", L"");
        SendMessageW(tip, TTM_SETTIPBKCOLOR, palette_.surface, 0);
        SendMessageW(tip, TTM_SETTIPTEXTCOLOR, palette_.text, 0);
    }
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE);
}

void HistoryWindow::LayoutControls() {
    const auto parent = window_.load();
    if (parent == nullptr || list_ == nullptr) {
        return;
    }
    RECT client{};
    GetClientRect(parent, &client);
    const int width = static_cast<int>(client.right);
    const int height = static_cast<int>(client.bottom);
    const int margin = Scale(12);
    const int bar_height = Scale(38);
    const int button_height = Scale(24);
    const int pad = Scale(2);
    const int center_y = bar_height / 2;
    const int button_top = center_y - button_height / 2;

    int x = margin;
    const int view_width = Scale(38);
    view_track_ = RECT{x, button_top - pad, x + view_width * 2 + pad * 2, button_top + button_height + pad};
    for (int index = 0; index < 2; ++index) {
        MoveWindow(view_buttons_[static_cast<std::size_t>(index)], x + pad + index * view_width,
                   button_top, view_width, button_height, TRUE);
    }
    x = view_track_.right + Scale(8);

    const int aggregation_width = Scale(26);
    aggregation_track_ = RECT{x, button_top - pad, x + aggregation_width * 4 + pad * 2,
                              button_top + button_height + pad};
    for (int index = 0; index < 4; ++index) {
        MoveWindow(aggregation_buttons_[static_cast<std::size_t>(index)],
                   x + pad + index * aggregation_width, button_top, aggregation_width,
                   button_height, TRUE);
    }
    const int nav_button = Scale(24);
    const int title_width = Scale(76);
    MoveWindow(previous_month_, x, button_top, nav_button, button_height, TRUE);
    month_title_rect_ = RECT{x + nav_button, button_top, x + nav_button + title_width,
                             button_top + button_height};
    MoveWindow(next_month_, month_title_rect_.right, button_top, nav_button, button_height, TRUE);

    const int refresh_size = Scale(28);
    MoveWindow(refresh_button_, width - margin - refresh_size, center_y - refresh_size / 2,
               refresh_size, refresh_size, TRUE);

    // Agent 筛选标签靠右排列,宽度按文字实测。
    int right = width - margin - refresh_size - Scale(6);
    const auto dc = GetDC(parent);
    const int chip_height = Scale(24);
    for (int index = static_cast<int>(kSourceCount) - 1; index >= 0; --index) {
        const auto slot = static_cast<std::size_t>(index);
        const int chip_width = Scale(6 + 7 + 4 + 7) + TextWidth(dc, font_, kChipNames[slot]);
        const int left = right - chip_width;
        chip_rects_[slot] = RECT{left, center_y - chip_height / 2, left + chip_width,
                                 center_y - chip_height / 2 + chip_height};
        MoveWindow(chip_buttons_[slot], left, chip_rects_[slot].top, chip_width, chip_height, TRUE);
        right = left - Scale(4);
    }
    ReleaseDC(parent, dc);

    const int kpi_top = bar_height;
    const int kpi_height = Scale(50);
    const int kpi_gap = Scale(8);
    const int card_width = (width - margin * 2 - kpi_gap * 2) / 3;
    for (int index = 0; index < 3; ++index) {
        const int left = margin + index * (card_width + kpi_gap);
        kpi_rects_[static_cast<std::size_t>(index)] =
            RECT{left, kpi_top, index == 2 ? width - margin : left + card_width, kpi_top + kpi_height};
    }

    const int footer_height = Scale(26);
    panel_rect_ = RECT{margin, kpi_top + kpi_height + Scale(8), width - margin, height - footer_height};
    footer_rect_ = RECT{margin, panel_rect_.bottom, width - margin, height};
    list_header_rect_ = RECT{panel_rect_.left + 1, panel_rect_.top + 1, panel_rect_.right - 1,
                             panel_rect_.top + 1 + Scale(24)};
    calendar_rect_ = RECT{panel_rect_.left + 1, panel_rect_.top + 1, panel_rect_.right - 1,
                          panel_rect_.bottom - 1};

    const int list_width = static_cast<int>(list_header_rect_.right - list_header_rect_.left);
    const int list_height = std::max(0, static_cast<int>(panel_rect_.bottom - 1 - list_header_rect_.bottom));
    MoveWindow(list_, list_header_rect_.left, list_header_rect_.bottom, list_width, list_height, TRUE);
    // 把列表底部两角裁成圆角,与面板边框吻合(顶部延伸到可见区域之外)。
    const auto region = CreateRoundRectRgn(0, -Scale(12), list_width + 1, list_height + 1,
                                           Scale(12), Scale(12));
    SetWindowRgn(list_, region, TRUE);

    const int home_width = Scale(68);
    const int home_height = Scale(20);
    MoveWindow(home_button_, footer_rect_.right - home_width,
               footer_rect_.top + (footer_height - home_height) / 2, home_width, home_height, TRUE);

    LayoutListColumns();
    InvalidateRect(parent, nullptr, FALSE);
}

void HistoryWindow::LayoutListColumns() {
    if (list_ == nullptr) {
        return;
    }
    RECT list_client{};
    GetClientRect(list_, &list_client);
    const int available = std::max(0, static_cast<int>(list_client.right - list_client.left));
    columns_ = CalculateHistoryColumnLayout(available, dpi_);
    ListView_SetColumnWidth(list_, 0, available);

    // 趋势比例切换按钮对齐趋势列。
    if (scale_button_ != nullptr) {
        const int chart_left = static_cast<int>(list_header_rect_.left) +
                               columns_.widths[HistoryPeriodColumn] +
                               columns_.widths[HistoryAgentColumn];
        const int height = static_cast<int>(list_header_rect_.bottom - list_header_rect_.top);
        MoveWindow(scale_button_, chart_left, list_header_rect_.top, Scale(130), height, TRUE);
    }
    InvalidateRect(window_.load(), &list_header_rect_, FALSE);
}

void HistoryWindow::UpdateVisibility() {
    const int list_show = tab_index_ == 0 ? SW_SHOW : SW_HIDE;
    const int calendar_show = tab_index_ == 1 ? SW_SHOW : SW_HIDE;
    for (const auto button : aggregation_buttons_) {
        ShowWindow(button, list_show);
    }
    ShowWindow(scale_button_, list_show);
    ShowWindow(list_, list_show);
    ShowWindow(previous_month_, calendar_show);
    ShowWindow(next_month_, calendar_show);
    const auto now = GetLocalDateTime(UtcNowMs());
    const bool off_month = calendar_year_ != now.year || calendar_month_ != now.month;
    ShowWindow(home_button_, tab_index_ == 1 && off_month ? SW_SHOW : SW_HIDE);
}

void HistoryWindow::RebuildDailyMap() {
    daily_map_.clear();
    if (!snapshot_) {
        return;
    }
    for (const auto& day : snapshot_->daily) {
        daily_map_[day.local_day] = day.by_source;
    }
}

void HistoryWindow::RefreshView() {
    snapshot_ = snapshot_provider_();
    today_key_ = LocalDayFromUtcMs(UtcNowMs());
    RebuildDailyMap();
    RefreshList();
    UpdateVisibility();
    UpdateRefreshAnimation();
    if (const auto window = window_.load(); window != nullptr) {
        InvalidateRect(window, nullptr, FALSE);
    }
}

void HistoryWindow::UpdateRefreshAnimation() {
    const auto window = window_.load();
    if (window == nullptr) {
        return;
    }
    if (snapshot_ && snapshot_->refreshing) {
        SetTimer(window, kRefreshTimer, 33, nullptr);
    } else {
        KillTimer(window, kRefreshTimer);
        refresh_angle_ = 0.0f;
    }
    InvalidateRect(refresh_button_, nullptr, FALSE);
}

void HistoryWindow::RefreshList() {
    if (list_ == nullptr) {
        return;
    }
    HideTip();
    hot_row_ = -1;
    ListView_DeleteAllItems(list_);
    rows_.clear();
    row_values_.clear();
    row_maximum_ = 0;
    row_p95_ = 0;
    if (snapshot_) {
        rows_ = AggregateUsage(snapshot_->daily, static_cast<AggregationMode>(aggregation_index_));
        for (std::size_t index = 0; index < rows_.size(); ++index) {
            const auto& row = rows_[index];
            LVITEMW item{};
            item.mask = LVIF_TEXT | LVIF_PARAM;
            item.iItem = static_cast<int>(index);
            item.pszText = const_cast<wchar_t*>(row.label.c_str());
            item.lParam = static_cast<LPARAM>(index);
            ListView_InsertItem(list_, &item);
            const auto total = SelectedAgentTotal(row.by_source, agent_mask_);
            row_values_.push_back(total);
            row_maximum_ = std::max(row_maximum_, total);
        }
        row_p95_ = Percentile95(row_values_);
    }
    LayoutListColumns();
    InvalidateRect(list_, nullptr, TRUE);
}

void HistoryWindow::ToggleAgent(std::size_t source_index) {
    if (source_index >= kSourceCount) {
        return;
    }
    const int next_mask = agent_mask_ ^ (1 << source_index);
    if ((next_mask & kAllAgentMask) == 0) {
        ShakeChip(source_index); // 至少保留一个 Agent。
        return;
    }
    agent_mask_ = NormalizeAgentMask(next_mask);
    SavePreference("history_agent_mask", agent_mask_);
    for (const auto chip : chip_buttons_) {
        InvalidateRect(chip, nullptr, FALSE);
    }
    RefreshList();
    InvalidateRect(window_.load(), nullptr, FALSE);
}

void HistoryWindow::ShakeChip(std::size_t source_index) {
    chip_shake_[source_index] = 12;
    SetTimer(window_.load(), kShakeTimer, 16, nullptr);
}

void HistoryWindow::SetView(int tab_index) {
    tab_index_ = std::clamp(tab_index, 0, 1);
    SavePreference("history_tab", tab_index_);
    selected_day_.clear();
    hot_day_.clear();
    HideTip();
    UpdateVisibility();
    for (const auto button : view_buttons_) {
        InvalidateRect(button, nullptr, FALSE);
    }
    LayoutControls();
    if (const auto window = window_.load(); window != nullptr) {
        InvalidateRect(window, nullptr, FALSE);
    }
}

void HistoryWindow::ChangeMonth(int delta) {
    calendar_month_ += delta;
    if (calendar_month_ < 1) {
        calendar_month_ = 12;
        --calendar_year_;
    } else if (calendar_month_ > 12) {
        calendar_month_ = 1;
        ++calendar_year_;
    }
    calendar_year_ = std::clamp(calendar_year_, 1970, 9999);
    selected_day_.clear();
    hot_day_.clear();
    HideTip();
    UpdateVisibility();
    InvalidateRect(window_.load(), nullptr, FALSE);
}

void HistoryWindow::GoToCurrentMonth() {
    const auto now = GetLocalDateTime(UtcNowMs());
    calendar_year_ = now.year;
    calendar_month_ = now.month;
    selected_day_.clear();
    hot_day_.clear();
    HideTip();
    UpdateVisibility();
    InvalidateRect(window_.load(), nullptr, FALSE);
}

// ---------- 绘制 ----------

void HistoryWindow::Paint(HDC dc, const RECT& client) {
    FillSolid(dc, client, palette_.background);
    DrawToolbarTracks(dc);
    DrawKpiCards(dc);

    // 面板:圆角底 → 以圆角区域裁剪内容 → 描边。
    FillRound(dc, panel_rect_, 7, palette_.background);
    const auto clip = CreateRoundRectRgn(panel_rect_.left, panel_rect_.top, panel_rect_.right + 1,
                                         panel_rect_.bottom + 1, Scale(14), Scale(14));
    SelectClipRgn(dc, clip);
    if (tab_index_ == 0) {
        DrawListHeader(dc);
    } else {
        DrawCalendar(dc);
    }
    SelectClipRgn(dc, nullptr);
    DeleteObject(clip);
    StrokeRound(dc, panel_rect_, 7, palette_.border);

    DrawFooter(dc);
}

void HistoryWindow::DrawToolbarTracks(HDC dc) {
    FillRound(dc, view_track_, 7, palette_.segment_track);
    if (tab_index_ == 0) {
        FillRound(dc, aggregation_track_, 7, palette_.segment_track);
    } else {
        DrawLabel(dc, font_semibold_, palette_.text, month_title_rect_,
                  DT_CENTER | DT_VCENTER,
                  std::to_wstring(calendar_year_) + L"年" + std::to_wstring(calendar_month_) + L"月");
    }
}

void HistoryWindow::DrawKpiCards(HDC dc) {
    const auto selected = [this](const std::array<std::uint64_t, kSourceCount>& values) {
        return SelectedAgentTotal(values, agent_mask_);
    };
    std::uint64_t today = 0;
    std::uint64_t cumulative = 0;
    if (snapshot_) {
        today = selected(snapshot_->today_by_source);
        cumulative = selected(snapshot_->history_by_source);
    }
    std::uint64_t yesterday = 0;
    if (const auto found = daily_map_.find(PreviousDayKey(today_key_)); found != daily_map_.end()) {
        yesterday = selected(found->second);
    }
    std::uint64_t month_total = 0;
    const auto prefix = DayKey(calendar_year_, calendar_month_, 1).substr(0, 7);
    for (auto it = daily_map_.lower_bound(prefix); it != daily_map_.end() && it->first.starts_with(prefix);
         ++it) {
        month_total = SaturatingAdd(month_total, selected(it->second));
    }
    std::size_t active_days = 0;
    for (const auto& [key, values] : daily_map_) {
        (void)key;
        if (selected(values) > 0) {
            ++active_days;
        }
    }

    std::wstring delta;
    COLORREF delta_color = palette_.muted;
    if (yesterday > 0) {
        const auto percent = static_cast<long long>(std::llround(
            (static_cast<double>(today) - static_cast<double>(yesterday)) /
            static_cast<double>(yesterday) * 100.0));
        delta = std::wstring(percent >= 0 ? L"▲" : L"▼") + std::to_wstring(std::llabs(percent)) +
                L"% 较昨日";
        delta_color = percent >= 0 ? palette_.rise : palette_.fall;
    }
    const auto now = GetLocalDateTime(UtcNowMs());
    const bool current_month = calendar_year_ == now.year && calendar_month_ == now.month;
    const std::wstring month_label =
        current_month ? L"本月" : std::to_wstring(calendar_month_) + L"月";

    DrawKpiCard(dc, kpi_rects_[0], L"今日", FormatTokenCompact(today), delta, delta_color);
    DrawKpiCard(dc, kpi_rects_[1], month_label.c_str(), FormatTokenCompact(month_total), L"",
                palette_.muted);
    DrawKpiCard(dc, kpi_rects_[2], L"历史累计", FormatTokenCompact(cumulative),
                std::to_wstring(active_days) + L" 天", palette_.muted);
}

void HistoryWindow::DrawKpiCard(HDC dc, const RECT& rect, const wchar_t* label,
                                const std::wstring& value, const std::wstring& delta,
                                COLORREF delta_color) {
    FillRound(dc, rect, 7, palette_.surface);
    StrokeRound(dc, rect, 7, palette_.border);
    const int left = rect.left + Scale(9);
    DrawLabel(dc, font_small_, palette_.muted,
              RECT{left, rect.top + Scale(5), rect.right - Scale(6), rect.top + Scale(19)},
              DT_LEFT | DT_TOP, label);
    const RECT value_rect{left, rect.top + Scale(16), rect.right - Scale(6), rect.bottom - Scale(4)};
    DrawLabel(dc, font_kpi_, palette_.text, value_rect, DT_LEFT | DT_VCENTER, value);
    if (!delta.empty()) {
        const int value_width = TextWidth(dc, font_kpi_, value);
        const RECT delta_rect{left + value_width + Scale(6), value_rect.top,
                              rect.right - Scale(4), value_rect.bottom - Scale(3)};
        if (delta_rect.right > delta_rect.left) {
            DrawLabel(dc, font_small_, delta_color, delta_rect,
                      DT_LEFT | DT_BOTTOM | DT_END_ELLIPSIS, delta);
        }
    }
}

void HistoryWindow::DrawListHeader(HDC dc) {
    FillSolid(dc, list_header_rect_, palette_.surface);
    const RECT line{list_header_rect_.left, list_header_rect_.bottom - 1, list_header_rect_.right,
                    list_header_rect_.bottom};
    FillSolid(dc, line, palette_.border);
    const int left = static_cast<int>(list_header_rect_.left);
    const int period_width = columns_.widths[HistoryPeriodColumn];
    const int total_width = columns_.widths[HistoryAgentColumn];
    const int top = static_cast<int>(list_header_rect_.top);
    const int bottom = static_cast<int>(list_header_rect_.bottom);
    DrawLabel(dc, font_small_, palette_.muted,
              RECT{left + Scale(10), top, left + period_width, bottom}, DT_LEFT | DT_VCENTER,
              L"周期");
    DrawLabel(dc, font_small_, palette_.muted,
              RECT{left + period_width, top, left + period_width + total_width - Scale(10), bottom},
              DT_RIGHT | DT_VCENTER, L"Token");
}

std::wstring HistoryWindow::DetailText(const std::wstring& title,
                                       const std::array<std::uint64_t, kSourceCount>& values) const {
    const auto total = SelectedAgentTotal(values, agent_mask_);
    std::wstring text = title;
    for (std::size_t index = 0; index < kSourceCount; ++index) {
        if ((agent_mask_ & (1 << index)) == 0) {
            continue;
        }
        text += L"\r\n";
        text += kSourceFullNames[index];
        text += L"   ";
        text += values[index] == 0 ? std::wstring(L"—") : FormatTokenExact(values[index]);
        if (total > 0 && values[index] > 0) {
            text += L"  (" + std::to_wstring(std::llround(static_cast<double>(values[index]) /
                                                          static_cast<double>(total) * 100.0)) +
                    L"%)";
        }
    }
    text += L"\r\n合计   " + FormatTokenExact(total);
    return text;
}

HistoryWindow::CalendarGeometry HistoryWindow::MakeCalendarGeometry() const {
    CalendarGeometry geometry;
    geometry.first_column = MondayBasedWeekday(calendar_year_, calendar_month_, 1);
    geometry.day_count = DaysInMonth(calendar_year_, calendar_month_);
    geometry.rows = (geometry.first_column + geometry.day_count + 6) / 7;
    geometry.header_height = Scale(22);
    geometry.grid = RECT{calendar_rect_.left, calendar_rect_.top + geometry.header_height,
                         calendar_rect_.right, calendar_rect_.bottom};
    geometry.cell_width = std::max(1, static_cast<int>(geometry.grid.right - geometry.grid.left) / 7);
    geometry.cell_height =
        std::max(1, static_cast<int>(geometry.grid.bottom - geometry.grid.top) / geometry.rows);
    return geometry;
}

RECT HistoryWindow::CalendarCellRect(const CalendarGeometry& geometry, int position) const {
    const int row = position / 7;
    const int column = position % 7;
    RECT cell{geometry.grid.left + column * geometry.cell_width,
              geometry.grid.top + row * geometry.cell_height, 0, 0};
    cell.right = column == 6 ? geometry.grid.right : cell.left + geometry.cell_width;
    cell.bottom = row == geometry.rows - 1 ? geometry.grid.bottom : cell.top + geometry.cell_height;
    return cell;
}

std::string HistoryWindow::CalendarHitTest(POINT point) const {
    if (tab_index_ != 1) {
        return {};
    }
    const auto geometry = MakeCalendarGeometry();
    if (!PtInRect(&geometry.grid, point)) {
        return {};
    }
    for (int position = 0; position < geometry.rows * 7; ++position) {
        const RECT cell = CalendarCellRect(geometry, position);
        if (PtInRect(&cell, point)) {
            const int day = position - geometry.first_column + 1;
            if (day < 1 || day > geometry.day_count) {
                return {};
            }
            return DayKey(calendar_year_, calendar_month_, day);
        }
    }
    return {};
}

double HistoryWindow::DisplayRatioFor(std::uint64_t value, std::uint64_t maximum,
                                      std::uint64_t p95) const {
    if (value == 0 || maximum == 0) {
        return 0.0;
    }
    switch (scale_index_) {
    case 0: {
        // 自适应:以 95 分位封顶,个别极值不再把其余柱子压成一条线。
        const auto cap = p95 > 0 ? p95 : maximum;
        return std::min(1.0, static_cast<double>(value) / static_cast<double>(cap));
    }
    case 1:
        return std::log1p(static_cast<double>(value)) / std::log1p(static_cast<double>(maximum));
    default:
        return static_cast<double>(value) / static_cast<double>(maximum);
    }
}

void HistoryWindow::DrawCalendar(HDC dc) {
    const auto geometry = MakeCalendarGeometry();
    FillSolid(dc, calendar_rect_, palette_.border);

    // 星期表头。
    const RECT header{calendar_rect_.left, calendar_rect_.top, calendar_rect_.right,
                      calendar_rect_.top + geometry.header_height};
    FillSolid(dc, header, palette_.surface);
    static constexpr std::array<const wchar_t*, 7> weekdays{L"一", L"二", L"三", L"四", L"五", L"六", L"日"};
    for (int column = 0; column < 7; ++column) {
        RECT cell{geometry.grid.left + column * geometry.cell_width, header.top, 0,
                  header.bottom - 1};
        cell.right = column == 6 ? geometry.grid.right : cell.left + geometry.cell_width;
        const COLORREF color = column >= 5 ? Blend(palette_.muted, palette_.source[1], 0.45)
                                           : palette_.muted;
        DrawLabel(dc, font_small_, color, cell, DT_CENTER | DT_VCENTER, weekdays[static_cast<std::size_t>(column)]);
    }

    // 本月各日取值,用于归一化。
    std::vector<std::uint64_t> values(static_cast<std::size_t>(geometry.day_count), 0);
    std::uint64_t maximum = 0;
    for (int day = 1; day <= geometry.day_count; ++day) {
        const auto found = daily_map_.find(DayKey(calendar_year_, calendar_month_, day));
        if (found != daily_map_.end()) {
            const auto total = SelectedAgentTotal(found->second, agent_mask_);
            values[static_cast<std::size_t>(day - 1)] = total;
            maximum = std::max(maximum, total);
        }
    }
    const auto p95 = Percentile95(values);

    for (int position = 0; position < geometry.rows * 7; ++position) {
        RECT cell = CalendarCellRect(geometry, position);
        cell.right -= 1;
        cell.bottom -= 1;
        const int day = position - geometry.first_column + 1;
        if (day < 1 || day > geometry.day_count) {
            FillSolid(dc, cell, palette_.empty_cell);
            continue;
        }
        const auto key = DayKey(calendar_year_, calendar_month_, day);
        const auto found = daily_map_.find(key);
        const bool has_entry = found != daily_map_.end();
        const std::array<std::uint64_t, kSourceCount> empty_values{};
        const auto& source_values = has_entry ? found->second : empty_values;
        const auto total = values[static_cast<std::size_t>(day - 1)];
        const double ratio = DisplayRatioFor(total, maximum, p95);
        const int level = total == 0 ? 0 : ratio < 0.25 ? 1 : ratio < 0.5 ? 2 : ratio < 0.75 ? 3 : 4;
        static constexpr std::array<double, 5> kHeat{0.0, 0.11, 0.26, 0.47, 0.72};
        COLORREF background =
            level == 0 ? palette_.background
                       : Blend(palette_.background, palette_.accent, kHeat[static_cast<std::size_t>(level)]);
        if (key == hot_day_) {
            background = Blend(background, palette_.text, 0.07);
        }
        FillSolid(dc, cell, background);

        const COLORREF number_color = level == 4   ? palette_.heat_text_high
                                      : level == 3 ? palette_.heat_text_mid
                                                   : palette_.muted;
        const COLORREF value_color = level == 4   ? palette_.heat_text_high
                                     : level == 3 ? palette_.heat_text_mid
                                     : level == 0 ? palette_.muted
                                                  : palette_.text;
        DrawLabel(dc, font_tiny_, number_color,
                  RECT{cell.left + Scale(5), cell.top + Scale(3), cell.right - Scale(4), cell.top + Scale(16)},
                  DT_LEFT | DT_TOP, std::to_wstring(day));
        const RECT value_rect{cell.left + Scale(4), cell.top + Scale(14), cell.right - Scale(5),
                              cell.bottom - Scale(8)};
        if (total > 0) {
            DrawLabel(dc, font_semibold_, value_color, value_rect, DT_RIGHT | DT_BOTTOM | DT_END_ELLIPSIS,
                      FormatTokenCompact(total));
            // 底部 Agent 构成条。
            const RECT track{cell.left + Scale(4), cell.bottom - Scale(6), cell.right - Scale(4),
                             cell.bottom - Scale(3)};
            FillSolid(dc, track, Blend(background, palette_.text, 0.12));
            long double sum = 0;
            for (std::size_t index = 0; index < kSourceCount; ++index) {
                if ((agent_mask_ & (1 << index)) != 0) {
                    sum += static_cast<long double>(source_values[index]);
                }
            }
            int segment_left = track.left;
            long double cumulative = 0;
            for (std::size_t index = 0; index < kSourceCount && sum > 0; ++index) {
                if ((agent_mask_ & (1 << index)) == 0 || source_values[index] == 0) {
                    continue;
                }
                cumulative += static_cast<long double>(source_values[index]);
                const int segment_right = track.left + static_cast<int>(
                    static_cast<long double>(track.right - track.left) * cumulative / sum);
                RECT segment{segment_left, track.top, std::max(segment_left + 1, segment_right),
                             track.bottom};
                segment.right = std::min(segment.right, track.right);
                FillSolid(dc, segment, palette_.source[index]);
                segment_left = segment.right;
            }
        } else if (has_entry) {
            DrawLabel(dc, font_small_, palette_.muted, value_rect, DT_RIGHT | DT_BOTTOM, L"—");
        }

        if (key == today_key_) {
            RECT ring = cell;
            InflateRect(&ring, -1, -1);
            DrawBorder(dc, ring, palette_.accent);
            InflateRect(&ring, -1, -1);
            DrawBorder(dc, ring, palette_.accent);
        }
        if (key == selected_day_) {
            DrawBorder(dc, cell, palette_.text);
            RECT inner = cell;
            InflateRect(&inner, -1, -1);
            DrawBorder(dc, inner, palette_.text);
        }
    }
}

void HistoryWindow::DrawFooter(HDC dc) {
    const int left = static_cast<int>(footer_rect_.left);
    const int right = static_cast<int>(footer_rect_.right);
    const int top = static_cast<int>(footer_rect_.top);
    const int bottom = static_cast<int>(footer_rect_.bottom);
    const int usable_right = tab_index_ == 1 && IsWindowVisible(home_button_)
                                 ? right - Scale(76)
                                 : right;

    if (snapshot_ && snapshot_->refreshing) {
        DrawLabel(dc, font_small_, palette_.accent, RECT{left, top, usable_right, bottom},
                  DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS, L"正在刷新…");
        return;
    }
    if (!snapshot_) {
        DrawLabel(dc, font_small_, palette_.muted, RECT{left, top, usable_right, bottom},
                  DT_LEFT | DT_VCENTER, L"尚无统计数据");
        return;
    }

    int year = 0;
    int month = 0;
    int day = 0;
    if (tab_index_ == 1 && !selected_day_.empty() && ParseDayKey(selected_day_, year, month, day)) {
        // 选中日历格:在底栏展示当日各 Agent 明细。
        const auto found = daily_map_.find(selected_day_);
        const std::array<std::uint64_t, kSourceCount> empty_values{};
        const auto& values = found == daily_map_.end() ? empty_values : found->second;
        int x = left;
        const auto title = std::to_wstring(month) + L"/" + std::to_wstring(day) + L" " +
                           kWeekdayNames[static_cast<std::size_t>(MondayBasedWeekday(year, month, day))];
        DrawLabel(dc, font_semibold_, palette_.text, RECT{x, top, usable_right, bottom},
                  DT_LEFT | DT_VCENTER, title);
        x += TextWidth(dc, font_semibold_, title) + Scale(10);
        for (std::size_t index = 0; index < kSourceCount; ++index) {
            if ((agent_mask_ & (1 << index)) == 0) {
                continue;
            }
            FillCircle(dc, static_cast<float>(x + Scale(3)), static_cast<float>((top + bottom) / 2),
                       static_cast<float>(Scale(3)), palette_.source[index]);
            x += Scale(10);
            const auto text = FormatTokenCompact(values[index]);
            DrawLabel(dc, font_small_, palette_.text, RECT{x, top, usable_right, bottom},
                      DT_LEFT | DT_VCENTER, text);
            x += TextWidth(dc, font_small_, text) + Scale(10);
        }
        if (x < usable_right) {
            DrawLabel(dc, font_small_, palette_.muted, RECT{x, top, usable_right, bottom},
                      DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS,
                      L"合计 " + FormatTokenCompact(SelectedAgentTotal(values, agent_mask_)));
        }
        return;
    }

    DrawLabel(dc, font_small_, palette_.muted, RECT{left, top, usable_right, bottom},
              DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS,
              L"更新于 " + FormatLocalTime(snapshot_->last_refresh_utc_ms) + L"  ·  下次 " +
                  NextAutoRefreshText(UtcNowMs()));
}

void HistoryWindow::DrawOwnerControl(const DRAWITEMSTRUCT* item) {
    if (item == nullptr) {
        return;
    }
    RECT rect = item->rcItem;
    rect.right -= rect.left;
    rect.bottom -= rect.top;
    rect.left = 0;
    rect.top = 0;
    BufferedPaint buffer(item->hDC, rect);
    const HDC dc = buffer.dc();
    const int id = static_cast<int>(item->CtlID);
    const bool pressed = (item->itemState & ODS_SELECTED) != 0;
    const bool focused = (item->itemState & ODS_FOCUS) != 0 && (item->itemState & ODS_NOFOCUSRECT) == 0;
    const float scale = static_cast<float>(dpi_) / 96.0f;
    const auto text = WindowText(item->hwndItem);

    const bool segment = id == IdViewList || id == IdViewCalendar ||
                         (id >= IdAggregationDay && id <= IdAggregationYear);
    COLORREF background = palette_.background;
    if (segment) {
        background = palette_.segment_track;
    } else if (id == IdScale) {
        background = palette_.surface;
    }
    FillSolid(dc, rect, background);

    if (segment) {
        const int index = (id == IdViewList || id == IdViewCalendar) ? id - IdViewList
                                                                     : id - IdAggregationDay;
        const bool active = (id == IdViewList || id == IdViewCalendar) ? index == tab_index_
                                                                       : index == aggregation_index_;
        if (active) {
            RECT shadow = rect;
            shadow.top += 1;
            FillRound(dc, shadow, 5, Blend(palette_.segment_track, RGB(0, 0, 0), 0.22));
            RECT pill = rect;
            pill.bottom -= 1;
            FillRound(dc, pill, 5, palette_.segment_active);
        }
        DrawLabel(dc, active ? font_semibold_ : font_, active ? palette_.text : palette_.muted, rect,
                  DT_CENTER | DT_VCENTER, text);
        if (focused) {
            StrokeRound(dc, rect, 5, palette_.accent, 1.5f);
        }
        return;
    }

    if (id >= IdAgentCodex && id <= IdAgentAntigravity) {
        const std::size_t source = static_cast<std::size_t>(id - IdAgentCodex);
        const bool on = (agent_mask_ & (1 << source)) != 0;
        const COLORREF color = palette_.source[source];
        const int radius = static_cast<int>(rect.bottom / 2);
        if (on) {
            FillRound(dc, rect, radius, color);
            RECT inner = rect;
            InflateRect(&inner, -1, -1);
            FillRound(dc, inner, std::max(0, radius - 1), Blend(palette_.background, color, 0.13));
        } else {
            StrokeRound(dc, rect, radius, pressed ? palette_.muted : palette_.border);
        }
        const float cy = rect.bottom / 2.0f;
        const float cx = Scale(6) + Scale(3.5f);
        if (on) {
            FillCircle(dc, cx, cy, Scale(3.5f), color);
        } else {
            StrokeCircle(dc, cx, cy, Scale(3.5f), color, 1.5f * scale);
        }
        RECT label_rect = rect;
        label_rect.left = static_cast<LONG>(cx + Scale(3.5f) + Scale(4));
        DrawLabel(dc, font_, on ? palette_.text : palette_.muted, label_rect, DT_LEFT | DT_VCENTER,
                  text);
        if (focused) {
            StrokeRound(dc, rect, radius, palette_.accent, 1.5f);
        }
        return;
    }

    if (id == IdPreviousMonth || id == IdNextMonth || id == IdRefresh) {
        if (pressed || focused) {
            FillRound(dc, rect, 6, pressed ? palette_.hover : palette_.background);
        }
        const bool refreshing = snapshot_ && snapshot_->refreshing;
        if (id == IdRefresh) {
            DrawRefreshIcon(dc, rect, refreshing ? palette_.accent : palette_.muted, scale,
                            refresh_angle_);
        } else {
            DrawChevron(dc, rect, id == IdPreviousMonth, palette_.muted, scale);
        }
        if (focused) {
            StrokeRound(dc, rect, 6, palette_.accent, 1.5f);
        }
        return;
    }

    if (id == IdScale) {
        RECT label_rect = rect;
        label_rect.left += Scale(2);
        const std::wstring prefix = L"趋势 · ";
        DrawLabel(dc, font_small_, palette_.muted, label_rect, DT_LEFT | DT_VCENTER, prefix);
        label_rect.left += TextWidth(dc, font_small_, prefix);
        const std::wstring name = std::wstring(kScaleNames[static_cast<std::size_t>(scale_index_)]);
        DrawLabel(dc, font_small_, palette_.accent, label_rect, DT_LEFT | DT_VCENTER, name);
        label_rect.left += TextWidth(dc, font_small_, name);
        DrawLabel(dc, font_small_, palette_.muted, label_rect, DT_LEFT | DT_VCENTER, L" ▾");
        if (focused) {
            DrawBorder(dc, rect, palette_.accent);
        }
        return;
    }

    if (id == IdHome) {
        DrawLabel(dc, font_small_, pressed ? palette_.text : palette_.accent, rect,
                  DT_RIGHT | DT_VCENTER, text);
        if (focused) {
            DrawBorder(dc, rect, palette_.accent);
        }
    }
}

LRESULT HistoryWindow::DrawListRow(NMLVCUSTOMDRAW* custom_draw) {
    if (custom_draw->nmcd.dwDrawStage == CDDS_PREPAINT) {
        return CDRF_NOTIFYITEMDRAW;
    }
    if (custom_draw->nmcd.dwDrawStage != CDDS_ITEMPREPAINT) {
        return CDRF_DODEFAULT;
    }
    const auto row = static_cast<std::size_t>(custom_draw->nmcd.dwItemSpec);
    if (row >= rows_.size()) {
        return CDRF_DODEFAULT;
    }
    const HDC dc = custom_draw->nmcd.hdc;
    RECT rect{};
    ListView_GetItemRect(list_, static_cast<int>(row), &rect, LVIR_BOUNDS);
    const auto& usage = rows_[row];
    const bool selected = ListView_GetItemState(list_, static_cast<int>(row), LVIS_SELECTED) != 0;
    const bool today = aggregation_index_ == 0 && usage.key == today_key_;
    const bool hot = static_cast<int>(row) == hot_row_;
    COLORREF background = palette_.background;
    if (selected || today) {
        background = palette_.accent_soft;
    } else if (hot) {
        background = palette_.hover;
    }
    FillSolid(dc, rect, background);
    const RECT separator{rect.left, rect.bottom - 1, rect.right, rect.bottom};
    FillSolid(dc, separator, Blend(background, palette_.border, 0.55));

    const int period_width = columns_.widths[HistoryPeriodColumn];
    const int total_width = columns_.widths[HistoryAgentColumn];
    const int left = static_cast<int>(rect.left);

    // 周期列:周末(仅日粒度)弱化,今日加标记。
    bool weekend = false;
    int year = 0;
    int month = 0;
    int day = 0;
    if (aggregation_index_ == 0 && ParseDayKey(usage.key, year, month, day)) {
        weekend = MondayBasedWeekday(year, month, day) >= 5;
    }
    const RECT period_rect{left + Scale(10), rect.top, left + period_width, rect.bottom};
    DrawLabel(dc, font_, weekend ? palette_.muted : palette_.text, period_rect,
              DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS, usage.label);
    if (today) {
        const int label_width = TextWidth(dc, font_, usage.label);
        const int pill_width = Scale(28);
        const int pill_left = period_rect.left + label_width + Scale(6);
        if (pill_left + pill_width <= left + period_width) {
            const RECT pill{pill_left, rect.top + (rect.bottom - rect.top - Scale(14)) / 2,
                            pill_left + pill_width,
                            rect.top + (rect.bottom - rect.top - Scale(14)) / 2 + Scale(14)};
            FillRound(dc, pill, Scale(7), palette_.accent);
            DrawLabel(dc, font_tiny_, palette_.heat_text_high, pill, DT_CENTER | DT_VCENTER, L"今日");
        }
    }

    // 合计列:紧凑写法,精确值在悬停提示里。
    const auto total = row_values_[row];
    const RECT total_rect{left + period_width, rect.top, left + period_width + total_width - Scale(10),
                          rect.bottom};
    DrawLabel(dc, total > 0 ? font_semibold_ : font_, total > 0 ? palette_.text : palette_.muted,
              total_rect, DT_RIGHT | DT_VCENTER,
              total > 0 ? FormatTokenCompact(total) : std::wstring(L"—"));

    // 趋势列:堆叠柱,按 Agent 着色。
    RECT track{left + period_width + total_width, 0, rect.right - Scale(12), 0};
    const int bar_height = Scale(9);
    track.top = rect.top + (rect.bottom - rect.top - bar_height) / 2;
    track.bottom = track.top + bar_height;
    if (track.right > track.left) {
        FillRound(dc, track, 2, palette_.surface_strong);
        const double ratio = DisplayRatioFor(total, row_maximum_, row_p95_);
        RECT bar = track;
        bar.right = bar.left + static_cast<int>(std::lround((track.right - track.left) * ratio));
        if (total > 0 && bar.right > bar.left) {
            long double sum = 0;
            for (std::size_t index = 0; index < kSourceCount; ++index) {
                if ((agent_mask_ & (1 << index)) != 0) {
                    sum += static_cast<long double>(usage.by_source[index]);
                }
            }
            int segment_left = bar.left;
            long double cumulative = 0;
            for (std::size_t index = 0; index < kSourceCount && sum > 0; ++index) {
                const auto value = usage.by_source[index];
                if ((agent_mask_ & (1 << index)) == 0 || value == 0) {
                    continue;
                }
                cumulative += static_cast<long double>(value);
                const int segment_right = bar.left + static_cast<int>(
                    static_cast<long double>(bar.right - bar.left) * cumulative / sum);
                RECT segment{segment_left, bar.top, std::max(segment_left + 1, segment_right),
                             bar.bottom};
                segment.right = std::min(segment.right, bar.right);
                FillSolid(dc, segment, palette_.source[index]);
                segment_left = segment.right;
            }
            // 自适应封顶:超出 95 分位的柱子末端加斜向缺口。
            if (scale_index_ == 0 && row_p95_ > 0 && total > row_p95_) {
                Gdiplus::Graphics graphics(dc);
                graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                Gdiplus::Pen pen(ToColor(background), 2.0f * static_cast<float>(dpi_) / 96.0f);
                graphics.DrawLine(&pen, static_cast<float>(bar.right - Scale(4)),
                                  static_cast<float>(bar.bottom + Scale(2)),
                                  static_cast<float>(bar.right - Scale(1)),
                                  static_cast<float>(bar.top - Scale(2)));
            }
        }
    }
    return CDRF_SKIPDEFAULT;
}

// ---------- 悬停与提示 ----------

void HistoryWindow::UpdateHover(POINT client_point) {
    const auto window = window_.load();
    const auto key = CalendarHitTest(client_point);
    if (key != hot_day_) {
        hot_day_ = key;
        InvalidateRect(window, &calendar_rect_, FALSE);
    }
    const auto found = key.empty() ? daily_map_.end() : daily_map_.find(key);
    if (found == daily_map_.end()) {
        HideTip();
        return;
    }
    int year = 0;
    int month = 0;
    int day = 0;
    ParseDayKey(key, year, month, day);
    const auto title = std::to_wstring(year) + L"/" + (month < 10 ? L"0" : L"") + std::to_wstring(month) +
                       L"/" + (day < 10 ? L"0" : L"") + std::to_wstring(day) + L" " +
                       kWeekdayNames[static_cast<std::size_t>(MondayBasedWeekday(year, month, day))];
    POINT screen = client_point;
    ClientToScreen(window, &screen);
    ShowTip(DetailText(title, found->second), screen);
}

void HistoryWindow::SetHotRow(int row, POINT screen_point) {
    if (row != hot_row_) {
        const int previous = hot_row_;
        hot_row_ = row;
        if (previous >= 0) {
            ListView_RedrawItems(list_, previous, previous);
        }
        if (row >= 0) {
            ListView_RedrawItems(list_, row, row);
        }
    }
    if (row >= 0 && static_cast<std::size_t>(row) < rows_.size()) {
        const auto& usage = rows_[static_cast<std::size_t>(row)];
        ShowTip(DetailText(usage.label, usage.by_source), screen_point);
    } else {
        HideTip();
    }
}

void HistoryWindow::ShowTip(const std::wstring& text, POINT screen_point) {
    if (tip_ == nullptr) {
        return;
    }
    TTTOOLINFOW tool{sizeof(tool)};
    tool.hwnd = window_.load();
    tool.uId = 1;
    tool.lpszText = const_cast<wchar_t*>(text.c_str());
    SendMessageW(tip_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&tool));
    SendMessageW(tip_, TTM_TRACKPOSITION, 0,
                 MAKELPARAM(screen_point.x + Scale(14), screen_point.y + Scale(18)));
    if (!tip_visible_) {
        SendMessageW(tip_, TTM_TRACKACTIVATE, TRUE, reinterpret_cast<LPARAM>(&tool));
        tip_visible_ = true;
    }
}

void HistoryWindow::HideTip() {
    if (tip_ == nullptr || !tip_visible_) {
        return;
    }
    TTTOOLINFOW tool{sizeof(tool)};
    tool.hwnd = window_.load();
    tool.uId = 1;
    SendMessageW(tip_, TTM_TRACKACTIVATE, FALSE, reinterpret_cast<LPARAM>(&tool));
    tip_visible_ = false;
}

void HistoryWindow::SavePreference(std::string_view key, int value) const {
    try {
        preference_writer_(key, value);
    } catch (...) {
        // 统计刷新持有写事务时保留当前会话设置，下次交互再尝试持久化。
    }
}

int HistoryWindow::Scale(int value) const {
    return MulDiv(value, dpi_, 96);
}

float HistoryWindow::Scale(float value) const {
    return value * static_cast<float>(dpi_) / 96.0f;
}

} // namespace token_usage
