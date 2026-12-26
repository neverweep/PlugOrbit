<#
.SYNOPSIS
    WinUI 3 界面截图工具（当前架构）。
.DESCRIPTION
    通过 HL_UI_PAGE / HL_UI_TAB 环境变量启动指定页面，用 PrintWindow(PW_RENDERFULLCONTENT)
    抓取真实渲染画面并保存 PNG；全透明时回退到屏幕拷贝。
#>
[CmdletBinding()]
param(
    [string]$OutDir = '',
    [string[]]$Page = @(),
    [string]$Tab = '',
    [string]$Exe = '',
    [int]$WaitMs = 7000,
    [int]$WindowHeight = 0,
    [switch]$NoRestart
)

$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch { }

$scriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent (Split-Path -Parent $scriptRoot)
if (-not $OutDir) { $OutDir = Join-Path $root 'artifacts\screenshots' }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

if (-not $Exe) { $Exe = Join-Path $root 'release\PlugOrbit.exe' }
$Exe = [System.IO.Path]::GetFullPath($Exe)
if (-not (Test-Path $Exe)) { throw "找不到主程序：$Exe" }

Add-Type -AssemblyName System.Drawing
Add-Type @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class Win32Capture {
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumWindowsProc cb, IntPtr l);
    public delegate bool EnumWindowsProc(IntPtr h, IntPtr l);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int w, int ht, uint flags);
    [DllImport("user32.dll")] public static extern IntPtr GetDC(IntPtr h);
    [DllImport("user32.dll")] public static extern int ReleaseDC(IntPtr h, IntPtr dc);
    [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr ctx);
    [DllImport("user32.dll")] public static extern bool SetThreadDpiAwarenessContext(IntPtr ctx);
    [DllImport("user32.dll")] public static extern bool BringWindowToTop(IntPtr h);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }

    public static IntPtr FindByTitleContains(string needle) {
        IntPtr found = IntPtr.Zero;
        EnumWindows((h, l) => {
            if (!IsWindowVisible(h)) return true;
            var sb = new StringBuilder(512);
            GetWindowText(h, sb, sb.Capacity);
            if (sb.ToString().IndexOf(needle, StringComparison.OrdinalIgnoreCase) >= 0) { found = h; return false; }
            return true;
        }, IntPtr.Zero);
        return found;
    }
}
'@

try {
    $pmv2 = [IntPtr](-4)
    if (-not [Win32Capture]::SetProcessDpiAwarenessContext($pmv2)) {
        [void][Win32Capture]::SetThreadDpiAwarenessContext($pmv2)
    }
} catch { }

function Stop-OwnedUi {
    Get-CimInstance Win32_Process -Filter "Name='PlugOrbit.exe'" |
        Where-Object {
            $_.ExecutablePath -and
            $_.ExecutablePath.StartsWith($root, [System.StringComparison]::OrdinalIgnoreCase)
        } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
}

function Save-WindowShot([IntPtr]$hWnd, [string]$Path) {
    $r = New-Object Win32Capture+RECT
    [void][Win32Capture]::GetWindowRect($hWnd, [ref]$r)
    $w = $r.Right - $r.Left; $ht = $r.Bottom - $r.Top
    if ($w -le 0 -or $ht -le 0) { throw "窗口尺寸无效 ${w}x${ht}" }

    $dpi = [Win32Capture]::GetDpiForWindow($hWnd)
    $bmp = New-Object System.Drawing.Bitmap($w, $ht, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb))
    $gfx = [System.Drawing.Graphics]::FromImage($bmp)

    $hdc = $gfx.GetHdc()
    $ok = [Win32Capture]::PrintWindow($hWnd, $hdc, 2)
    $gfx.ReleaseHdc($hdc)

    $opaque = 0
    for ($y = [Math]::Max(0, $ht - 40); $y -lt $ht -and $opaque -eq 0; $y += 7) {
        for ($x = 40; $x -lt [Math]::Min($w, 400); $x += 7) {
            if ($bmp.GetPixel($x, $y).A -ne 0) { $opaque++; break }
        }
    }
    if (-not $ok -or $opaque -eq 0) {
        $HWND_TOPMOST = [IntPtr](-1); $HWND_NOTOPMOST = [IntPtr](-2)
        $flags = 0x0002 -bor 0x0001 -bor 0x0040
        [void][Win32Capture]::SetWindowPos($hWnd, $HWND_TOPMOST, 0, 0, 0, 0, $flags)
        [void][Win32Capture]::BringWindowToTop($hWnd)
        Start-Sleep -Milliseconds 500
        $screen = [Win32Capture]::GetDC([IntPtr]::Zero)
        $sg = [System.Drawing.Graphics]::FromImage($bmp)
        $shdc = $sg.GetHdc()
        [void]$sg.CopyFromScreen($r.Left, $r.Top, 0, 0, (New-Object System.Drawing.Size($w, $ht)))
        $sg.ReleaseHdc($shdc); $sg.Dispose()
        [void][Win32Capture]::ReleaseDC([IntPtr]::Zero, $screen)
        [void][Win32Capture]::SetWindowPos($hWnd, $HWND_NOTOPMOST, 0, 0, 0, 0, $flags)
    }
    $gfx.Dispose()
    $bmp.Save($Path, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    Write-Host "[截图] $Path  ${w}x${ht}  DPI=$dpi"
}

