#include "HistoryWindow.h"

#include "AgentSelection.h"
#include "HistoryLayout.h"
#include "Resource.h"
#include "Utils.h"

#include <dwmapi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cwchar>
#include <map>

namespace token_usage {
namespace {

constexpr wchar_t kWindowClass[] = L"TrafficMonitorTokenUsageHistoryWindow";
constexpr UINT kDataChangedMessage = WM_APP + 42;
constexpr int kBaseWindowWidth = 480;
constexpr int kBaseWindowHeight = 384;
constexpr int kMinimumWindowWidth = 420;
constexpr int kMinimumWindowHeight = 330;
constexpr DWORD kImmersiveDarkModeAttribute = 20;

constexpr COLORREF kAccentColor = RGB(40, 127, 153);
constexpr COLORREF kAccentDarkColor = RGB(31, 105, 128);
constexpr COLORREF kPanelColor = RGB(247, 249, 250);
constexpr COLORREF kTrackColor = RGB(236, 240, 242);
constexpr COLORREF kGridColor = RGB(211, 218, 222);
constexpr COLORREF kHeatColor = RGB(35, 135, 166);
constexpr std::array<COLORREF, kSourceCount> kSourceColors{
    RGB(28, 134, 167),
    RGB(215, 147, 46),
    RGB(75, 155, 109),
};
constexpr std::array<const wchar_t*, kSourceCount> kSourceDisplayNames{
    L"Codex", L"Claude Code", L"OpenCode",
};
constexpr std::array<const wchar_t*, 4> kAggregationNames{
    L"日", L"周", L"月", L"年",
};

enum ControlId : int {
    IdTab = 100,
    IdAggregation = 101,
    IdAgent = 102,
    IdScale = 103,
    IdList = 104,
    IdPreviousMonth = 105,
    IdNextMonth = 106,
    IdRefresh = 107,
    IdClose = 108,
    IdAggregationDay = 110,
    IdAggregationWeek,
    IdAggregationMonth,
    IdAggregationYear,
    IdAgentCodex = 200,
    IdAgentClaude,
    IdAgentOpenCode,
};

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

std::wstring WindowText(HWND control) {
    const int length = GetWindowTextLengthW(control);
    std::wstring text(static_cast<std::size_t>(std::max(length, 0)) + 1, L'\0');
    GetWindowTextW(control, text.data(), static_cast<int>(text.size()));
    text.resize(static_cast<std::size_t>(std::max(length, 0)));
    return text;
}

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

double DisplayRatio(std::uint64_t value, std::uint64_t maximum, bool logarithmic) {
    if (value == 0 || maximum == 0) {
        return 0.0;
    }
    if (logarithmic) {
        return std::log1p(static_cast<double>(value)) / std::log1p(static_cast<double>(maximum));
    }
    return static_cast<double>(value) / static_cast<double>(maximum);
}

std::wstring DayKey(int year, int month, int day) {
    wchar_t buffer[16]{};
    swprintf_s(buffer, L"%04d-%02d-%02d", year, month, day);
    return buffer;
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
    scale_index_ = std::clamp(preference_reader_("history_scale", 0), 0, 1);
    const auto now = GetLocalDateTime(UtcNowMs());
    calendar_year_ = preference_reader_("calendar_year", now.year);
    calendar_month_ = preference_reader_("calendar_month", now.month);
    if (calendar_year_ < 1970 || calendar_year_ > 9999 || calendar_month_ < 1 ||
        calendar_month_ > 12) {
        calendar_year_ = now.year;
        calendar_month_ = now.month;
    }
}

HistoryWindow::~HistoryWindow() {
    if (font_ != nullptr) {
        DeleteObject(font_);
    }
    if (value_font_ != nullptr) {
        DeleteObject(value_font_);
    }
    if (calendar_font_ != nullptr) {
        DeleteObject(calendar_font_);
    }
}

void HistoryWindow::Show(HWND owner) {
    if (const auto existing = window_.load(); existing != nullptr) {
        ShowWindow(existing, SW_RESTORE);
        SetForegroundWindow(existing);
        return;
    }

    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_TAB_CLASSES | ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&controls);

