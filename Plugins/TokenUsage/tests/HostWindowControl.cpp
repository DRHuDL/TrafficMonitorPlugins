#include <windows.h>
#include <restartmanager.h>

#include <cwchar>
#include <filesystem>
#include <iostream>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct WindowEnumerationContext {
    DWORD expected_process_id{};
    std::set<HWND> windows;
};

BOOL CALLBACK CollectProcessWindow(HWND window, LPARAM parameter) {
    auto* context = reinterpret_cast<WindowEnumerationContext*>(parameter);
    DWORD process_id = 0;
    GetWindowThreadProcessId(window, &process_id);
    if (process_id == context->expected_process_id) {
        context->windows.insert(window);
    }
    return TRUE;
}

int ListProcessWindows(DWORD expected_process_id) {
    WindowEnumerationContext context{expected_process_id};
    EnumWindows(CollectProcessWindow, reinterpret_cast<LPARAM>(&context));
    EnumChildWindows(GetDesktopWindow(), CollectProcessWindow,
                     reinterpret_cast<LPARAM>(&context));

    for (const auto window : context.windows) {
        RECT rect{};
        GetWindowRect(window, &rect);
        wchar_t class_name[256]{};
        wchar_t title[512]{};
        GetClassNameW(window, class_name, static_cast<int>(std::size(class_name)));
        GetWindowTextW(window, title, static_cast<int>(std::size(title)));
        std::wcout << L"window=0x" << std::hex
                   << reinterpret_cast<std::uintptr_t>(window) << std::dec
                   << L" parent=0x" << std::hex
                   << reinterpret_cast<std::uintptr_t>(GetParent(window)) << std::dec
                   << L" visible=" << IsWindowVisible(window)
                   << L" rect=" << rect.left << L',' << rect.top << L',' << rect.right
                   << L',' << rect.bottom << L" class=" << class_name
                   << L" title=" << title << L'\n';
    }
    return context.windows.empty() ? 1 : 0;
}

int ShutdownWithRestartManager(DWORD expected_process_id,
                               const std::filesystem::path& resource_path) {
    DWORD session = 0;
    WCHAR session_key[CCH_RM_SESSION_KEY + 1]{};
    auto result = RmStartSession(&session, 0, session_key);
    if (result != ERROR_SUCCESS) {
        std::wcerr << L"RmStartSession failed: " << result << L'\n';
        return 5;
    }

    const auto path = resource_path.wstring();
    LPCWSTR resources[] = {path.c_str()};
    result = RmRegisterResources(session, 1, resources, 0, nullptr, 0, nullptr);
    if (result != ERROR_SUCCESS) {
        std::wcerr << L"RmRegisterResources failed: " << result << L'\n';
        RmEndSession(session);
        return 5;
    }

    UINT required = 0;
    UINT count = 0;
    DWORD reboot_reasons = 0;
    result = RmGetList(session, &required, &count, nullptr, &reboot_reasons);
    std::vector<RM_PROCESS_INFO> processes;
    if (result == ERROR_MORE_DATA) {
        processes.resize(required);
        count = required;
        result = RmGetList(session, &required, &count, processes.data(), &reboot_reasons);
    }
    if (result != ERROR_SUCCESS) {
        std::wcerr << L"RmGetList failed: " << result << L'\n';
        RmEndSession(session);
        return 5;
    }

    bool found_expected_process = false;
    for (UINT index = 0; index < count; ++index) {
        const auto process_id = processes[index].Process.dwProcessId;
        std::wcout << L"resource-user=" << process_id << L" app="
                   << processes[index].strAppName << L'\n';
        if (process_id == expected_process_id) {
            found_expected_process = true;
        } else {
            std::wcerr << L"Refusing to close an unexpected resource user\n";
            RmEndSession(session);
            return 6;
        }
    }
    if (!found_expected_process) {
        std::wcerr << L"Expected TrafficMonitor process does not use the resource\n";
        RmEndSession(session);
        return 3;
    }

    result = RmShutdown(session, 0, nullptr);
    RmEndSession(session);
    if (result != ERROR_SUCCESS) {
        std::wcerr << L"RmShutdown failed: " << result << L'\n';
        return 7;
    }
    std::wcout << L"restart-manager-close=requested\n";
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 2 || argc > 4) {
        std::wcerr << L"Usage: HostWindowControl <expected-pid> [--close | "
                      L"--restart-manager-close <resource-path>]\n";
        return 2;
    }

    const auto expected_process_id = static_cast<DWORD>(std::wcstoul(argv[1], nullptr, 10));
    if (argc == 3 && std::wstring_view(argv[2]) == L"--list-windows") {
        return ListProcessWindows(expected_process_id);
    }
    if (argc == 4 && std::wstring_view(argv[2]) == L"--restart-manager-close") {
        return ShutdownWithRestartManager(expected_process_id, argv[3]);
    }
    const auto window = FindWindowW(L"TrafficMonitor_r7XZaS4p", nullptr);
    if (window == nullptr) {
        std::wcerr << L"TrafficMonitor window not found\n";
        return 1;
    }

    DWORD process_id = 0;
    GetWindowThreadProcessId(window, &process_id);
    std::wcout << L"window=0x" << std::hex << reinterpret_cast<std::uintptr_t>(window) << std::dec
               << L"\npid=" << process_id << L"\nvisible=" << IsWindowVisible(window) << L'\n';
    if (process_id != expected_process_id) {
        std::wcerr << L"TrafficMonitor PID changed\n";
        return 3;
    }
    if (argc == 2) {
        return 0;
    }
    if (std::wstring_view(argv[2]) != L"--close") {
        std::wcerr << L"Unknown action\n";
        return 2;
    }

    DWORD_PTR result = 0;
    SetLastError(ERROR_SUCCESS);
    if (SendMessageTimeoutW(window, WM_CLOSE, 0, 0, SMTO_ABORTIFHUNG, 5000, &result) == 0) {
        std::wcerr << L"WM_CLOSE failed: " << GetLastError() << L'\n';
        return 4;
    }
    std::wcout << L"close=sent\n";
    return 0;
}
