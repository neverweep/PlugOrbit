# 诊断：枚举当前窗口全部 CheckBox 与 ListItem，看拔出链列表是否为空
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
$root = [System.Windows.Automation.AutomationElement]::RootElement
$cond = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::NameProperty, "PlugOrbit")
$win = $root.FindFirst([System.Windows.Automation.TreeScope]::Children, $cond)
if (-not $win) { Write-Output "NOWINDOW"; exit 1 }

# 导航到拔出执行链
$items = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants,
    (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::ListItem)))
foreach ($it in $items) {
    if ($it.Current.Name -eq "拔出执行链") {
        ($it.GetCurrentPattern([System.Windows.Automation.SelectionItemPattern]::Pattern)).Select()
        Start-Sleep -Seconds 2
        break
    }
}

# 枚举全部 CheckBox
$cbs = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants,
    (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::CheckBox)))
Write-Output ("checkboxes=" + $cbs.Count)
foreach ($c in $cbs) {
    Write-Output ("  CB name=[" + $c.Current.Name + "] offscreen=" + $c.Current.IsOffscreen)
}

# 枚举全部 Button 名称（找批量/全选类）
$btns = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants,
    (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Button)))
$btnNames = @()
foreach ($b in $btns) { $btnNames += $b.Current.Name }
Write-Output ("buttons(" + $btnNames.Count + "): " + (($btnNames | Select-Object -First 60) -join " | "))