    WNDCLASSEXW window_class{sizeof(window_class)};
    window_class.lpfnWndProc = WindowProc;
    window_class.hInstance = module_;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.hIcon = LoadIconW(module_, MAKEINTRESOURCEW(IDI_HISTORY_STATISTICS));
    window_class.hIconSm = window_class.hIcon;
    window_class.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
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
        WS_EX_CONTROLPARENT, kWindowClass, L"历史 Token 统计", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        x, y, width, height, owner, nullptr, module_, this);
    if (window != nullptr) {
        const BOOL dark_title = TRUE;
        DwmSetWindowAttribute(window, kImmersiveDarkModeAttribute, &dark_title,
                              sizeof(dark_title));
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

LRESULT HistoryWindow::HandleMessage(UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_CREATE:
        dpi_ = static_cast<int>(GetDpiForWindow(window_.load()));
        CreateControls();
        RefreshView();
        LayoutControls();
        return 0;
    case WM_SIZE:
        LayoutControls();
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
        SetWindowPos(window_.load(), nullptr, suggested->left, suggested->top,
                     suggested->right - suggested->left, suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        if (font_ != nullptr) {
            DeleteObject(font_);
        }
        if (value_font_ != nullptr) {
            DeleteObject(value_font_);
        }
        if (calendar_font_ != nullptr) {
            DeleteObject(calendar_font_);
        }
        font_ = CreateFontW(-MulDiv(9, dpi_, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        value_font_ = CreateFontW(-MulDiv(8, dpi_, 72), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        calendar_font_ = CreateFontW(-MulDiv(7, dpi_, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                     DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                     CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        for (const HWND control : {tab_, aggregation_label_, agent_label_, agent_button_, scale_label_,
                                   scale_combo_, list_, previous_month_, month_title_, next_month_,
                                   refresh_button_, close_button_, status_}) {
            ApplyFont(control);
        }
        for (const auto control : aggregation_buttons_) {
            ApplyFont(control);
        }
        LayoutControls();
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(wparam)) {
        case IdAggregationDay:
        case IdAggregationWeek:
        case IdAggregationMonth:
        case IdAggregationYear:
            aggregation_index_ = LOWORD(wparam) - IdAggregationDay;
            SavePreference("history_aggregation", aggregation_index_);
            for (const auto button : aggregation_buttons_) {
                InvalidateRect(button, nullptr, TRUE);
            }
            RefreshList();
            return 0;
        case IdAgent:
            if (HIWORD(wparam) == BN_CLICKED) {
                ShowAgentMenu();
            }
            return 0;
        case IdAgentCodex:
        case IdAgentClaude:
        case IdAgentOpenCode:
            ToggleAgent(static_cast<std::size_t>(LOWORD(wparam) - IdAgentCodex));
            return 0;
        case IdScale:
            if (HIWORD(wparam) == CBN_SELCHANGE) {
                scale_index_ = static_cast<int>(SendMessageW(scale_combo_, CB_GETCURSEL, 0, 0));
                SavePreference("history_scale", scale_index_);
                InvalidateRect(list_, nullptr, TRUE);
                InvalidateRect(window_.load(), &calendar_rect_, TRUE);
            }
            return 0;
        case IdPreviousMonth:
            ChangeMonth(-1);
            return 0;
        case IdNextMonth:
            ChangeMonth(1);
            return 0;
        case IdRefresh:
            refresh_action_();
            return 0;
        case IdClose:
            DestroyWindow(window_.load());
            return 0;
        default:
            break;
        }
        break;
    case WM_DRAWITEM:
        DrawOwnerControl(reinterpret_cast<const DRAWITEMSTRUCT*>(lparam));
        return TRUE;
    case WM_CTLCOLORSTATIC: {
        const auto control = reinterpret_cast<HWND>(lparam);
        if (control == aggregation_label_ || control == agent_label_ || control == scale_label_ ||
            control == month_title_ || control == status_) {
            const auto dc = reinterpret_cast<HDC>(wparam);
            SetBkMode(dc, TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
        }
        break;
    }
    case WM_NOTIFY: {
        const auto* header = reinterpret_cast<NMHDR*>(lparam);
        if (header->hwndFrom == tab_ && header->code == TCN_SELCHANGE) {
            SetView(TabCtrl_GetCurSel(tab_));
            return 0;
        }
        if (header->hwndFrom == list_ && header->code == NM_CUSTOMDRAW) {
            return DrawListItem(reinterpret_cast<NMLVCUSTOMDRAW*>(lparam));
        }
        break;
    }
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(window_.load(), &paint);
        if (tab_index_ == 0) {
            DrawSummary(dc);
        } else {
            DrawCalendar(dc);
        }
        EndPaint(window_.load(), &paint);
        return 0;
    }
    case kDataChangedMessage:
        RefreshView();
        return 0;
    case WM_CLOSE:
        DestroyWindow(window_.load());
        return 0;
    case WM_DESTROY:
        rows_.clear();
        snapshot_.reset();
        owner_ = nullptr;
        window_.store(nullptr);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window_.load(), message, wparam, lparam);
}

void HistoryWindow::CreateControls() {
    const auto parent = window_.load();
    font_ = CreateFontW(-MulDiv(9, dpi_, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    value_font_ = CreateFontW(-MulDiv(8, dpi_, 72), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    calendar_font_ = CreateFontW(-MulDiv(7, dpi_, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

    tab_ = CreateWindowExW(0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                           0, 0, 0, 0, parent, reinterpret_cast<HMENU>(IdTab), module_, nullptr);
    TCITEMW tab_item{TCIF_TEXT};
    tab_item.pszText = const_cast<wchar_t*>(L"列表视图");
    TabCtrl_InsertItem(tab_, 0, &tab_item);
    tab_item.pszText = const_cast<wchar_t*>(L"日历视图");
    TabCtrl_InsertItem(tab_, 1, &tab_item);
    TabCtrl_SetCurSel(tab_, tab_index_);

    aggregation_label_ = CreateWindowExW(0, L"STATIC", L"统计方式:",
                                         WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE,
                                         0, 0, 0, 0, parent, nullptr, module_, nullptr);
    for (std::size_t index = 0; index < aggregation_buttons_.size(); ++index) {
        aggregation_buttons_[index] = CreateWindowExW(
            0, L"BUTTON", kAggregationNames[index],
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 0, 0, parent,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(
                IdAggregationDay + static_cast<int>(index))), module_, nullptr);
    }

    agent_label_ = CreateWindowExW(0, L"STATIC", L"Agent:",
                                   WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE,
                                   0, 0, 0, 0, parent, nullptr, module_, nullptr);
    agent_button_ = CreateWindowExW(0, L"BUTTON", L"",
                                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                    0, 0, 0, 0, parent, reinterpret_cast<HMENU>(IdAgent),
                                    module_, nullptr);

    scale_label_ = CreateWindowExW(0, L"STATIC", L"图表比例:",
                                   WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE,
                                   0, 0, 0, 0, parent, nullptr, module_, nullptr);
    scale_combo_ = CreateWindowExW(0, WC_COMBOBOXW, L"",
                                   WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST,
                                   0, 0, 0, 0, parent, reinterpret_cast<HMENU>(IdScale), module_, nullptr);
    SendMessageW(scale_combo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"对数"));
    SendMessageW(scale_combo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"线性"));
    SendMessageW(scale_combo_, CB_SETCURSEL, scale_index_, 0);

    list_ = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL |
                                LVS_SHOWSELALWAYS,
                            0, 0, 0, 0, parent, reinterpret_cast<HMENU>(IdList), module_, nullptr);
    ListView_SetExtendedListViewStyle(list_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER |
                                                LVS_EX_LABELTIP);
    const std::array<const wchar_t*, HistoryColumnCount> columns{
        L"周期", L"Token 合计", L"构成与趋势",
    };
    for (int index = 0; index < static_cast<int>(columns.size()); ++index) {
        LVCOLUMNW column{LVCF_TEXT | LVCF_WIDTH | LVCF_FMT};
        column.pszText = const_cast<wchar_t*>(columns[static_cast<std::size_t>(index)]);
        column.cx = Scale(100);
        column.fmt = index == HistoryPeriodColumn || index == HistoryChartColumn
                         ? LVCFMT_LEFT
                         : LVCFMT_RIGHT;
        ListView_InsertColumn(list_, index, &column);
    }

    previous_month_ = CreateWindowExW(0, L"BUTTON", L"<", WS_CHILD | WS_TABSTOP,
                                      0, 0, 0, 0, parent, reinterpret_cast<HMENU>(IdPreviousMonth),
                                      module_, nullptr);
    month_title_ = CreateWindowExW(0, L"STATIC", L"",
                                    WS_CHILD | SS_CENTER | SS_CENTERIMAGE | SS_ENDELLIPSIS,
                                    0, 0, 0, 0, parent, nullptr, module_, nullptr);
    next_month_ = CreateWindowExW(0, L"BUTTON", L">", WS_CHILD | WS_TABSTOP,
                                  0, 0, 0, 0, parent, reinterpret_cast<HMENU>(IdNextMonth),
                                  module_, nullptr);
    refresh_button_ = CreateWindowExW(0, L"BUTTON", L"立即刷新",
                                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                      0, 0, 0, 0, parent, reinterpret_cast<HMENU>(IdRefresh),
                                      module_, nullptr);
    close_button_ = CreateWindowExW(0, L"BUTTON", L"关闭",
                                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                    0, 0, 0, 0, parent, reinterpret_cast<HMENU>(IdClose),
                                    module_, nullptr);
    status_ = CreateWindowExW(0, L"STATIC", L"",
                              WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE | SS_ENDELLIPSIS,
                              0, 0, 0, 0, parent, nullptr, module_, nullptr);

    for (const HWND control : {tab_, aggregation_label_, agent_label_, agent_button_, scale_label_,
                               scale_combo_, list_, previous_month_, month_title_, next_month_,
                               refresh_button_, close_button_, status_}) {
        ApplyFont(control);
    }
    for (const auto control : aggregation_buttons_) {
        ApplyFont(control);
    }
    UpdateAgentControls();
    SetView(tab_index_);
}

void HistoryWindow::LayoutControls() {
    const auto parent = window_.load();
    if (parent == nullptr || tab_ == nullptr) {
        return;
    }
    RECT client{};
    GetClientRect(parent, &client);
    const int client_right = static_cast<int>(client.right);
    const int client_bottom = static_cast<int>(client.bottom);
    const int margin = Scale(10);
    const int tab_height = Scale(29);
    const int control_height = Scale(25);
    const int row_gap = Scale(5);
    const int group_gap = Scale(11);
    const int label_gap = Scale(4);
    const int toolbar_y = margin + tab_height + Scale(7);
    const int second_row_y = toolbar_y + control_height + row_gap;

    const int aggregation_label_width = Scale(58);
    const int aggregation_segment_width = Scale(25);
    const int aggregation_width = aggregation_segment_width *
                                  static_cast<int>(aggregation_buttons_.size());
    const int agent_label_width = Scale(43);
    const int scale_label_width = Scale(62);
    const int scale_width = Scale(84);

    const int aggregation_x = margin + aggregation_label_width + label_gap;
    const int agent_x = aggregation_x + aggregation_width + group_gap;

    const int previous_width = Scale(32);
    const int month_gap = Scale(7);
    const int maximum_month_width = Scale(250);
    const int available_month_width =
        std::max(Scale(130), client_right - margin * 2 - previous_width * 2 - month_gap * 2);
    const int month_title_width = std::min(maximum_month_width, available_month_width);
    const int month_group_width = previous_width * 2 + month_gap * 2 + month_title_width;
    const int previous_x = std::max(margin, (client_right - month_group_width) / 2);
    const int month_title_x = previous_x + previous_width + month_gap;
    const int next_x = month_title_x + month_title_width + month_gap;

    int scale_x = margin;
    int scale_y = second_row_y;
    int visible_agent_x = agent_x;
    int visible_agent_y = toolbar_y;
    int visible_agent_width = std::max(
        Scale(100), client_right - margin - visible_agent_x - agent_label_width - label_gap);
    if (tab_index_ == 1) {
        visible_agent_x = margin;
        visible_agent_y = second_row_y;
        const int available_agent_width = client_right - margin * 2 - agent_label_width -
                                          label_gap - Scale(10) - scale_label_width -
                                          label_gap - scale_width;
        visible_agent_width = std::clamp(available_agent_width, Scale(120), Scale(205));
        scale_x = visible_agent_x + agent_label_width + label_gap + visible_agent_width + Scale(10);
    }

    const int footer_button_height = Scale(28);
    const int footer_button_width = Scale(82);
    const int footer_button_gap = Scale(8);
    const int footer_y = client_bottom - margin - footer_button_height;
    const int close_x = client_right - margin - footer_button_width;
    const int refresh_x = close_x - footer_button_gap - footer_button_width;
    const int content_bottom = footer_y - Scale(9);
    int content_y = second_row_y + control_height + Scale(8);
    if (tab_index_ == 0) {
        const int summary_height = Scale(36);
        summary_rect_ = RECT{margin, content_y, client_right - margin, content_y + summary_height};
        content_y = summary_rect_.bottom + Scale(6);
        calendar_rect_ = RECT{};
    } else {
        summary_rect_ = RECT{};
        calendar_rect_ = RECT{margin, content_y, client_right - margin, content_bottom};
    }

    MoveWindow(tab_, margin, margin, std::max(0, client_right - margin * 2), tab_height, TRUE);
    MoveWindow(aggregation_label_, margin, toolbar_y, aggregation_label_width,
               control_height, TRUE);
    for (std::size_t index = 0; index < aggregation_buttons_.size(); ++index) {
        MoveWindow(aggregation_buttons_[index],
                   aggregation_x + static_cast<int>(index) * aggregation_segment_width,
                   toolbar_y, aggregation_segment_width, control_height, TRUE);
    }
    MoveWindow(agent_label_, visible_agent_x, visible_agent_y, agent_label_width,
               control_height, TRUE);
    MoveWindow(agent_button_, visible_agent_x + agent_label_width + label_gap, visible_agent_y,
               visible_agent_width, control_height, TRUE);
    MoveWindow(scale_label_, scale_x, scale_y, scale_label_width, control_height, TRUE);
    MoveWindow(scale_combo_, scale_x + scale_label_width + label_gap, scale_y, scale_width,
               control_height, TRUE);

    MoveWindow(previous_month_, previous_x, toolbar_y, previous_width, control_height, TRUE);
    MoveWindow(month_title_, month_title_x, toolbar_y, month_title_width, control_height, TRUE);
    MoveWindow(next_month_, next_x, toolbar_y, previous_width, control_height, TRUE);

    MoveWindow(list_, margin, content_y, std::max(0, client_right - margin * 2),
               std::max(0, content_bottom - content_y), TRUE);
    MoveWindow(status_, margin, footer_y, std::max(0, refresh_x - margin - Scale(10)),
               footer_button_height, TRUE);
    MoveWindow(refresh_button_, refresh_x, footer_y, footer_button_width, footer_button_height, TRUE);
    MoveWindow(close_button_, close_x, footer_y, footer_button_width, footer_button_height, TRUE);

    LayoutListColumns();
    InvalidateRect(parent, &summary_rect_, TRUE);
    InvalidateRect(parent, &calendar_rect_, TRUE);
}

void HistoryWindow::LayoutListColumns() {
    if (list_ == nullptr) {
        return;
    }
    RECT list_client{};
    GetClientRect(list_, &list_client);
    const int available_width = std::max(0, static_cast<int>(list_client.right - list_client.left) - 1);
    const auto layout = CalculateHistoryColumnLayout(available_width, dpi_);
    for (int index = 0; index < HistoryColumnCount; ++index) {
        ListView_SetColumnWidth(list_, index, layout.widths[static_cast<std::size_t>(index)]);
    }
}

void HistoryWindow::ApplyFont(HWND control) const {
    if (control != nullptr && font_ != nullptr) {
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    }
}

void HistoryWindow::RefreshView() {
    snapshot_ = snapshot_provider_();
    RefreshList();
    RefreshCalendarTitle();
    if (snapshot_) {
        std::wstring status = snapshot_->refreshing ? L"正在刷新..." : L"更新于 " + FormatLocalTime(snapshot_->last_refresh_utc_ms);
        status += L"  ·  下次 " + NextAutoRefreshText(UtcNowMs());
        SetWindowTextW(status_, status.c_str());
    } else {
        SetWindowTextW(status_, L"尚无统计数据");
    }
    InvalidateRect(window_.load(), &summary_rect_, TRUE);
    InvalidateRect(window_.load(), &calendar_rect_, TRUE);
}

void HistoryWindow::RefreshList() {
    if (list_ == nullptr) {
        return;
    }
    ListView_DeleteAllItems(list_);
    rows_.clear();
    if (!snapshot_) {
        return;
    }
    rows_ = AggregateUsage(snapshot_->daily, static_cast<AggregationMode>(aggregation_index_));
    for (std::size_t index = 0; index < rows_.size(); ++index) {
        const auto& row = rows_[index];
        LVITEMW item{};
        item.mask = LVIF_TEXT | LVIF_PARAM;
        item.iItem = static_cast<int>(index);
        item.pszText = const_cast<wchar_t*>(row.label.c_str());
        item.lParam = static_cast<LPARAM>(index);
        const int inserted = ListView_InsertItem(list_, &item);
        auto total = FormatTokenExact(SelectedAgentTotal(row.by_source, agent_mask_));
        ListView_SetItemText(list_, inserted, HistoryAgentColumn, total.data());
    }
    LayoutListColumns();
    InvalidateRect(list_, nullptr, TRUE);
}

void HistoryWindow::RefreshCalendarTitle() {
    std::uint64_t total = 0;
    if (snapshot_) {
        wchar_t prefix[10]{};
        swprintf_s(prefix, L"%04d-%02d", calendar_year_, calendar_month_);
        for (const auto& day : snapshot_->daily) {
            if (day.local_day.starts_with(WideToUtf8(prefix))) {
                total = SaturatingAdd(total, SelectedAgentTotal(day.by_source, agent_mask_));
            }
        }
    }
    const auto title = std::to_wstring(calendar_year_) + L"年" + std::to_wstring(calendar_month_) +
                       L"月  ·  " + FormatTokenCompact(total) + L" Token";
    SetWindowTextW(month_title_, title.c_str());
}

void HistoryWindow::ShowAgentMenu() {
    if (agent_button_ == nullptr) {
        return;
    }
    const auto menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }

    static constexpr std::array<const wchar_t*, kSourceCount> names{
        L"Codex", L"Claude Code", L"OpenCode",
    };
    for (std::size_t index = 0; index < names.size(); ++index) {
        const UINT checked = (agent_mask_ & (1 << index)) != 0 ? MF_CHECKED : MF_UNCHECKED;
        AppendMenuW(menu, MF_STRING | checked, IdAgentCodex + static_cast<UINT>(index),
                    names[index]);
    }

    RECT button_rect{};
    GetWindowRect(agent_button_, &button_rect);
    SetForegroundWindow(window_.load());
    const int command = TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON |
                                                 TPM_RETURNCMD,
                                       button_rect.left, button_rect.bottom, 0, window_.load(), nullptr);
    DestroyMenu(menu);
    if (command >= IdAgentCodex && command <= IdAgentOpenCode) {
        ToggleAgent(static_cast<std::size_t>(command - IdAgentCodex));
    }
    PostMessageW(window_.load(), WM_NULL, 0, 0);
}

void HistoryWindow::ToggleAgent(std::size_t source_index) {
    if (source_index >= kSourceCount) {
        return;
    }
    const int next_mask = agent_mask_ ^ (1 << source_index);
    if ((next_mask & kAllAgentMask) == 0) {
        return;
    }
    agent_mask_ = NormalizeAgentMask(next_mask);
    SavePreference("history_agent_mask", agent_mask_);
    UpdateAgentControls();
    RefreshList();
    RefreshCalendarTitle();
    InvalidateRect(window_.load(), &summary_rect_, TRUE);
    InvalidateRect(window_.load(), &calendar_rect_, TRUE);
}

void HistoryWindow::UpdateAgentControls() {
    const auto selection = AgentSelectionSummary(agent_mask_);
    if (agent_button_ != nullptr) {
        SetWindowTextW(agent_button_, selection.c_str());
        SetWindowLongPtrW(agent_button_, GWLP_USERDATA, static_cast<LONG_PTR>(agent_mask_));
        InvalidateRect(agent_button_, nullptr, TRUE);
    }
}

void HistoryWindow::SetView(int tab_index) {
    tab_index_ = std::clamp(tab_index, 0, 1);
    if (tab_ != nullptr) {
        TabCtrl_SetCurSel(tab_, tab_index_);
    }
    const int list_show = tab_index_ == 0 ? SW_SHOW : SW_HIDE;
    const int calendar_show = tab_index_ == 1 ? SW_SHOW : SW_HIDE;
    ShowWindow(aggregation_label_, list_show);
    for (const auto button : aggregation_buttons_) {
        ShowWindow(button, list_show);
    }
    ShowWindow(agent_label_, SW_SHOW);
    ShowWindow(agent_button_, SW_SHOW);
    ShowWindow(scale_label_, SW_SHOW);
    ShowWindow(scale_combo_, SW_SHOW);
    ShowWindow(list_, list_show);
    ShowWindow(previous_month_, calendar_show);
    ShowWindow(month_title_, calendar_show);
    ShowWindow(next_month_, calendar_show);
    SavePreference("history_tab", tab_index_);
    LayoutControls();
    InvalidateRect(window_.load(), nullptr, TRUE);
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
    SavePreference("calendar_year", calendar_year_);
    SavePreference("calendar_month", calendar_month_);
    RefreshCalendarTitle();
    InvalidateRect(window_.load(), &calendar_rect_, TRUE);
}

void HistoryWindow::DrawSummary(HDC dc) {
    if (summary_rect_.right <= summary_rect_.left ||
        summary_rect_.bottom <= summary_rect_.top) {
        return;
    }

    FillSolid(dc, summary_rect_, kPanelColor);
    DrawBorder(dc, summary_rect_, kGridColor);
    SetBkMode(dc, TRANSPARENT);

    const auto today = snapshot_ == nullptr
                           ? 0
                           : SelectedAgentTotal(snapshot_->today_by_source, agent_mask_);
    const auto history = snapshot_ == nullptr
                             ? 0
                             : SelectedAgentTotal(snapshot_->history_by_source, agent_mask_);
    const int padding = Scale(8);
    const int kpi_width = Scale(92);
    const int label_height = Scale(13);
    const COLORREF secondary_text = RGB(96, 108, 117);

    const auto draw_kpi = [&](int left, const wchar_t* label, std::uint64_t value) {
        RECT label_rect{left + padding, summary_rect_.top + Scale(3),
                        left + kpi_width - padding, summary_rect_.top + Scale(3) + label_height};
        const auto old_font = SelectObject(dc, calendar_font_);
        SetTextColor(dc, secondary_text);
        DrawTextW(dc, label, -1, &label_rect, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);

        RECT value_rect{left + padding, summary_rect_.top + Scale(15),
                        left + kpi_width - padding, summary_rect_.bottom - Scale(2)};
        SelectObject(dc, value_font_);
        SetTextColor(dc, RGB(25, 33, 39));
        const auto value_text = FormatTokenCompact(value);
        DrawTextW(dc, value_text.c_str(), -1, &value_rect,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, old_font);
    };

    draw_kpi(summary_rect_.left, L"今日合计", today);
    draw_kpi(summary_rect_.left + kpi_width, L"历史累计", history);

    const auto separator_pen = CreatePen(PS_SOLID, 1, kGridColor);
    const auto old_pen = SelectObject(dc, separator_pen);
    for (const int x : {summary_rect_.left + kpi_width,
                        summary_rect_.left + kpi_width * 2}) {
        MoveToEx(dc, x, summary_rect_.top + Scale(5), nullptr);
        LineTo(dc, x, summary_rect_.bottom - Scale(5));
    }
    SelectObject(dc, old_pen);
    DeleteObject(separator_pen);

    const int legend_left = summary_rect_.left + kpi_width * 2 + padding;
    RECT legend_label{legend_left, summary_rect_.top + Scale(3),
                      summary_rect_.right - padding, summary_rect_.top + Scale(3) + label_height};
    const auto old_font = SelectObject(dc, calendar_font_);
    SetTextColor(dc, secondary_text);
    DrawTextW(dc, L"当前范围", -1, &legend_label,
              DT_RIGHT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);

    int legend_x = legend_left;
    const int legend_y = summary_rect_.top + Scale(22);
    SetTextColor(dc, RGB(68, 80, 88));
    for (std::size_t index = 0; index < kSourceCount; ++index) {
        if ((agent_mask_ & (1 << index)) == 0) {
            continue;
        }
        RECT swatch{legend_x, legend_y, legend_x + Scale(5), legend_y + Scale(5)};
        FillSolid(dc, swatch, kSourceColors[index]);
        legend_x = swatch.right + Scale(3);

        SIZE extent{};
        GetTextExtentPoint32W(dc, kSourceDisplayNames[index],
                              static_cast<int>(wcslen(kSourceDisplayNames[index])), &extent);
        RECT name_rect{legend_x, summary_rect_.top + Scale(16),
                       std::min(summary_rect_.right - padding, legend_x + extent.cx + Scale(2)),
                       summary_rect_.bottom - Scale(2)};
        DrawTextW(dc, kSourceDisplayNames[index], -1, &name_rect,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        legend_x += extent.cx + Scale(9);
        if (legend_x >= summary_rect_.right - padding) {
            break;
        }
    }
    SelectObject(dc, old_font);
}

void HistoryWindow::DrawOwnerControl(const DRAWITEMSTRUCT* draw_item) {
    if (draw_item == nullptr) {
        return;
    }
    if (draw_item->CtlID == IdAgent) {
        DrawAgentButton(draw_item);
        return;
    }
    if (draw_item->CtlID >= IdAggregationDay &&
        draw_item->CtlID <= IdAggregationYear) {
        DrawAggregationButton(draw_item,
                              static_cast<int>(draw_item->CtlID) - IdAggregationDay);
    }
}

void HistoryWindow::DrawAgentButton(const DRAWITEMSTRUCT* draw_item) {
    RECT rect = draw_item->rcItem;
    const bool pressed = (draw_item->itemState & ODS_SELECTED) != 0;
    FillSolid(draw_item->hDC, rect, pressed ? RGB(238, 244, 246) : RGB(255, 255, 255));
    DrawBorder(draw_item->hDC, rect,
               (draw_item->itemState & ODS_FOCUS) != 0 ? kAccentColor : RGB(184, 193, 198));
    SetBkMode(draw_item->hDC, TRANSPARENT);

    int x = rect.left + Scale(9);
    const int swatch_top = rect.top + (rect.bottom - rect.top - Scale(8)) / 2;
    for (std::size_t index = 0; index < kSourceCount; ++index) {
        if ((agent_mask_ & (1 << index)) == 0) {
            continue;
        }
        RECT swatch{x, swatch_top, x + Scale(5), swatch_top + Scale(8)};
        FillSolid(draw_item->hDC, swatch, kSourceColors[index]);
        x = swatch.right + Scale(2);
    }

    const int count = SelectedAgentCount(agent_mask_);
    RECT count_rect{rect.right - Scale(43), rect.top + Scale(4),
                    rect.right - Scale(23), rect.bottom - Scale(4)};
    FillSolid(draw_item->hDC, count_rect, RGB(228, 241, 245));
    SetTextColor(draw_item->hDC, kAccentDarkColor);
    const auto count_text = std::to_wstring(count);
    const auto old_font = SelectObject(draw_item->hDC, value_font_);
    DrawTextW(draw_item->hDC, count_text.c_str(), -1, &count_rect,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    RECT text_rect{x + Scale(4), rect.top + Scale(1), count_rect.left - Scale(5), rect.bottom - Scale(1)};
    SetTextColor(draw_item->hDC, RGB(30, 39, 45));
    SelectObject(draw_item->hDC, font_);
    const auto text = WindowText(agent_button_);
    DrawTextW(draw_item->hDC, text.c_str(), -1, &text_rect,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    const auto arrow_pen = CreatePen(PS_SOLID, Scale(1), RGB(65, 77, 84));
    const auto previous_pen = SelectObject(draw_item->hDC, arrow_pen);
    const int arrow_x = rect.right - Scale(13);
    const int arrow_y = rect.top + (rect.bottom - rect.top) / 2 - Scale(1);
    MoveToEx(draw_item->hDC, arrow_x - Scale(3), arrow_y, nullptr);
    LineTo(draw_item->hDC, arrow_x, arrow_y + Scale(3));
    LineTo(draw_item->hDC, arrow_x + Scale(3), arrow_y);
    SelectObject(draw_item->hDC, previous_pen);
    DeleteObject(arrow_pen);
    SelectObject(draw_item->hDC, old_font);

    if ((draw_item->itemState & ODS_FOCUS) != 0) {
        RECT focus = rect;
        InflateRect(&focus, -Scale(3), -Scale(3));
        DrawFocusRect(draw_item->hDC, &focus);
    }
}

void HistoryWindow::DrawAggregationButton(const DRAWITEMSTRUCT* draw_item, int index) {
    RECT rect = draw_item->rcItem;
    const bool active = index == aggregation_index_;
    const bool pressed = (draw_item->itemState & ODS_SELECTED) != 0;
    const COLORREF background = active
                                    ? (pressed ? kAccentDarkColor : kAccentColor)
                                    : (pressed ? RGB(241, 244, 245) : RGB(255, 255, 255));
    FillSolid(draw_item->hDC, rect, background);
    DrawBorder(draw_item->hDC, rect, RGB(184, 193, 198));
    SetBkMode(draw_item->hDC, TRANSPARENT);
    SetTextColor(draw_item->hDC, active ? RGB(255, 255, 255) : RGB(70, 80, 87));
    const auto old_font = SelectObject(draw_item->hDC, font_);
    const auto text = index >= 0 && index < static_cast<int>(kAggregationNames.size())
                          ? kAggregationNames[static_cast<std::size_t>(index)]
                          : L"";
    DrawTextW(draw_item->hDC, text, -1, &rect,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(draw_item->hDC, old_font);
    if ((draw_item->itemState & ODS_FOCUS) != 0) {
        InflateRect(&rect, -Scale(3), -Scale(3));
        DrawFocusRect(draw_item->hDC, &rect);
    }
}

void HistoryWindow::DrawCalendar(HDC dc) {
    if (calendar_rect_.right <= calendar_rect_.left || calendar_rect_.bottom <= calendar_rect_.top) {
        return;
    }
    FillSolid(dc, calendar_rect_, RGB(255, 255, 255));
    const auto old_font = SelectObject(dc, font_);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(60, 70, 77));

    const int header_height = Scale(24);
    const int cell_width = (calendar_rect_.right - calendar_rect_.left) / 7;
    static constexpr std::array<const wchar_t*, 7> weekdays{L"一", L"二", L"三", L"四", L"五", L"六", L"日"};
    RECT header_background{calendar_rect_.left, calendar_rect_.top,
                           calendar_rect_.right, calendar_rect_.top + header_height};
    FillSolid(dc, header_background, kPanelColor);
    for (int column = 0; column < 7; ++column) {
        RECT header{calendar_rect_.left + column * cell_width, calendar_rect_.top,
                    column == 6 ? calendar_rect_.right
                                : calendar_rect_.left + (column + 1) * cell_width,
                    calendar_rect_.top + header_height};
        DrawTextW(dc, weekdays[static_cast<std::size_t>(column)], -1, &header,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    RECT header_line{calendar_rect_.left, header_background.bottom - 1,
                     calendar_rect_.right, header_background.bottom};
    FillSolid(dc, header_line, kGridColor);

    std::map<std::wstring, std::array<std::uint64_t, kSourceCount>> daily;
    std::uint64_t maximum = 0;
    const auto month_prefix = DayKey(calendar_year_, calendar_month_, 1).substr(0, 7);
    if (snapshot_) {
        for (const auto& value : snapshot_->daily) {
            const auto key = Utf8ToWide(value.local_day);
            daily[key] = value.by_source;
            const auto selected_total = SelectedAgentTotal(value.by_source, agent_mask_);
            if (key.size() >= 7 && key.substr(0, 7) == month_prefix) {
                maximum = std::max(maximum, selected_total);
            }
        }
    }

    const int first_column = MondayBasedWeekday(calendar_year_, calendar_month_, 1);
    const int day_count = DaysInMonth(calendar_year_, calendar_month_);
    const int row_count = std::max(5, (first_column + day_count + 6) / 7);
    const int calendar_height = static_cast<int>(
        calendar_rect_.bottom - calendar_rect_.top - header_height);
    const int cell_height = std::max(1, calendar_height / row_count);
    const auto today = Utf8ToWide(LocalDayFromUtcMs(UtcNowMs()));
    const auto grid_brush = CreateSolidBrush(kGridColor);
    for (int position = 0; position < row_count * 7; ++position) {
        const int row = position / 7;
        const int column = position % 7;
        RECT cell{calendar_rect_.left + column * cell_width,
                  calendar_rect_.top + header_height + row * cell_height,
                  column == 6 ? calendar_rect_.right
                              : calendar_rect_.left + (column + 1) * cell_width,
                  row == row_count - 1
                      ? calendar_rect_.bottom
                      : calendar_rect_.top + header_height + (row + 1) * cell_height};
        const int day = position - first_column + 1;
        if (day < 1 || day > day_count) {
            FillSolid(dc, cell, RGB(248, 249, 250));
            FrameRect(dc, &cell, grid_brush);
            continue;
        }

        const auto key = DayKey(calendar_year_, calendar_month_, day);
        const std::array<std::uint64_t, kSourceCount> empty_values{};
        const auto& values = daily.contains(key) ? daily.at(key) : empty_values;
        const auto selected_total = SelectedAgentTotal(values, agent_mask_);
        const double ratio = DisplayRatio(selected_total, maximum, scale_index_ == 0);
        const COLORREF background = selected_total == 0
                                        ? RGB(248, 249, 250)
                                        : Blend(RGB(246, 250, 251), kHeatColor,
                                                0.08 + ratio * 0.24);
        FillSolid(dc, cell, background);
        FrameRect(dc, &cell, grid_brush);

        SelectObject(dc, calendar_font_);
        SetTextColor(dc, RGB(74, 88, 97));
        RECT day_rect{cell.left + Scale(4), cell.top + Scale(2), cell.right - Scale(4),
                      std::min(cell.bottom, cell.top + Scale(14))};
        const auto day_text = std::to_wstring(day);
        DrawTextW(dc, day_text.c_str(), -1, &day_rect, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);

        if (selected_total > 0) {
            SelectObject(dc, value_font_);
            SetTextColor(dc, RGB(25, 52, 62));
            auto token_text = FormatTokenCompact(selected_total);
            RECT token_rect{cell.left + Scale(4), cell.top + Scale(12),
                            cell.right - Scale(4), cell.bottom - Scale(6)};
            DrawTextW(dc, token_text.c_str(), -1, &token_rect,
                      DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

            RECT track{cell.left + Scale(4), cell.bottom - Scale(4),
                       cell.right - Scale(4), cell.bottom - Scale(2)};
            FillSolid(dc, track, Blend(background, RGB(255, 255, 255), 0.65));
            long double contribution_total = 0;
            for (std::size_t index = 0; index < kSourceCount; ++index) {
                if ((agent_mask_ & (1 << index)) != 0) {
                    contribution_total += static_cast<long double>(values[index]);
                }
            }
            int segment_left = track.left;
            long double cumulative = 0;
            for (std::size_t index = 0; index < kSourceCount && contribution_total > 0; ++index) {
                if ((agent_mask_ & (1 << index)) == 0 || values[index] == 0) {
                    continue;
                }
                cumulative += static_cast<long double>(values[index]);
                const int segment_right = track.left + static_cast<int>(
                    static_cast<long double>(track.right - track.left) * cumulative /
                    contribution_total);
                RECT segment{segment_left, track.top, std::max(segment_left + 1, segment_right),
                             track.bottom};
                segment.right = std::min(segment.right, track.right);
                FillSolid(dc, segment, kSourceColors[index]);
                segment_left = segment.right;
            }
        }
        if (key == today) {
            const auto pen = CreatePen(PS_SOLID, Scale(2), kAccentColor);
            const auto old_pen = SelectObject(dc, pen);
            const auto old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
            Rectangle(dc, cell.left + 1, cell.top + 1, cell.right - 1, cell.bottom - 1);
            SelectObject(dc, old_brush);
            SelectObject(dc, old_pen);
            DeleteObject(pen);
        }
    }
    DeleteObject(grid_brush);
    SelectObject(dc, old_font);
}

LRESULT HistoryWindow::DrawListItem(NMLVCUSTOMDRAW* custom_draw) {
    if (custom_draw->nmcd.dwDrawStage == CDDS_PREPAINT) {
        return CDRF_NOTIFYITEMDRAW;
    }
    if (custom_draw->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
        return CDRF_NOTIFYSUBITEMDRAW;
    }
    if (custom_draw->nmcd.dwDrawStage != (CDDS_ITEMPREPAINT | CDDS_SUBITEM) ||
        custom_draw->iSubItem != HistoryChartColumn) {
        return CDRF_DODEFAULT;
    }

    const auto row = static_cast<std::size_t>(custom_draw->nmcd.dwItemSpec);
    if (row >= rows_.size()) {
        return CDRF_DODEFAULT;
    }
    RECT rect{};
    ListView_GetSubItemRect(list_, static_cast<int>(row), HistoryChartColumn, LVIR_BOUNDS, &rect);
    const bool selected = ListView_GetItemState(list_, static_cast<int>(row), LVIS_SELECTED) != 0;
    const COLORREF background = GetSysColor(selected ? COLOR_HIGHLIGHT : COLOR_WINDOW);
    const auto background_brush = CreateSolidBrush(background);
    FillRect(custom_draw->nmcd.hdc, &rect, background_brush);
    DeleteObject(background_brush);

    std::uint64_t maximum = 0;
    for (const auto& value : rows_) {
        maximum = std::max(maximum, SelectedAgentTotal(value.by_source, agent_mask_));
    }
    const auto selected_total = SelectedAgentTotal(rows_[row].by_source, agent_mask_);
    const double ratio = DisplayRatio(selected_total, maximum, scale_index_ == 0);
    RECT track = rect;
    const int track_height = Scale(8);
    track.left += Scale(7);
    track.right -= Scale(7);
    track.top += std::max<LONG>(0, (track.bottom - track.top - track_height) / 2);
    track.bottom = std::min(rect.bottom, track.top + track_height);
    FillSolid(custom_draw->nmcd.hdc, track,
              selected ? Blend(background, RGB(255, 255, 255), 0.18) : kTrackColor);

    RECT bar = track;
    bar.right = bar.left + static_cast<int>((bar.right - bar.left) * ratio);
    if (bar.right > bar.left && selected_total > 0) {
        long double contribution_total = 0;
        for (std::size_t index = 0; index < kSourceCount; ++index) {
            if ((agent_mask_ & (1 << index)) != 0) {
                contribution_total += static_cast<long double>(rows_[row].by_source[index]);
            }
        }
        int segment_left = bar.left;
        long double cumulative = 0;
        for (std::size_t index = 0; index < kSourceCount && contribution_total > 0; ++index) {
            const auto value = rows_[row].by_source[index];
            if ((agent_mask_ & (1 << index)) == 0 || value == 0) {
                continue;
            }
            cumulative += static_cast<long double>(value);
            const int segment_right = bar.left + static_cast<int>(
                static_cast<long double>(bar.right - bar.left) * cumulative /
                contribution_total);
            RECT segment{segment_left, bar.top, std::max(segment_left + 1, segment_right),
                         bar.bottom};
            segment.right = std::min(segment.right, bar.right);
            FillSolid(custom_draw->nmcd.hdc, segment, kSourceColors[index]);
            segment_left = segment.right;
        }
    }
    return CDRF_SKIPDEFAULT;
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

} // namespace token_usage
