#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""规则编辑器 P0/P1 栅格与层级静态守卫。

对照 docs/EDITOR_LAYOUT_GUIDE.md 第 8 节验收标准：
  1. 编辑表单（程序/服务/动作/条件编辑）的列宽只能取自有限白名单；
  2. 每个编辑页最多一个「高级设置」Expander，条件页默认折叠；
  3. 属性筛选 PanelProperty 必须位于基础设置卡片内；
  4. HlFormMaxWidth token 与 HlComboBox 默认 Stretch 已落地。

不依赖 UI 运行，纯静态解析，退出码 0 = 全过，1 = 有违规。
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
UI = ROOT / "src" / "ui"
EDITOR = UI / "RuleEditorPage.xaml"
SHELL = UI / "Controls" / "HlEditorFormShell.xaml"
SPACING = UI / "Themes" / "Spacing.xaml"
STYLES = UI / "Themes" / "ControlStyles.xaml"

# 编辑表单行区间（1-based，含端点）：程序 / 服务 / 动作 / 条件编辑
FORM_SECTIONS = [
    ("程序编辑页", 395, 575),
    ("服务编辑页", 576, 682),
    ("动作编辑页", 683, 912),
    ("条件编辑页", 1171, 1742),
]
ALLOWED_COL_WIDTHS = {
    "*",
    "Auto",
    "{StaticResource HlColUnit}",
    "{StaticResource HlColDouble}",
}

errors = []
checks = 0


def check(label, ok, detail=""):
    global checks
    checks += 1
    if not ok:
        errors.append(f"[FAIL] {label}" + (f" — {detail}" if detail else ""))


editor_text = EDITOR.read_text(encoding="utf-8")
lines = editor_text.splitlines()

# 1. 列宽白名单
for name, start, end in FORM_SECTIONS:
    bad = []
    for i in range(start - 1, min(end, len(lines))):
        m = re.search(r'<ColumnDefinition\s+Width="([^"]+)"', lines[i])
        if m and m.group(1) not in ALLOWED_COL_WIDTHS:
            bad.append((i + 1, m.group(1)))
    check(f"{name} column widths in whitelist", not bad, str(bad))

# 2. 高级设置容器数量与默认状态
for name, start, end in FORM_SECTIONS:
    chunk = "\n".join(lines[start - 1 : end])
    expanders = re.findall(r'<Expander\b[^>]*Header="高级设置"', chunk, re.S)
    check(f"{name} has at most one 高级设置 expander", len(expanders) <= 1, f"count={len(expanders)}")
cond_chunk = "\n".join(lines[1170:1742])
m = re.search(r'<Expander\b[^>]*x:Name="ExpCondAdvanced"[^>]*>', cond_chunk, re.S)
check("condition advanced expander exists and defaults collapsed",
      m is not None and 'IsExpanded="False"' in m.group(0))

# 3. PanelProperty 位于基础设置卡片内
card_start = editor_text.find('x:Name="CondLeafFormCard"')
card_end = editor_text.find("<!-- 4. 高级设置", card_start)
prop_pos = editor_text.find('x:Name="PanelProperty"')
check("PanelProperty is inside basic settings card",
      card_start > 0 and card_end > card_start and card_start < prop_pos < card_end,
      f"card={card_start} prop={prop_pos} end={card_end}")

# 4. 全局 token 与样式收敛
spacing_text = SPACING.read_text(encoding="utf-8")
check("HlFormMaxWidth token defined", 'x:Key="HlFormMaxWidth"' in spacing_text)
check("CondEditView uses HlFormMaxWidth",
      re.search(r'x:Name="CondEditView"[^>]*MaxWidth="\{StaticResource HlFormMaxWidth\}"',
                editor_text, re.S) is not None)
check("HlEditorFormShell uses HlFormMaxWidth",
      "MaxWidth=\"{StaticResource HlFormMaxWidth}\"" in SHELL.read_text(encoding="utf-8"))
style_text = STYLES.read_text(encoding="utf-8")
m = re.search(r'<Style x:Key="HlComboBox"[^>]*>.*?</Style>', style_text, re.S)
check("HlComboBox style defaults to Stretch",
      m is not None and '<Setter Property="HorizontalAlignment" Value="Stretch" />' in m.group(0))

# 5. WrapPanel 行内垂直居中：选择工具条「已选 N 项」与 32px 按钮同轴
wrap_code = (UI / "Helpers" / "WrapPanel.cs").read_text(encoding="utf-8")
check("WrapPanel centers children vertically within each row",
      'y + (rowHeight - desired.Height) / 2' in wrap_code
      and 'lineHeights.Add(lineHeight)' in wrap_code)

# 6. 选择计数统一走底部固定状态 Toast，工具条内不再有计数文本
check("fixed status toast exists",
      'x:Name="StatusToastBorder"' in editor_text and 'x:Name="StatusToastText"' in editor_text)
xcs_text = (UI / "RuleEditorPage.xaml.cs").read_text(encoding="utf-8")
check("UpdateSelectionBars writes status toast",
      'StatusToastText.Text = L10n.Translate($"已选 {total} 项")' in xcs_text)
