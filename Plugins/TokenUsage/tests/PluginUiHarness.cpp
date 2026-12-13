#include "PluginInterface.h"

#include <windows.h>
#include <commctrl.h>

#include <array>
#include <cwchar>
#include <filesystem>
#include <string>
#include <vector>

namespace {

using GetPluginInstance = ITMPlugin* (*)();

constexpr int kHistoryTabId = 100;
constexpr int kAgentButtonId = 102;
constexpr int kFirstAgentCommand = 200;

struct WindowSearch {
    DWORD process_id{};
    HWND window{};
};

BOOL CALLBACK FindHistoryWindow(HWND window, LPARAM parameter) {
    auto* search = reinterpret_cast<WindowSearch*>(parameter);
    DWORD process_id = 0;
    GetWindowThreadProcessId(window, &process_id);
    if (process_id != search->process_id) {
        return TRUE;
    }
    wchar_t class_name[128]{};
    GetClassNameW(window, class_name, static_cast<int>(std::size(class_name)));
    if (wcscmp(class_name, L"TrafficMonitorTokenUsageHistoryWindow") == 0) {
        search->window = window;
        return FALSE;
    }
    return TRUE;
}

HWND FindOwnHistoryWindow() {
    WindowSearch search{GetCurrentProcessId(), nullptr};
    EnumWindows(FindHistoryWindow, reinterpret_cast<LPARAM>(&search));
    return search.window;
}

void ConfigureIsolatedDataDirectory(const std::filesystem::path& executable) {
    wchar_t local_app_data[32'768]{};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app_data,
                                                  static_cast<DWORD>(std::size(local_app_data)));
    if (length == 0 || length >= std::size(local_app_data)) {
        return;
    }

    const auto source = std::filesystem::path(local_app_data) /
                        L"TrafficMonitorTokenUsage" / L"usage-cache.db";
    const auto isolated_root = executable.parent_path() / L"ui-harness-local-app-data";
    const auto isolated_data = isolated_root / L"TrafficMonitorTokenUsage";
    std::error_code error;
    std::filesystem::create_directories(isolated_data, error);
    if (!error && std::filesystem::exists(source)) {
        std::filesystem::copy_file(source, isolated_data / L"usage-cache.db",
                                   std::filesystem::copy_options::overwrite_existing, error);
    }
    SetEnvironmentVariableW(L"LOCALAPPDATA", isolated_root.c_str());
}

void SetAgentSelection(HWND window, int desired_mask) {
    const auto button = GetDlgItem(window, kAgentButtonId);
    int current_mask = static_cast<int>(GetWindowLongPtrW(button, GWLP_USERDATA));
    if (current_mask == 0) {
        wchar_t text[256]{};
        GetWindowTextW(button, text, static_cast<int>(std::size(text)));
        const std::wstring current = text;
        current_mask = (current.find(L"Codex") != std::wstring::npos ? 0b001 : 0) |
                       (current.find(L"Claude Code") != std::wstring::npos ? 0b010 : 0) |
                       (current.find(L"OpenCode") != std::wstring::npos ? 0b100 : 0);
    }

    // 先补齐目标项，再移除多余项，避免短暂产生空选择。
    for (std::size_t index = 0; index < 3; ++index) {
        if ((desired_mask & (1 << index)) != 0 && (current_mask & (1 << index)) == 0) {
            SendMessageW(window, WM_COMMAND,
                         MAKEWPARAM(kFirstAgentCommand + static_cast<int>(index), 0), 0);
        }
    }
    current_mask = static_cast<int>(GetWindowLongPtrW(button, GWLP_USERDATA));
    for (std::size_t index = 0; index < 3; ++index) {
        if ((desired_mask & (1 << index)) == 0 && (current_mask & (1 << index)) != 0) {
            SendMessageW(window, WM_COMMAND,
                         MAKEWPARAM(kFirstAgentCommand + static_cast<int>(index), 0), 0);
        }
    }
}

bool SaveWindowBitmap(HWND window, const std::filesystem::path& path) {
    RECT rect{};
    if (!GetWindowRect(window, &rect)) {
        return false;
    }
    const int width = static_cast<int>(rect.right - rect.left);
    const int height = static_cast<int>(rect.bottom - rect.top);
    const auto screen = GetDC(nullptr);
    const auto memory = CreateCompatibleDC(screen);
    const auto bitmap = CreateCompatibleBitmap(screen, width, height);
    const auto old_bitmap = SelectObject(memory, bitmap);
    const bool rendered = PrintWindow(window, memory, PW_RENDERFULLCONTENT) != FALSE;

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    std::vector<unsigned char> pixels(static_cast<std::size_t>(width) * height * 4);
    const bool copied = GetDIBits(memory, bitmap, 0, static_cast<UINT>(height), pixels.data(),
                                 &info, DIB_RGB_COLORS) != 0;

    BITMAPFILEHEADER file_header{};
    file_header.bfType = 0x4D42;
    file_header.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    file_header.bfSize = file_header.bfOffBits + static_cast<DWORD>(pixels.size());
    const auto file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
    bool written = false;
    if (file != INVALID_HANDLE_VALUE && rendered && copied) {
        DWORD count = 0;
        written = WriteFile(file, &file_header, sizeof(file_header), &count, nullptr) != FALSE;
        written = written && WriteFile(file, &info.bmiHeader, sizeof(info.bmiHeader), &count, nullptr) != FALSE;
        written = written && WriteFile(file, pixels.data(), static_cast<DWORD>(pixels.size()),
                                       &count, nullptr) != FALSE;
        CloseHandle(file);
    } else if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
    }
    SelectObject(memory, old_bitmap);
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    return written;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR command_line, int) {
    const bool show_calendar = wcsstr(command_line, L"--calendar") != nullptr;
    const bool add_claude = wcsstr(command_line, L"--add-claude") != nullptr;
    const bool all_agents = wcsstr(command_line, L"--all-agents") != nullptr;
    const bool hold_window = wcsstr(command_line, L"--hold") != nullptr;
    wchar_t executable[MAX_PATH]{};
    GetModuleFileNameW(nullptr, executable, MAX_PATH);
    const auto executable_path = std::filesystem::path(executable);
    ConfigureIsolatedDataDirectory(executable_path);
    auto plugin_path = executable_path.parent_path() /
                       L"TrafficMonitorTokenUsage.dll";
    const auto module = LoadLibraryW(plugin_path.c_str());
    if (module == nullptr) {
        return 1;
    }
    const auto factory = reinterpret_cast<GetPluginInstance>(
        GetProcAddress(module, "TMPluginGetInstance"));
    if (factory == nullptr) {
        FreeLibrary(module);
        return 2;
    }
    auto* plugin = factory();
    plugin->DataRequired();
    plugin->OnPluginCommand(0, nullptr, nullptr);

    const auto deadline = GetTickCount64() + (hold_window ? 300'000 : 120'000);
    ULONGLONG capture_after = 0;
    bool window_seen = false;
    bool configured = false;
    bool captured = false;
    int original_tab = 0;
    while (GetTickCount64() < deadline) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) {
                break;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        const auto window = FindOwnHistoryWindow();
        window_seen = window_seen || window != nullptr;
        if (window != nullptr && !configured) {
            const auto tab = GetDlgItem(window, kHistoryTabId);
            original_tab = TabCtrl_GetCurSel(tab);
            const int target_tab = show_calendar ? 1 : 0;
            if (original_tab != target_tab) {
                TabCtrl_SetCurSel(tab, target_tab);
                NMHDR notification{};
                notification.hwndFrom = tab;
                notification.idFrom = kHistoryTabId;
                notification.code = TCN_SELCHANGE;
                SendMessageW(window, WM_NOTIFY, kHistoryTabId,
                             reinterpret_cast<LPARAM>(&notification));
            }
            const int desired_agent_mask = all_agents ? 0b111 : (add_claude ? 0b011 : 0b001);
            SetAgentSelection(window, desired_agent_mask);
            configured = true;
            capture_after = GetTickCount64() + 1'500;
        }
        if (window != nullptr && !hold_window && !captured && GetTickCount64() >= capture_after) {
            const auto filename = show_calendar
                                      ? (all_agents ? L"history-window-calendar-all-agents.bmp"
                                                    : L"history-window-calendar.bmp")
                                      : (all_agents ? L"history-window-all-agents.bmp"
                                                    : (add_claude ? L"history-window-multi-agent.bmp"
                                                                  : L"history-window.bmp"));
            const auto output = std::filesystem::path(executable).parent_path() / filename;
            captured = SaveWindowBitmap(window, output);
            if (original_tab != (show_calendar ? 1 : 0)) {
                const auto tab = GetDlgItem(window, kHistoryTabId);
                TabCtrl_SetCurSel(tab, original_tab);
                NMHDR notification{};
                notification.hwndFrom = tab;
                notification.idFrom = kHistoryTabId;
                notification.code = TCN_SELCHANGE;
                SendMessageW(window, WM_NOTIFY, kHistoryTabId,
                             reinterpret_cast<LPARAM>(&notification));
            }
            PostMessageW(window, WM_CLOSE, 0, 0);
        }
        if (window_seen && window == nullptr) {
            break;
        }
        Sleep(10);
    }
    FreeLibrary(module);
    return 0;
}
