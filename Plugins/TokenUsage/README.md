# TrafficMonitor 大模型 Token 用量插件

- 日期：2026-07-24
- 执行者：Codex
- 目标宿主：TrafficMonitor 1.85.1 x64，插件 API 6
- 插件版本：1.3.0

这是一个独立的 TrafficMonitor 插件。运行时直接解析本机 Codex、Claude Code 和 Antigravity 使用记录，不执行或依赖 ccusage、Node.js，也不访问网络。

## 功能

- 任务栏项目：`今日 Token`、`历史累计 Token`。
- 任务栏标签：在`今日T: `、`累计T: `前保留六个空格，使第二、三列的可见间距与第一、二列一致。
- 历史窗口：默认约 `520x424` 逻辑尺寸并按显示器 DPI 缩放；配色跟随系统“应用模式”，浅色/深色各一套（含标题栏），切换系统主题后自动更新。
- 单行工具栏：视图切换（列表/日历）、统计粒度（日/周/月/年；日历视图换成月份导航）、Agent 筛选标签、刷新图标按钮。
- Agent 筛选：工具栏里的三个彩色标签，点击即可显示/隐藏，颜色同时充当图例；至少保留一个（关闭最后一个时标签会抖动提示），默认只显示 Codex。
- KPI 卡片：今日（附较昨日涨跌）、本月（随日历月份变化）、历史累计（附有数据的天数）。
- 列表：紧凑数值 + 多 Agent 堆叠趋势条，今日行高亮并带“今日”标记，周末弱化；趋势列表头可在 自适应 / 对数 / 线性 之间切换，默认“自适应”（以 95 分位封顶，超出的柱子末端带缺口，避免个别极值把其余柱子压成一条线）。
- 日历：默认打开当月，5 档热力，底部 Agent 构成条；悬停显示各 Agent 明细，点击格子在底栏展示当日明细；翻到非本月时底栏出现“回到本月”。
- 悬停提示：列表行和日历格悬停显示精确 Token 与各 Agent 占比。
- Agent 配色：Codex 为蓝色、Claude Code 为橙色、Antigravity 为绿色，筛选标签、趋势条和日历使用同一套颜色。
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
Antigravity: %ANTIGRAVITY_HOME%\conversations\*.db，默认 %USERPROFILE%\.gemini\antigravity
```

Codex 统计 `event_msg/token_count`：通过 `session_meta`、`forked_from_id`、`thread_spawn.parent_thread_id` 和原生 `task_started` 边界排除子 Agent 复制的父会话历史，再按 `total_token_usage` 的累计推进量计数；累计值未变化的重复上报不会再次计入。Claude Code 统计有效的 `message.usage` 和 advisor iteration；Antigravity 只读查询每个会话库的 `steps` 表：`metadata` 是 protobuf，字段 1 为创建时间，字段 9 为模型用量（2 输入、3 输出、5 缓存读取、7 消息 ID）。该格式没有公开文档，字段含义来自对本机数据的观察（输出的 9/10 拆分之和恒等于 3，已包含在输出内，不重复累加）；若 Antigravity 升级后字段变化，需要重新核对。父/子会话库会复制同一批历史消息，事件键只使用消息 ID，因此跨库不会重复计数。`ANTIGRAVITY_HOME` 是本插件自定义的覆盖项。损坏或未完成的日志行会被跳过，单个来源失败不会清空其他来源的已缓存数据。

本地索引位于：

```text
%LOCALAPPDATA%\TrafficMonitorTokenUsage\usage-cache.db
```

索引只保存 Token 数值、事件键、日期和来源状态。统计结果代表本机仍可发现或已导入的日志记录，不等同于供应商账单。

统计口径升级时插件会自动清空旧索引并重新扫描当前可发现的全部历史日志，避免旧版重复事件继续保留在日、周、月、年汇总中。

注意：如果原始日志已被清理，缓存里的历史是无法重建的，因此**新增数据来源不要升级索引版本**（`RefreshService.cpp` 的 `kIndexVersion`），只有统计口径变化导致旧数据失效时才可以。从 OpenCode 切换到 Antigravity 时旧的 OpenCode 记录会留在缓存里但不再显示。

## 构建与测试

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

工程使用 C++20、Unicode、`/MT`，最终 DLL 仅依赖 Windows 系统组件，包括 `winsqlite3.dll`。
