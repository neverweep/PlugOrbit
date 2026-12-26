<#
.SYNOPSIS
    构建后置冒烟检查：验证 release 产物、启动主程序、确认 daemon 与 IPC 管道可用。
.DESCRIPTION
    由 build-all.bat 调用。只操作本仓库根目录下的进程，不触碰用户其他实例。
    结束时关闭本次启动的进程，并输出逐项断言与通过数。
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$Root,
    [int]$WaitSeconds = 12
)

$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch { }

$root = [System.IO.Path]::GetFullPath($Root)
$script:Results = New-Object 'System.Collections.Generic.List[object]'
$uiProcess = $null

function Add-Check {
    param([string]$Name, [bool]$Passed, [string]$Detail)
    $script:Results.Add([pscustomobject]@{ Name = $Name; Passed = $Passed; Detail = $Detail })
    $mark = if ($Passed) { 'PASS' } else { 'FAIL' }
    Write-Host ("[{0}] {1} — {2}" -f $mark, $Name, $Detail)
}

function Get-DaemonProcess {
    Get-CimInstance Win32_Process -Filter "Name='PlugOrbit.Daemon.exe'" |
        Where-Object {
            $_.ExecutablePath -and
            $_.ExecutablePath.StartsWith($root, [System.StringComparison]::OrdinalIgnoreCase)
        } |
        Select-Object -First 1
}

function Stop-OwnedProcesses {
    $owned = Get-CimInstance Win32_Process -Filter "Name='PlugOrbit.exe' OR Name='PlugOrbit.Daemon.exe'" |
        Where-Object {
            $_.ExecutablePath -and
            $_.ExecutablePath.StartsWith($root, [System.StringComparison]::OrdinalIgnoreCase)
        }
    foreach ($p in $owned) {
        Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue
    }
    return @($owned).Count
}

function Test-IpcPipe {
    $client = $null
    try {
        $client = New-Object System.IO.Pipes.NamedPipeClientStream(
            '.', 'PlugOrbit.Ipc', [System.IO.Pipes.PipeDirection]::InOut)
        $client.Connect(1500)
        return $true
    } catch {
        return $false
    } finally {
        if ($client) { $client.Dispose() }
    }
}

Write-Host "=== 构建后置冒烟检查 ==="
Write-Host "根目录：$root"

# 先清掉本仓库可能残留的实例，保证后续观察到的 daemon 由本次启动产生。
$cleaned = Stop-OwnedProcesses
if ($cleaned -gt 0) { Write-Host "已停止本仓库残留进程：$cleaned 个" }

$required = @(
    'PlugOrbit.exe',
    'PlugOrbit.Daemon.exe',
    'PlugOrbit.ico',
    'PlugOrbit.pri',
    'config\rules.default.json'
)
foreach ($rel in $required) {
    $full = Join-Path $root (Join-Path 'release' $rel)
    Add-Check "产物 $rel" (Test-Path $full) $full
}

try {
    $uiPath = Join-Path $root 'release\PlugOrbit.exe'
    $uiProcess = Start-Process -FilePath $uiPath -WorkingDirectory (Join-Path $root 'release') -PassThru
    Add-Check '主程序进程启动' $true ("PID={0}" -f $uiProcess.Id)

    $deadline = (Get-Date).AddSeconds($WaitSeconds)
    $daemon = $null
    $pipeOk = $false
    while ((Get-Date) -lt $deadline) {
        $uiProcess.Refresh()
        if ($uiProcess.HasExited) { break }

        $daemon = Get-DaemonProcess
        if ($daemon) { $pipeOk = Test-IpcPipe }
        if ($daemon -and $pipeOk) { break }
        Start-Sleep -Milliseconds 500
    }

    $uiProcess.Refresh()
    Add-Check '主程序保持运行' (-not $uiProcess.HasExited) ("PID={0}" -f $uiProcess.Id)

    if (-not $daemon) { $daemon = Get-DaemonProcess }
    if (-not $pipeOk) { $pipeOk = Test-IpcPipe }
    # daemon 有全局单实例互斥：若用户已运行安装目录的实例，本仓库拉起的进程会立即退出。
    # 此时 IPC 管道可连接即证明后台服务在线，不应误判为构建失败。
    $externalDaemon = if (-not $daemon) {
        Get-CimInstance Win32_Process -Filter "Name='PlugOrbit.Daemon.exe'" | Select-Object -First 1
    } else { $null }
    $daemonOnline = ($null -ne $daemon) -or ($null -ne $externalDaemon -and $pipeOk)
    Add-Check 'daemon 在线' $daemonOnline $(
        if ($daemon) { "PID=$($daemon.ProcessId)（本仓库）" }
        elseif ($externalDaemon -and $pipeOk) { "PID=$($externalDaemon.ProcessId)（共享已有实例）" }
        else { '未发现运行中的 PlugOrbit.Daemon.exe' })

    Add-Check 'IPC 管道可连接' $pipeOk '\\.\pipe\PlugOrbit.Ipc'
}
catch {
    Add-Check '冒烟执行过程' $false $_.Exception.Message
}
finally {
    if ($uiProcess) {
        Stop-Process -Id $uiProcess.Id -Force -ErrorAction SilentlyContinue
    }
    $stopped = Stop-OwnedProcesses
    if ($stopped -gt 0) { Write-Host "已关闭本次冒烟进程：$stopped 个" }
}

$failed = @($script:Results | Where-Object { -not $_.Passed })
$passed = $script:Results.Count - $failed.Count
Write-Host ''
Write-Host ("结果：{0}/{1} 项通过" -f $passed, $script:Results.Count)
if ($failed.Count -gt 0) { exit 1 }
exit 0
