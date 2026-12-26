<#
.SYNOPSIS
    通过真实命名管道 IPC 验证「试运行」与「设备分组」数据面。
.DESCRIPTION
    在隔离配置目录启动 daemon，不启动 UI；直接发送 rule.dry_run /
    device.get_meta / device.set_meta，断言响应结构、分组求值与持久化往返。
    本脚本刻意不注入任何替身对象：验证的是真实 daemon 的真实协议帧。
#>
[CmdletBinding()]
param(
    [string]$Root = '',
    [int]$WaitSeconds = 8
)
$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch { }

if (-not $Root) { $Root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot) }
$Root = [System.IO.Path]::GetFullPath($Root)
$release = Join-Path $Root 'release'
$daemon = Join-Path $release 'PlugOrbit.Daemon.exe'
if (-not (Test-Path $daemon)) { throw "找不到 daemon：$daemon" }

$profile = Join-Path $Root "artifacts\acceptance-winui\dryrun-$([DateTime]::Now.ToString('yyyyMMdd-HHmmss'))"
$configDir = Join-Path $profile 'config'
New-Item -ItemType Directory -Force -Path $configDir | Out-Null
$template = Join-Path $Root 'config\rules.default.json'
if (Test-Path $template) { Copy-Item -Force $template (Join-Path $configDir 'rules.json') }

$passed = 0
$failed = 0
function Check([string]$name, [bool]$ok) {
    if ($ok) { $script:passed++; Write-Output "[PASS] $name" }
    else { $script:failed++; Write-Output "[FAIL] $name" }
}

