#include "PluginInterface.h"

#include <windows.h>

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

using GetPluginInstance = ITMPlugin* (*)();

void Require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) {
        std::cerr << "Usage: TokenUsagePluginSmoke <plugin.dll>\n";
        return 2;
    }
    const auto module = LoadLibraryW(argv[1]);
    if (module == nullptr) {
        std::cerr << "LoadLibrary failed: " << GetLastError() << '\n';
        return 1;
    }
    try {
        const auto factory = reinterpret_cast<GetPluginInstance>(
            GetProcAddress(module, "TMPluginGetInstance"));
        Require(factory != nullptr, "TMPluginGetInstance export missing");
        auto* plugin = factory();
        Require(plugin != nullptr, "plugin instance missing");
        Require(plugin->GetAPIVersion() == 6, "unexpected plugin API version");
        Require(plugin->GetItem(0) != nullptr && plugin->GetItem(1) != nullptr,
                "display items missing");
        Require(plugin->GetItem(2) == nullptr, "display item bounds failed");
        Require(std::wstring(plugin->GetItem(0)->GetItemLableText()) == L"      今日T: " &&
                    std::wstring(plugin->GetItem(1)->GetItemLableText()) == L"      累计T: ",
                "taskbar label spacing is inconsistent");
        Require(plugin->GetCommandCount() == 3, "plugin commands missing");
        Require(plugin->GetInfo(ITMPlugin::TMI_NAME)[0] != L'\0', "plugin name missing");
        Require(std::wstring(plugin->GetInfo(ITMPlugin::TMI_VERSION)) == L"1.3.0",
                "unexpected plugin version");
        const std::wstring initial_tooltip = plugin->GetTooltipInfo();
        Require(!initial_tooltip.empty(), "tooltip missing");
        Require(initial_tooltip.find(L"\n\n") == std::wstring::npos,
                "initial tooltip contains a blank line");
        plugin->DataRequired();
        const std::wstring tooltip = plugin->GetTooltipInfo();
        Require(tooltip.find(L"大模型 Token 用量\n今日 ") != std::wstring::npos,
                "tooltip summary is not compact");
        Require(tooltip.find(L"\n\n") == std::wstring::npos,
                "tooltip contains a blank line");
        Require(std::count(tooltip.begin(), tooltip.end(), L'\n') == 2 &&
                    tooltip.back() != L'\n',
                "tooltip is not exactly three non-empty lines");
        Require(tooltip.find(L"Codex 今日") == std::wstring::npos &&
                    tooltip.find(L"Claude Code 今日") == std::wstring::npos &&
                    tooltip.find(L"Antigravity 今日") == std::wstring::npos,
                "tooltip still contains source daily details");
        Sleep(250);
        Require(plugin->GetItem(0)->GetItemValueText() != nullptr, "today value missing");
        Require(plugin->GetItem(1)->GetItemValueText() != nullptr, "history value missing");
        std::cout << "TokenUsagePluginSmoke: PASS\n";
        FreeLibrary(module);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "TokenUsagePluginSmoke: FAIL: " << error.what() << '\n';
        FreeLibrary(module);
        return 1;
    }
}