for bar in ("ChainSelectionBar", "StopSelectionBar", "CondSelectionBar", "ExclSelectionBar"):
    m = re.search(rf'x:Name="{bar}"[\s\S]*?</Border>', editor_text)
    check(f"{bar} has no inline selection count", m is not None and "SelCount" not in m.group(0))

# 7. P2 执行策略语义分组与说明密度（EDITOR_LAYOUT_GUIDE §6.2 / §8.4）
exec_pos = editor_text.find('x:Name="PanelExecution"')
exec_chunk = editor_text[exec_pos:] if exec_pos > 0 else ""
check("execution strategy uses HlFormMaxWidth",
      'x:Name="PanelExecution"' in exec_chunk
      and 'MaxWidth="{StaticResource HlFormMaxWidth}"' in exec_chunk[:300])
check("execution strategy split into 触发时机 / 恢复与异常处理",
      "触发时机" in exec_chunk and "恢复与异常处理" in exec_chunk
      and "TxtExecTriggerDelay" in exec_chunk and "TxtExecRearm" in exec_chunk)
check("125-char recovery info box removed",
      "上方「重连宽限 / 次数上限 / 周期重执行」" not in editor_text
      and "前五项单位为毫秒" not in editor_text)
m = re.search(r'x:Name="ExecTimeWindowPanel"[\s\S]*?</Grid.ColumnDefinitions>', exec_chunk)
check("exec time window aligned to * grid",
      m is not None and m.group(0).count('<ColumnDefinition Width="*" />') == 3)
# 多列 Grid 的子 StackPanel 必须显式声明 Grid.Column，否则 WinUI 默认全部落在第 0 列而重叠
for title, ncols in (("触发时机", 2), ("恢复与异常处理", 3)):
    pos = exec_chunk.find(f'Text="{title}"')
    gstart = exec_chunk.find('<Grid ColumnSpacing="12">', pos) if pos > 0 else -1
    gend = exec_chunk.find('</Grid>', gstart) if gstart > 0 else -1
    grid = exec_chunk[gstart:gend] if gstart > 0 and gend > gstart else ""
    cols = sorted(int(x) for x in re.findall(r'<StackPanel\s+Grid.Column="(\d+)"', grid))
    check(f"{title} grid columns explicitly assigned", cols == list(range(ncols)), f"cols={cols}")
resw = (UI / "Strings" / "zh-CN" / "Resources.resw").read_text(encoding="utf-8")
tips = [len(val) for _, val in
        re.findall(r'<data name="(Tip\.[^"]+)"[^>]*>\s*<value>(.*?)</value>', resw, re.S)]
check("tooltip density avg<=40 and no >60",
      bool(tips) and sum(tips) / len(tips) <= 40 and max(tips) <= 60,
      f"count={len(tips)} avg={sum(tips)/len(tips):.1f} max={max(tips)}")

# 8. 友好设备名主显 + ToolTip/HelpText 显示实际 DeviceId
check("condition input backfills friendly label, not raw DeviceId",
      'CmbDevice.Text = DeviceLabelFor(n.DeviceId)' in xcs_text
      and 'CmbDevice.Text = label;' in xcs_text
      and 'CmbDevice.Text = n.DeviceId;' not in xcs_text)
check("condition input refreshes device ToolTip/HelpText on hover and change",
      'PointerEntered="CmbDevice_PointerEntered"' in editor_text
      and 'ToolTipService.SetToolTip(CmbDevice, tip)' in xcs_text
      and 'AutomationProperties.SetHelpText(CmbDevice, tip)' in xcs_text)
check("device name <-> id bidirectional maps present",
      '_deviceIdByLabel = new Dictionary<string, string>' in xcs_text
      and '_deviceLabelById = new Dictionary<string, string>' in xcs_text
      and 'FilterDeviceLabels' in xcs_text)
rule_display_text = (UI / "Helpers" / "RuleDisplay.cs").read_text(encoding="utf-8")
check("RuleDisplay exposes raw DeviceId tooltip collectors",
      'public static string ConditionToolTip(' in rule_display_text
      and 'public static string ConditionGroupToolTip(' in rule_display_text)
row_tpl = re.search(r'<DataTemplate x:Key="HlEditorRowTemplate"[\s\S]*?</DataTemplate>', editor_text)
check("editor row template binds tooltip to real device name",
      row_tpl is not None and 'ToolTipService.ToolTip="{x:Bind ToolTip}"' in row_tpl.group(0)
      and 'AutomationProperties.HelpText="{x:Bind ToolTip}"' in row_tpl.group(0))
for page, bind in (("RulePage", "ConditionToolTip"), ("DevicePage", "Id"), ("OverviewPage", "RawId")):
    ptext = (UI / f"{page}.xaml").read_text(encoding="utf-8")
    check(f"{page} shows real device name in ToolTip/HelpText",
          f'ToolTipService.ToolTip="{{x:Bind {bind}' in ptext
          and f'AutomationProperties.HelpText="{{x:Bind {bind}' in ptext)

if errors:
    print(f"[FAIL] {checks - len(errors)}/{checks} passed")
    for e in errors:
        print("  " + e)
    sys.exit(1)
print(f"[OK] editor layout guard: {checks}/{checks} passed")