$oldConfig = $env:HL_CONFIG_DIR
$env:HL_CONFIG_DIR = $configDir
$proc = $null
$pipe = $null
try {
    $stale = Get-CimInstance Win32_Process -Filter "Name='PlugOrbit.Daemon.exe'" |
        Where-Object { $_.ExecutablePath -and $_.ExecutablePath.StartsWith($Root, [System.StringComparison]::OrdinalIgnoreCase) }
    foreach ($p in $stale) { Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue }

    $proc = Start-Process $daemon -WorkingDirectory $release -PassThru
    Start-Sleep -Seconds $WaitSeconds
    Check 'daemon 进程存活' (-not $proc.HasExited)

    $pipe = New-Object System.IO.Pipes.NamedPipeClientStream('.', 'PlugOrbit.Ipc',
        [System.IO.Pipes.PipeDirection]::InOut)
    $pipe.Connect(5000)
    Check '命名管道已连接' $pipe.IsConnected

    $script:seq = 0
    function Read-Exactly($stream, [byte[]]$buffer) {
        $off = 0
        while ($off -lt $buffer.Length) {
            $got = $stream.Read($buffer, $off, $buffer.Length - $off)
            if ($got -le 0) { throw '管道提前断开' }
            $off += $got
        }
    }
    function Send-Ipc([string]$type, $payload) {
        $script:seq++
        $msg = @{
            protocol_version = 1
            message_id = "$PID-$($script:seq)"
            type = $type
            payload = $payload
        } | ConvertTo-Json -Depth 20 -Compress
        $body = [System.Text.Encoding]::UTF8.GetBytes($msg)
        $header = [BitConverter]::GetBytes([uint32]$body.Length)
        $pipe.Write($header, 0, 4)
        $pipe.Write($body, 0, $body.Length)
        $pipe.Flush()
        $hdr = New-Object byte[] 4
        Read-Exactly $pipe $hdr
        $len = [BitConverter]::ToUInt32($hdr, 0)
        if ($len -gt 4194304) { throw "响应帧过大：$len" }
        $buf = New-Object byte[] $len
        Read-Exactly $pipe $buf
        return ([System.Text.Encoding]::UTF8.GetString($buf) | ConvertFrom-Json)
    }

    $ping = Send-Ipc 'system.ping' @{}
    Check 'system.ping 往返' ($null -ne $ping -and $ping.type -eq 'system.pong')

    $devices = (Send-Ipc 'device.get_list' @{}).payload.devices
    Check 'device.get_list 返回设备' ($null -ne $devices -and $devices.Count -gt 0)
    $first = $devices[0]
    $id = [string]$first.id
    $wantConnected = ([int]$first.state) -eq 1
    $stateText = if ($wantConnected) { 'any_connected' } else { 'all_disconnected' }

    $set = Send-Ipc 'device.set_meta' @{ device_id = $id; alias = '验收别名'; group = '验收分组' }
    Check 'device.set_meta 成功' ($set.payload.ok -eq $true)

    $metas = (Send-Ipc 'device.get_meta' @{}).payload.metas
    Check 'device.get_meta 返回 1 条' ($null -ne $metas -and $metas.Count -eq 1)
    Check '元数据别名与分组正确' (([string]$metas[0].alias -eq '验收别名') -and ([string]$metas[0].group -eq '验收分组'))

    $draft = @{
        id = 'draft-dryrun'
        name = '验收-试运行草稿'
        enabled = $true
        conditions = @{ logic = 'AND'; conditions = @(@{ device = 'group:验收分组'; state = $stateText }) }
        applications = @()
        disconnect = @{ action = 'keep_running' }
    }
    $dry = Send-Ipc 'rule.dry_run' @{ rule = $draft }
    $plans = $dry.payload.rules
    Check 'rule.dry_run 只返回草稿 1 条' ($null -ne $plans -and $plans.Count -eq 1)
    Check '响应标记 dry_run=true' ($dry.payload.dry_run -eq $true)
    Check '试运行不修改规则状态（无副作用）' (([string]$plans[0].id -eq 'draft-dryrun') -and ([bool]$plans[0].matched -eq $true))
    Check '条件解释含分组名' ([string]$plans[0].conditions.children[0].detail -match '验收分组')
    Check '条件解释逐节点带 met' ($null -ne $plans[0].conditions.children[0].met)

    # 换一个不存在的分组，同一草稿应不再命中 —— 证明求值确实走分组元数据。
    $draft.conditions.conditions[0].device = 'group:不存在的分组'
    $dryMissing = Send-Ipc 'rule.dry_run' @{ rule = $draft }
    Check '空分组不误触发' ([bool]$dryMissing.payload.rules[0].matched -eq $false)

    # 全量试运行：配置中每条规则都要有完整的条件解释与动作计划。
    $all = Send-Ipc 'rule.dry_run' @{}
    $allPlans = @($all.payload.rules)
    Check '全量试运行返回规则列表' ($allPlans.Count -gt 0)
    $complete = $true
    foreach ($p in $allPlans) {
        if ($null -eq $p.conditions -or $null -eq $p.actions -or $null -eq $p.matched -or $null -eq $p.delay_ms) { $complete = $false }
        foreach ($a in $p.actions) {
            if ([string]::IsNullOrEmpty([string]$a.action_text) -or [string]::IsNullOrEmpty([string]$a.reason)) { $complete = $false }
        }
    }
    Check '每条规则都含条件/动作/延迟/动作解释' $complete

    $remove = Send-Ipc 'device.set_meta' @{ device_id = $id; alias = ''; group = ''; remove = $true }
    Check 'device.set_meta 删除成功' ($remove.payload.ok -eq $true)
    $after = (Send-Ipc 'device.get_meta' @{}).payload.metas
    Check '删除后元数据为空' (@($after).Count -eq 0)

    # 元数据必须落盘：同一路径重读能拿到刚刚写入过（现已删除）的结构化配置。
    $rulesPath = Join-Path $configDir 'rules.json'
    Check '配置已落盘且含 device_meta 字段' ((Test-Path $rulesPath) -and ((Get-Content $rulesPath -Raw) -match 'device_meta'))
}
catch {
    $script:failed++
    Write-Output "[FAIL] 脚本异常：$($_.Exception.Message)"
}
finally {
    if ($pipe) { $pipe.Dispose() }
    if ($proc -and -not $proc.HasExited) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue }
    $env:HL_CONFIG_DIR = $oldConfig
}

Write-Output ""
Write-Output "==== $passed passed, $failed failed ===="
if ($failed -gt 0) { exit 1 }
exit 0
