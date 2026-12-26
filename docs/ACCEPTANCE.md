# 真机验收指南

当前架构：C# WinUI 3 主程序 + C++ daemon。验收脚本为 `scripts/acceptance/Acceptance-WinUI.ps1`，输出 Markdown + JSON 两份报告到 `artifacts\acceptance-winui\<时间戳>\`。

## 1. 运行方式

```powershell
# 完整验收（含 3 张页面截图）
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\acceptance\Acceptance-WinUI.ps1

# 跳过截图，只做产物 + 启动 + IPC 数据面
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\acceptance\Acceptance-WinUI.ps1 -SkipScreenshots

# 自定义主程序路径与报告目录
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\acceptance\Acceptance-WinUI.ps1 `
    -ExePath "E:\path\to\release\PlugOrbit.exe" `
    -ReportDir "E:\path\to\report"
```

前置条件：已完成 `build-all.bat`；PowerShell 5.1 即可；截图由 `Capture-Ui.ps1` 完成，不依赖 Python。

## 2. 验收覆盖

| 类别 | 检查项 |
| --- | --- |
| 产物 | `PlugOrbit.exe` / `.Daemon.exe` / `.ico` / `.pri` / `rules.default.json` |
| 启动 | 主程序进程存活、daemon 自动唤起、IPC ping/pong、多客户端连接 |
| IPC 数据 | `device.get_list`、`rule.create/get_list/delete` 落盘回读、`settings.get/update` 往返、`log.get`、`device.rescan` |
| UI 渲染 | `OverviewPage`、`DevicePage`、内嵌 `RuleEditorPage/启动程序` 截图非空 |
| 隔离 | 全部通过 `HL_CONFIG_DIR` 写入临时档案，不碰用户真实配置 |

脚本结束时自动关闭本次启动的 UI / daemon 进程，并恢复 `HL_CONFIG_DIR`。任一断言失败退出码为 1，可直接用于 CI。

## 3. 报告解读

- `acceptance-winui.md`：人读版，含结论行 `通过 N / 共 M` 与逐项表格。
- `acceptance-winui.json`：机读版，每项含 `Name` / `Passed` / `Detail` / `Category`。

> 构建后置的轻量冒烟（不含数据面与截图）由 `build-all.bat` 自动执行，见 [`docs/BUILD.md`](BUILD.md)。

## 4. 试运行与设备分组专项验收

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\acceptance\Verify-DryRun.ps1
```

该脚本在隔离配置目录单独启动 daemon，不注入任何替身对象，直接发送真实协议帧，覆盖：

| 类别 | 检查项 |
| --- | --- |
| 连接 | daemon 存活、命名管道连通、`system.ping` → `system.pong` |
| 分组元数据 | `device.set_meta` / `get_meta` 往返、删除后为空、落盘含 `device_meta` |
| 试运行 | 草稿规则只返回 1 条、`dry_run=true`、不修改规则状态 |
| 条件解释 | 逐节点 `met` / `detail`，分组名可见，空分组不误触发 |
| 全量报告 | 每条规则都含条件、动作、延迟与中文动作解释 |

当前共 18 条断言；任一失败退出码为 1。
