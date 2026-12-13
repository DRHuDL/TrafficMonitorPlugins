#include "RefreshService.h"
#include "Utils.h"

#include <iostream>

using namespace token_usage;

int wmain() {
    try {
        const auto paths = DiscoverParserPaths();
        RefreshService service;
        const auto slot = CurrentAutoRefreshSlot(UtcNowMs());
        const auto outcome = service.Refresh(paths, slot.key);
        const auto& snapshot = outcome.snapshot;

        std::wcout << L"数据库: " << service.DatabasePath().wstring() << L'\n';
        std::wcout << L"今日 Token: " << FormatTokenExact(snapshot.today_total) << L'\n';
        std::wcout << L"历史累计: " << FormatTokenExact(snapshot.history_total) << L'\n';
        std::wcout << L"下次自动刷新: " << snapshot.next_auto_refresh << L'\n';
        for (const auto& status : snapshot.sources) {
            std::wcout << Utf8ToWide(SourceName(status.source)) << L": "
                       << FormatTokenExact(snapshot.history_by_source[SourceIndex(status.source)])
                       << L" Token, " << status.event_count << L" 条记录, 路径 "
                       << status.path.wstring();
            if (!status.error.empty()) {
                std::wcout << L", 错误: " << status.error;
            }
            std::wcout << L'\n';
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "TokenUsageScanner failed: " << error.what() << '\n';
        return 1;
    }
}

