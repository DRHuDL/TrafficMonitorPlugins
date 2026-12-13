#include <windows.h>
#include <restartmanager.h>
#include <tlhelp32.h>

#include <cwchar>
#include <filesystem>
#include <iostream>
#include <vector>

namespace {

bool ProbeWithToolhelp(DWORD process_id, const std::wstring& module_name, DWORD& error) {
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32,
                                                   process_id);
    if (snapshot == INVALID_HANDLE_VALUE) {
        error = GetLastError();
        return false;
    }
    MODULEENTRY32W entry{sizeof(entry)};
    if (Module32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szModule, module_name.c_str()) == 0) {
                std::wcout << L"method=toolhelp\nmodule=" << entry.szModule << L"\npath="
                           << entry.szExePath << L'\n';
                CloseHandle(snapshot);
                error = ERROR_SUCCESS;
                return true;
            }
        } while (Module32NextW(snapshot, &entry));
    }
    error = ERROR_SUCCESS;
    CloseHandle(snapshot);
    return false;
}

int ProbeWithRestartManager(DWORD process_id, const std::filesystem::path& module_path) {
    DWORD session = 0;
    WCHAR session_key[CCH_RM_SESSION_KEY + 1]{};
    auto result = RmStartSession(&session, 0, session_key);
    if (result != ERROR_SUCCESS) {
        std::wcerr << L"RmStartSession failed: " << result << L'\n';
        return 3;
    }

    const auto path = module_path.wstring();
    LPCWSTR resources[] = {path.c_str()};
    result = RmRegisterResources(session, 1, resources, 0, nullptr, 0, nullptr);
    if (result != ERROR_SUCCESS) {
        std::wcerr << L"RmRegisterResources failed: " << result << L'\n';
        RmEndSession(session);
        return 3;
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
    RmEndSession(session);
    if (result != ERROR_SUCCESS) {
        std::wcerr << L"RmGetList failed: " << result << L'\n';
        return 3;
    }
    for (UINT index = 0; index < count; ++index) {
        if (processes[index].Process.dwProcessId == process_id) {
            std::wcout << L"method=restart-manager\nmodule=" << module_path.filename().wstring()
                       << L"\npath=" << module_path.wstring() << L"\npid=" << process_id << L'\n';
            return 0;
        }
    }
    return 1;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 3) {
        std::wcerr << L"Usage: ModuleProbe <pid> <module-path-or-name>\n";
        return 2;
    }
    const auto process_id = static_cast<DWORD>(std::wcstoul(argv[1], nullptr, 10));
    const std::filesystem::path module_path(argv[2]);
    DWORD toolhelp_error = ERROR_SUCCESS;
    if (ProbeWithToolhelp(process_id, module_path.filename().wstring(), toolhelp_error)) {
        return 0;
    }
    if (module_path.is_absolute() && std::filesystem::exists(module_path)) {
        const auto restart_manager_result = ProbeWithRestartManager(process_id, module_path);
        if (restart_manager_result == 0 || toolhelp_error == ERROR_SUCCESS) {
            return restart_manager_result;
        }
    }
    if (toolhelp_error != ERROR_SUCCESS) {
        std::wcerr << L"CreateToolhelp32Snapshot failed: " << toolhelp_error << L'\n';
        return 3;
    }
    return 1;
}
