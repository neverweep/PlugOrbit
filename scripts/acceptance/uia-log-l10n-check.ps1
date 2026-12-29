# UIA 实测：日志页 connected/disconnected 显示层翻译
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
$root = [System.Windows.Automation.AutomationElement]::RootElement
$pidCond = New-Object System.Windows.Automation.PropertyCondition(
    [System.Windows.Automation.AutomationElement]::ProcessIdProperty, (Get-Process PlugOrbit | Select-Object -First 1).Id)
$win = $root.FindFirst([System.Windows.Automation.TreeScope]::Children, $pidCond)
if ($null -eq $win) { Write-Output "NOWINDOW"; exit 1 }
Start-Sleep -Seconds 2

# 枚举全部文本元素，找设备事件行
$all = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants,
    [System.Windows.Automation.Condition]::TrueCondition)
$hits = @()
for ($i = 0; $i -lt $all.Count; $i++) {
    $n = $all.Item($i).Current.Name
    if ($n -and ($n.Contains("设备事件") -or $n.Contains("已断开") -or $n.Contains("Device event") -or ($n.EndsWith("已连接") -or $n.EndsWith("connected")))) {
        $hits += $n
    }
}
Write-Output ("total-elements=" + $all.Count)
Write-Output ("log-hits=" + $hits.Count)
$h = $hits | Select-Object -First 12
foreach ($x in $h) { Write-Output ("  HIT: " + $x.Substring(0, [Math]::Min(120, $x.Length))) }

# 判定：出现中文译文、不出现英文原文
$zh = @($hits | Where-Object { $_.Contains("已连接") -or $_.Contains("已断开") }).Count
$en = @($hits | Where-Object { $_.Contains("Device event") -or $_.Contains("disconnected") -or $_.Contains("connected") }).Count
Write-Output ("zh-lines=" + $zh + " en-lines=" + $en)
if ($zh -gt 0 -and $en -eq 0) { Write-Output "VERDICT: PASS" } elseif ($zh -gt 0) { Write-Output "VERDICT: PARTIAL" } else { Write-Output "VERDICT: FAIL" }
