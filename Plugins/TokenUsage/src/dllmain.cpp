#include "TokenUsagePlugin.h"

#include <windows.h>

namespace {

HINSTANCE g_module{};

} // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;
        DisableThreadLibraryCalls(module);
    }
    return TRUE;
}

extern "C" __declspec(dllexport) ITMPlugin* TMPluginGetInstance() {
    static auto* plugin = new token_usage::TokenUsagePlugin(g_module);
    return plugin;
}
