# TrafficMonitor 大模型 Token 用量插件

- 日期：2026-07-24
- 执行者：Codex
- 目标宿主：TrafficMonitor 1.85.1 x64，插件 API 6
- 插件版本：1.3.0

这是一个独立的 TrafficMonitor 插件。运行时直接解析本机 Codex、Claude Code 和 OpenCode 使用记录，不执行或依赖 ccusage、Node.js，也不访问网络。

## 功能

- 任务栏项目：`今日 Token`、`历史累计 Token`。
- 任务栏标签：在`今日T: `、`累计T: `前保留六个空格，使第二、三列的可见间距与第一、二列一致。
- 历史窗口：使用与 TrafficMonitor 历史流量统计接近的 `480x384` 逻辑尺寸，并按当前显示器 DPI 缩放。
- Agent 筛选：默认显示 Codex，可勾选一个或多个 Agent；全选显示`全部 Agent`和数量，避免拼接名称截断。
- 数据优先视图：列表使用稳定的`Token 合计`列名、今日/历史摘要和多 Agent 堆叠趋势条；日历使用蓝色强度热力和底部 Agent 构成条。
- Agent 配色：Codex 为蓝色、Claude Code 为橙色、OpenCode 为绿色，列表摘要、趋势条和日历使用同一图例。
- Tooltip：以三行紧凑格式显示今日总量、历史累计、更新时间和下一次自动刷新时间，不插入空行；各 Agent 明细保留在`数据源状态`中。
- 自动刷新：按 Windows 本地时间在每个 `HH:00`、`HH:30` 刷新。
- 手动刷新：插件菜单或历史窗口中的 `立即刷新`；不会改变下一次自动刷新时间。
- 历史统计：日、ISO 周、月、年列表，以及月历热力图。
- 插件命令：`历史 Token 统计`、`立即刷新`、`数据源状态`。
- 双击任一 Token 显示项目可直接打开历史窗口。

## 安装与使用

构建产物：

```text
build\Release\TrafficMonitorTokenUsage.dll
```

复制 DLL 到 TrafficMonitor 的 `plugins` 目录并重启 TrafficMonitor。本机安装位置为：

```text
C:\Users\Admin\Desktop\TrafficMonitor\plugins\TrafficMonitorTokenUsage.dll
```

重启后，在 TrafficMonitor 的 `显示设置` 中启用 `今日 Token` 和 `历史累计 Token`。右键菜单中的 `大模型 Token 用量` 子菜单可打开历史统计、立即刷新或查看数据源状态。历史窗口中的 `Agent` 下拉菜单使用勾选项支持单选和多选，至少保留一个 Agent；筛选状态在列表和日历之间保持一致。

## 数据来源

```text
Codex:      %CODEX_HOME%\sessions、archived_sessions
Claude:     %CLAUDE_CONFIG_DIR%\projects 或 %USERPROFILE%\.claude\projects
OpenCode:   %OPENCODE_DATA_DIR%\opencode*.db，兼容旧 storage\message JSON
```

Codex 统计 `event_msg/token_count`：通过 `session_meta`、`forked_from_id`、`thread_spawn.parent_thread_id` 和原生 `task_started` 边界排除子 Agent 复制的父会话历史，再按 `total_token_usage` 的累计推进量计数；累计值未变化的重复上报不会再次计入。Claude Code 统计有效的 `message.usage` 和 advisor iteration；OpenCode 优先只读查询 SQLite。损坏或未完成的日志行会被跳过，单个来源失败不会清空其他来源的已缓存数据。

本地索引位于：

```text
%LOCALAPPDATA%\TrafficMonitorTokenUsage\usage-cache.db
```

索引只保存 Token 数值、事件键、日期和来源状态。统计结果代表本机仍可发现或已导入的日志记录，不等同于供应商账单。

统计口径升级时插件会自动清空旧索引并重新扫描当前可发现的全部历史日志，避免旧版重复事件继续保留在日、周、月、年汇总中。

## 构建与测试

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

工程使用 C++20、Unicode、`/MT`，最终 DLL 仅依赖 Windows 系统组件，包括 `winsqlite3.dll`。
