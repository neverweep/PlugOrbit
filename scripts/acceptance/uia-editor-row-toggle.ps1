# UIA 运行时验证：v1.8.2.2 编辑器改动
# 1) 动作表单无「启用此步骤」标签
# 2) 拔出链投影区标题为「拔出时自动包含的动作」
# 3) 拔出链批量工具条按钮存在（勾选行后出现）
# 输出 UTF-8
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

$root = [System.Windows.Automation.AutomationElement]::RootElement
$cond = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::NameProperty, "PlugOrbit")
$win = $root.FindFirst([System.Windows.Automation.TreeScope]::Children, $cond)
if (-not $win) { Write-Output "NOWINDOW"; exit 1 }
Write-Output ("WINDOW pid=" + $win.Current.ProcessId)

function Find-ByName($parent, $name) {
    $c = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::NameProperty, $name)
    return $parent.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $c)
}
function NavTo($name) {
    $c = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::ListItem)
    $items = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants, $c)
    foreach ($it in $items) {
        if ($it.Current.Name -eq $name) {
            $sip = $it.GetCurrentPattern([System.Windows.Automation.SelectionItemPattern]::Pattern)
            $sip.Select()
            Start-Sleep -Milliseconds 1200
            return $true
        }
    }
    return $false
}

$ok = 0; $fail = 0
function Check($name, $cond) {
    if ($cond) { $script:ok++; Write-Output "PASS $name" }
    else { $script:fail++; Write-Output "FAIL $name" }
}

# ---- 1. 打开规则编辑器（HL_UI_EDITOR=1 应已自动打开；若没有则找按钮）----
Start-Sleep -Seconds 2
$editorTitle = Find-ByName $win "编辑规则"
if (-not $editorTitle) {
    # 尝试双击/点击第一个规则行进入编辑器
    NavTo "规则" | Out-Null
    $ruleRows = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants,
        (New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::DataItem)))
    Write-Output ("rule-rows=" + $ruleRows.Count)
}

# 编辑器窗口：查找「规则总览」或「触发条件」导航项判断是否进入编辑器
$navCond = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::ListItem)
$allItems = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants, $navCond)
$names = @()
foreach ($i in $allItems) { $names += $i.Current.Name }
Write-Output ("items: " + (($names | Select-Object -First 40) -join " | "))

# ---- 2. 动作表单无「启用此步骤」----
$chk = Find-ByName $win "启用此步骤"
$foundChk = $false
if ($chk) {
    # 存在的话：确认不可见（Collapsed 元素不在 UIA 树，出现在树上即视为可见）
    $foundChk = $true
}
Check "R1 动作表单无可见「启用此步骤」复选框" (-not $foundChk)

# ---- 3. 拔出链页签：投影区标题 ----
$navOk = NavTo "拔出执行链"
Check "R2a 导航到拔出执行链" $navOk
Start-Sleep -Seconds 1
$stopTitle = Find-ByName $win "拔出时自动包含的动作"
$oldTitle = Find-ByName $win "停止时自动包含的动作"
Check "R2b 拔出链投影区标题=拔出时自动包含的动作" ($null -ne $stopTitle)
Check "R2c 旧标题「停止时自动包含的动作」不存在" ($null -eq $oldTitle)

# ---- 4. 行内复选框存在（链列表行首） ----
$cbCond = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::CheckBox)
$cbs = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants, $cbCond)
$cbNames = @()
foreach ($c in $cbs) { $cbNames += $c.Current.Name }
$selectCbs = $cbNames | Where-Object { $_ -eq "选择本行" }
Write-Output ("select-checkboxes=" + @($selectCbs).Count)
Check "R3 拔出链行内多选复选框已出现" (@($selectCbs).Count -ge 1)

# ---- 5. 勾选第一行 → 批量工具条出现 ----
if (@($cbs).Count -gt 0) {
    $first = $null
    foreach ($c in $cbs) { if ($c.Current.Name -eq "选择本行") { $first = $c; break } }
    if ($first) {
        $tp = $first.GetCurrentPattern([System.Windows.Automation.TogglePattern]::Pattern)
        $tp.Toggle()
        Start-Sleep -Milliseconds 800
        $bar = Find-ByName $win "全选"
        $batchDis = Find-ByName $win "批量禁用"
        $batchEn = Find-ByName $win "批量启用"
        Check "R4a 批量工具条出现(全选)" ($null -ne $bar)
        Check "R4b 批量禁用按钮存在" ($null -ne $batchDis)
        Check "R4c 批量启用按钮存在" ($null -ne $batchEn)
        if ($tp) { $tp.Toggle() }   # 复原
    } else {
        Check "R4 找不到可勾选复选框" $false
    }
} else {
    Check "R4 无复选框可测" $false
}

Write-Output ("==== OK=" + $ok + " FAIL=" + $fail + " ====")
exit $(if ($fail -eq 0) { 0 } else { 1 })
