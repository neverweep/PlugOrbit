<#
.SYNOPSIS
    WinUI 3 主程序 + C++ daemon 架构的真机验收脚本。
.DESCRIPTION
    使用隔离配置目录启动当前版本，通过命名管道 IPC 验证 daemon 数据面，
    并用 Capture-Ui.ps1 验证页面可渲染。输出 Markdown + JSON 报告。
    试运行与设备分组的专项断言见 Verify-DryRun.ps1。
#>
[CmdletBinding()]
param(
    [string]$ExePath = '',
    [string]$ReportDir = '',
    [switch]$SkipScreenshots,
    [int]$WaitSeconds = 15
)

$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch { }

$scriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent (Split-Path -Parent $scriptRoot)

if (-not $ExePath) { $ExePath = Join-Path $root 'release\PlugOrbit.exe' }
$ExePath = [System.IO.Path]::GetFullPath($ExePath)
if (-not (Test-Path $ExePath)) { throw "找不到主程序：$ExePath" }

if (-not $ReportDir) {
    $ReportDir = Join-Path $root ("artifacts\acceptance-winui\" + (Get-Date -Format 'yyyyMMdd-HHmmss'))
}
$ReportDir = [System.IO.Path]::GetFullPath($ReportDir)
New-Item -ItemType Directory -Force -Path $ReportDir | Out-Null

$profileDir = Join-Path $ReportDir 'profile'
$configDir = Join-Path $profileDir 'config'
New-Item -ItemType Directory -Force -Path $configDir | Out-Null
$template = Join-Path $root 'config\rules.default.json'
if (Test-Path $template) { Copy-Item -Force $template (Join-Path $configDir 'rules.json') }

$oldConfigDir = $env:HL_CONFIG_DIR
$env:HL_CONFIG_DIR = $configDir
$script:results = New-Object 'System.Collections.Generic.List[object]'
$uiProcess = $null
$pipeName = 'PlugOrbit.Ipc'

function Add-Check {
    param([string]$Name, [bool]$Passed, [string]$Detail, [string]$Category = 'general')
    $script:results.Add([pscustomobject]@{
        Name = $Name; Passed = $Passed; Detail = $Detail; Category = $Category
    })
    $mark = if ($Passed) { 'PASS' } else { 'FAIL' }
    Write-Host ("[{0}] {1} — {2}" -f $mark, $Name, $Detail)
}

function Get-OwnedProcesses {
    Get-CimInstance Win32_Process -Filter "Name='PlugOrbit.exe' OR Name='PlugOrbit.Daemon.exe'" |
        Where-Object {
            $_.ExecutablePath -and
            $_.ExecutablePath.StartsWith($root, [System.StringComparison]::OrdinalIgnoreCase)
        }
}

function Stop-OwnedProcesses {
    $owned = Get-OwnedProcesses
    foreach ($p in $owned) { Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue }
    return @($owned).Count
}

function Get-DaemonProcess {
    Get-CimInstance Win32_Process -Filter "Name='PlugOrbit.Daemon.exe'" |
        Where-Object {
            $_.ExecutablePath -and
            $_.ExecutablePath.StartsWith($root, [System.StringComparison]::OrdinalIgnoreCase)
        } | Select-Object -First 1
}

function Read-Exactly {
    param([System.IO.BinaryReader]$Reader, [int]$Count)
    $buffer = New-Object byte[] $Count
    $offset = 0
    while ($offset -lt $Count) {
        $got = $Reader.Read($buffer, $offset, $Count - $offset)
        if ($got -le 0) { throw 'IPC 帧读取提前结束' }
        $offset += $got
    }
    return $buffer
}

function Invoke-Hl {
    param([Parameter(Mandatory = $true)][string]$Type, [hashtable]$Payload = @{})
    $messageId = "acc-$([Guid]::NewGuid().ToString('N'))"
    $envelope = [ordered]@{
        protocol_version = 1
        message_id = $messageId
        type = $Type
        payload = $Payload
    }
    $json = $envelope | ConvertTo-Json -Compress -Depth 12
    $bytes = [System.Text.Encoding]::UTF8.GetBytes($json)

    $client = New-Object System.IO.Pipes.NamedPipeClientStream('.', $pipeName, [System.IO.Pipes.PipeDirection]::InOut)
    try {
        $client.Connect(5000)
        $writer = New-Object System.IO.BinaryWriter($client)
        $reader = New-Object System.IO.BinaryReader($client)
        $writer.Write([int]$bytes.Length)
        $writer.Write($bytes)
        $writer.Flush()

        for ($frame = 0; $frame -lt 64; $frame++) {
            $header = Read-Exactly $reader 4
            $len = [BitConverter]::ToInt32($header, 0)
            if ($len -le 0 -or $len -gt 4MB) { throw "非法 IPC 帧长度：$len" }
            $body = Read-Exactly $reader $len
            $obj = [System.Text.Encoding]::UTF8.GetString($body) | ConvertFrom-Json
            if ($obj.message_id -eq $messageId) { return $obj }
        }
        throw 'IPC 响应流中未找到匹配 message_id'
    }
    finally { $client.Dispose() }
}

function Wait-Daemon {
    $deadline = (Get-Date).AddSeconds($WaitSeconds)
    while ((Get-Date) -lt $deadline) {
        $daemon = Get-DaemonProcess
        if ($daemon) {
            try {
                $probe = Invoke-Hl -Type 'system.ping' -Payload @{ echo = 'ready' }
                if ($probe.type -eq 'system.pong') { return $true }
            } catch { }
        }
        Start-Sleep -Milliseconds 500
    }
    return $false
}

Write-Host "=== WinUI 真机验收 ==="
Write-Host "工程根目录：$root"
Write-Host "报告目录：$ReportDir"
Write-Host "隔离配置：$configDir"

$stopped = Stop-OwnedProcesses
if ($stopped -gt 0) { Write-Host "已停止本仓库残留进程：$stopped 个" }

# ---------------------------------------------------------------- A. 产物与启动

$required = @(
    'PlugOrbit.exe',
    'PlugOrbit.Daemon.exe',
    'PlugOrbit.ico',
    'PlugOrbit.pri',
    'config\rules.default.json'
)
foreach ($rel in $required) {
    $full = Join-Path $root (Join-Path 'release' $rel)
    Add-Check "产物 $rel" (Test-Path $full) $full 'artifacts'
}

try {
    $uiProcess = Start-Process -FilePath $ExePath -WorkingDirectory (Split-Path $ExePath) -PassThru
    Add-Check '主程序启动' $true ("PID={0}" -f $uiProcess.Id) 'startup'

    $daemonReady = Wait-Daemon
    Add-Check 'daemon 自动唤起并响应 ping' $daemonReady 'IPC ping/pong' 'startup'

    $uiProcess.Refresh()
    Add-Check '主程序保持运行' (-not $uiProcess.HasExited) ("PID={0}" -f $uiProcess.Id) 'startup'
}
catch {
    Add-Check '启动流程' $false $_.Exception.Message 'startup'
}

# ---------------------------------------------------------------- B. IPC 数据面

if ($daemonReady) {
    try {
        $pong = Invoke-Hl -Type 'system.ping' -Payload @{ echo = 'hello' }
        Add-Check 'system.ping 回显' ($pong.type -eq 'system.pong' -and $pong.payload.echo -eq 'hello') $pong.type 'ipc'

        $status = Invoke-Hl -Type 'system.get_status'
        $st = $status.payload
        Add-Check 'system.get_status 运行中' ($st.running -eq $true) ("running={0}, clients={1}" -f $st.running, $st.clients) 'ipc'
        Add-Check '多客户端连接' ([int]$st.clients -ge 2) ("clients={0}" -f $st.clients) 'ipc'

        $devices = Invoke-Hl -Type 'device.get_list'
        $deviceList = @($devices.payload.devices)
        Add-Check '设备列表非空' ($deviceList.Count -gt 0) ("设备数={0}" -f $deviceList.Count) 'data'
        Add-Check '设备列表含去重连接数' ($null -ne $devices.payload.connected_count) ("connected_count={0}" -f $devices.payload.connected_count) 'data'

        $rulesBefore = Invoke-Hl -Type 'rule.get_list'
        Add-Check '规则列表可读' ($null -ne $rulesBefore.payload.rules) ("规则数={0}" -f @($rulesBefore.payload.rules).Count) 'data'

        $deviceId = if ($deviceList.Count -gt 0) { [string]$deviceList[0].id } else { 'USB\VID_0000&PID_0000' }
        $target = Join-Path $root 'build-vs\bin\Release\HLTestTarget.exe'
        if (-not (Test-Path $target)) { $target = Join-Path $root 'build\bin\HLTestTarget.exe' }
        if (-not (Test-Path $target)) { $target = 'C:\Windows\System32\notepad.exe' }

        $ruleId = 'hl_accept_' + [Guid]::NewGuid().ToString('N').Substring(0, 8)
        $rule = [ordered]@{
            id = $ruleId
            name = '验收临时规则'
            description = ''
            enabled = $false
            priority = 0
            conditions = [ordered]@{
                logic = 'AND'
                conditions = @([ordered]@{ device = $deviceId; state = 'connected' })
            }
            applications = @([ordered]@{
                id = ''
                name = '验收目标'
                path = $target
                working_directory = ''
                arguments = ''
                instance_policy = 'skip'
                startup_delay_ms = 0
                minimize = $false
                hidden = $false
                wait_for_process = $false
                run_as_admin = $false
                source_startup_name = ''
                source_startup_location = ''
                source_startup_category = -1
                source_startup_is_hklm = $false
            })
            disconnect = [ordered]@{
                action = 'keep_running'
                grace_period_ms = 5000
                force_terminate = $false
                custom_application_id = ''
                custom_delay_ms = 0
            }
        }

        $created = Invoke-Hl -Type 'rule.create' -Payload @{ rule = $rule }
        $createdId = [string]$created.payload.id
        Add-Check '规则创建返回 Id' ($createdId -eq $ruleId) $createdId 'data'

        $rulesAfter = Invoke-Hl -Type 'rule.get_list'
        $createdRule = @($rulesAfter.payload.rules) | Where-Object { $_.id -eq $ruleId } | Select-Object -First 1
        Add-Check '规则落盘回读' ($null -ne $createdRule -and $createdRule.name -eq '验收临时规则') ("id={0}" -f $ruleId) 'data'

        $deleted = Invoke-Hl -Type 'rule.delete' -Payload @{ id = $ruleId }
        $rulesFinal = Invoke-Hl -Type 'rule.get_list'
        $stillThere = @($rulesFinal.payload.rules) | Where-Object { $_.id -eq $ruleId }
        Add-Check '规则删除可回滚' ($deleted.payload.ok -eq $true -and @($stillThere).Count -eq 0) ("ok={0}" -f $deleted.payload.ok) 'data'

        $settingsResp = Invoke-Hl -Type 'settings.get'
        $settings = $settingsResp.payload.settings
        Add-Check '设置读取' ($null -ne $settings -and $null -ne $settings.theme) ("theme={0}" -f $settings.theme) 'data'

        $originalDebounce = [int]$settings.usb_debounce_ms
        $changed = Invoke-Hl -Type 'settings.update' -Payload @{ settings = [ordered]@{
            start_with_windows = $settings.start_with_windows
            minimize_to_tray = $settings.minimize_to_tray
            close_to_tray = $settings.close_to_tray
            theme = $settings.theme
            enable_logging = $settings.enable_logging
            log_level = $settings.log_level
            log_retention_days = $settings.log_retention_days
            log_directory = $settings.log_directory
            usb_debounce_ms = $originalDebounce + 1
            bluetooth_debounce_ms = $settings.bluetooth_debounce_ms
            display_debounce_ms = $settings.display_debounce_ms
            pnp_debounce_ms = $settings.pnp_debounce_ms
            state_stable_count = $settings.state_stable_count
            duplicate_suppress_ms = $settings.duplicate_suppress_ms
        } }
        $settings2 = (Invoke-Hl -Type 'settings.get').payload.settings
        Add-Check '设置写入生效' ([int]$settings2.usb_debounce_ms -eq ($originalDebounce + 1)) ("usb_debounce_ms={0}" -f $settings2.usb_debounce_ms) 'data'

        $settings2.usb_debounce_ms = $originalDebounce
        Invoke-Hl -Type 'settings.update' -Payload @{ settings = $settings2 } | Out-Null
        $settings3 = (Invoke-Hl -Type 'settings.get').payload.settings
        Add-Check '设置还原' ([int]$settings3.usb_debounce_ms -eq $originalDebounce) ("usb_debounce_ms={0}" -f $settings3.usb_debounce_ms) 'data'

        $logs = Invoke-Hl -Type 'log.get' -Payload @{ count = 20 }
        Add-Check '日志可读' ($null -ne $logs.payload.logs) ("日志数={0}" -f @($logs.payload.logs).Count) 'data'

        $rescan = Invoke-Hl -Type 'device.rescan'
        Add-Check '设备重扫可发起' ($rescan.payload.ok -eq $true) ("ok={0}" -f $rescan.payload.ok) 'data'
    }
    catch {
        Add-Check 'IPC 数据面执行' $false $_.Exception.Message 'ipc'
    }
}
else {
    Add-Check 'IPC 数据面执行' $false 'daemon 未就绪，跳过' 'ipc'
}

# ---------------------------------------------------------------- C. 页面截图

if (-not $SkipScreenshots) {
    $capture = Join-Path $scriptRoot 'Capture-Ui.ps1'
    $screenDir = Join-Path $ReportDir 'screens'
    New-Item -ItemType Directory -Force -Path $screenDir | Out-Null
    $shots = @(
        @{ page = 'OverviewPage'; tab = '' },
        @{ page = 'DevicePage'; tab = '' },
        @{ page = 'RuleEditorPage'; tab = 'apps' }
    )
    foreach ($shot in $shots) {
        $out = Join-Path $screenDir ("{0}{1}.png" -f $shot.page, $(if ($shot.tab) { "-$($shot.tab)" } else { '' }))
        $captureArgs = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $capture,
                         '-OutDir', $screenDir, '-Page', $shot.page, '-Exe', $ExePath)
        if ($shot.tab) { $captureArgs += @('-Tab', $shot.tab) }
        & powershell @captureArgs | Out-Null
        $ok = (Test-Path $out) -and ((Get-Item $out).Length -gt 10240)
        Add-Check "页面渲染 $($shot.page)$(if ($shot.tab) { '/' + $shot.tab } else { '' })" $ok $out 'ui'
    }
}