$pages = if ($Page.Count -gt 0) { $Page } else { @('OverviewPage', 'DevicePage', 'RulePage', 'ApplicationPage', 'LogPage', 'SettingsPage', 'AboutPage') }
foreach ($p in $pages) {
    $proc = $null
    if (-not $NoRestart) {
        Stop-OwnedUi
        # 等待上一个实例彻底退出：残留窗口会被 FindByTitleContains 抓到，
        # 导致截出来的图其实是上一个页面（曾因此把首页截成了设备页）。
        $deadline = (Get-Date).AddSeconds(6)
        while ((Get-Date) -lt $deadline) {
            $still = Get-CimInstance Win32_Process -Filter "Name='PlugOrbit.exe'" |
                Where-Object { $_.ExecutablePath -and $_.ExecutablePath.StartsWith($root, [System.StringComparison]::OrdinalIgnoreCase) }
            if (-not $still) { break }
            Start-Sleep -Milliseconds 200
        }

        $psi = New-Object System.Diagnostics.ProcessStartInfo
        $psi.FileName = $Exe
        $psi.WorkingDirectory = Split-Path -Parent $Exe
        $psi.UseShellExecute = $false
        $psi.EnvironmentVariables['HL_UI_PAGE'] = $p
        if ($Tab) { $psi.EnvironmentVariables['HL_UI_TAB'] = $Tab }
        $proc = [System.Diagnostics.Process]::Start($psi)
        Start-Sleep -Milliseconds $WaitMs
        $proc.Refresh()
        if ($proc.HasExited) { throw "UI 启动后退出（页面 $p）" }
    }

    # 优先用「本次启动的进程」自己的主窗口句柄，避免抓到残留实例的窗口；
    # 拿不到时才退回按标题枚举。
    $h = [IntPtr]::Zero
    if ($proc) {
        for ($i = 0; $i -lt 20 -and $h -eq [IntPtr]::Zero; $i++) {
            $proc.Refresh()
            if ($proc.MainWindowHandle -ne [IntPtr]::Zero) { $h = $proc.MainWindowHandle }
            else { Start-Sleep -Milliseconds 250 }
        }
    }
    if ($h -eq [IntPtr]::Zero) { $h = [Win32Capture]::FindByTitleContains('PlugOrbit') }
    if ($h -eq [IntPtr]::Zero) { throw "未找到主窗口（页面 $p）" }
    # 可选：加高窗口，让长页面（如规则编辑器的排除条件卡）进入视口
    if ($WindowHeight -gt 0) {
        $r0 = New-Object Win32Capture+RECT
        [void][Win32Capture]::GetWindowRect($h, [ref]$r0)
        [void][Win32Capture]::SetWindowPos($h, [IntPtr](-1), $r0.Left, $r0.Top, ($r0.Right - $r0.Left), $WindowHeight, 0x0004)
        Start-Sleep -Milliseconds 800
    }
    $suffix = if ($Tab) { "-$Tab" } else { '' }
    $out = Join-Path $OutDir ("{0}{1}.png" -f $p, $suffix)
    Save-WindowShot $h $out
}

Write-Host "[完成] 截图目录：$OutDir"