# ---------------------------------------------------------------- D. 报告与清理

$failed = @($script:results | Where-Object { -not $_.Passed })
$passed = $script:results.Count - $failed.Count
$conclusion = if ($failed.Count -eq 0) { '全部通过' } else { "失败 $($failed.Count) 项" }

$md = New-Object System.Text.StringBuilder
[void]$md.AppendLine("# WinUI 真机验收报告")
[void]$md.AppendLine("")
[void]$md.AppendLine("- 时间：$(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')")
[void]$md.AppendLine("- 结论：**$conclusion**（通过 $passed / 共 $($script:results.Count)）")
[void]$md.AppendLine("- 主程序：$ExePath")
[void]$md.AppendLine("- 隔离配置：$configDir")
[void]$md.AppendLine("")
[void]$md.AppendLine("| 类别 | 检查项 | 结果 | 详情 |")
[void]$md.AppendLine("| --- | --- | --- | --- |")
foreach ($r in $script:results) {
    $mark = if ($r.Passed) { 'PASS' } else { 'FAIL' }
    [void]$md.AppendLine("| $($r.Category) | $($r.Name) | $mark | $($r.Detail) |")
}
[void]$md.AppendLine("")
[void]$md.AppendLine("## 原始结果")
[void]$md.AppendLine("")
[void]$md.AppendLine('```json')
[void]$md.AppendLine(($script:results | ConvertTo-Json -Depth 6))
[void]$md.AppendLine('```')

$mdPath = Join-Path $ReportDir 'acceptance-winui.md'
$jsonPath = Join-Path $ReportDir 'acceptance-winui.json'
[System.IO.File]::WriteAllText($mdPath, $md.ToString(), [System.Text.UTF8Encoding]::new($false))
[System.IO.File]::WriteAllText($jsonPath, ($script:results | ConvertTo-Json -Depth 6), [System.Text.UTF8Encoding]::new($false))

Write-Host ''
Write-Host "结果：$passed/$($script:results.Count) 项通过"
Write-Host "报告：$mdPath"

if ($uiProcess) { Stop-Process -Id $uiProcess.Id -Force -ErrorAction SilentlyContinue }
$stopped = Stop-OwnedProcesses
if ($stopped -gt 0) { Write-Host "已关闭本次验收进程：$stopped 个" }
$env:HL_CONFIG_DIR = $oldConfigDir

if ($failed.Count -gt 0) { exit 1 }
exit 0
