#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
v1.8.2.2 验收：启用状态列表化管理 + 拔出链文案统一 + 批量控制
================================================================
静态断言（源码层）：
  A1  动作表单「启用此步骤」标签已移除（XAML 无独立 TextBlock 字段标签）
  A2  ChkActionEnabled 复选框保留但 Visible="Collapsed"（作为 Enabled 原值暂存位）
  A3  TryCommitActionForm 的 Enabled 读取链路保留（隐藏复选框往返）
  A4  EditorRow 增加 ShowSelectCheckBox / SelectCheckBoxVisibility
  A5  HlOverviewRowTemplate 行首复选框列存在，绑定 SelectCheckBoxVisibility
  A6  HlOverviewRowTemplate / HlEditorRowTemplate 禁用徽章改 HlWarningSubtleBrush 胶囊
  A7  ChainOverviewRows 链列表行 ShowSelectCheckBox = draggable
  A8  拔出链批量工具条 StopSelectionBar 与固定状态 Toast StatusToastText 存在（XAML）
  A9  BarOf("stop") 映射到 StopSelectionBar；UpdateSelectionBars 覆盖 stop
  A10 RefreshKind("stop") 分支存在
  A11 「停止时自动包含的动作」已从 XAML 与两份 resw 键中移除
  A12 「拔出时自动包含的动作」键在 XAML 与两份 resw 中对称存在
  A13 Tip.Editor.StopAdd/Edit/Delete 与四条 Toast 的 zh 键值均为「拔出」表述
  A14 C# 内四条 Toast 调用与新 resw 键一致
  A15 概览计数键统一「 项」（裸键「项」「附加项」已移除），resw 双语对称
  A16 旧「断开」表述（设备断开时·停止策略 / 断开时动作 / 断开时启动的程序）已从 XAML 与 resw 移除
  A17 新「拔出」表述键双语对称存在
  A18 Tip.Editor.DiscAction/DiscCustomApp zh 值为拔出表述
  A19 XAML Tip.Editor.Stop* 内联死文案同步为「拔出项」
  A21 SelectorBar 选中指示条加宽（SelectorBarItemPillWidth=12）
  A22 两条链的批量工具条位于列表上方（勾选后立即可见）
  A23 日志页/规则编辑页卸载时停止 Toast 定时器与动画
  A24 反射属性缓存 / 求值零拷贝 / 事件去重上界
  A25 规则总览展开箭头按状态切换 MDL2 字形并在按钮内居中（不用 Rotation）
运行：python scripts/verify-editor-row-toggle.py
通过标准：全部断言通过，退出码 0。
"""
import io
import os
import re
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

def read(rel):
    with io.open(os.path.join(ROOT, rel), encoding="utf-8") as f:
        return f.read()

XAML = read("src/ui/RuleEditorPage.xaml")
XCS = read("src/ui/RuleEditorPage.xaml.cs")
ROW = read("src/ui/ViewModels/EditorRow.cs")
ZH = read("src/ui/Strings/zh-CN/Resources.resw")
EN = read("src/ui/Strings/en-US/Resources.resw")
STYLES = read("src/ui/Themes/ControlStyles.xaml")
LOGCS = read("src/ui/LogPage.xaml.cs")
L10N = read("src/ui/L10n.cs")
DEV_DSP = read("src/ui/Helpers/DeviceDisplay.cs")
ENGINE = read("src/engine/RuleEngine.cpp")
DISPATCHER = read("src/engine/EventDispatcher.cpp")

PASS = 0
FAIL = 0

def check(name, cond, detail=""):
    global PASS, FAIL
    if cond:
        PASS += 1
        print("[PASS] %s" % name)
    else:
        FAIL += 1
        print("[FAIL] %s %s" % (name, detail))

def resw_value(text, key):
    m = re.search(r'<data name="%s" xml:space="preserve">\s*<value>(.*?)</value>' % re.escape(key), text, re.S)
    return m.group(1) if m else None

# ---- 需求 1：启用此步骤移出编辑表单 ----
# A1: 字段标签 TextBlock 已删除
check("A1 启用此步骤字段标签已移除",
      '<TextBlock Grid.Row="0" Grid.Column="1" Text="启用此步骤"' not in XAML)
# A2: 复选框保留且隐藏
chk_area = XAML[XAML.find('x:Name="ChkActionEnabled"') - 200: XAML.find('x:Name="ChkActionEnabled"') + 400]
check("A2 ChkActionEnabled 保留为 Collapsed 暂存位",
      'x:Name="ChkActionEnabled"' in XAML and 'Visibility="Collapsed"' in chk_area)
# A3: 保存链路仍读隐藏复选框（原值往返）
check("A3 TryCommitActionForm 保留 Enabled 读链",
      "Enabled = ChkActionEnabled.IsChecked == true" in XCS)
# A3b: 编辑回填仍写原值
check("A3b EnterActionEdit 编辑态回填 step.Enabled",
      "ChkActionEnabled.IsChecked = step.Enabled;" in XCS)

# ---- 需求 2：列表启用/禁用更明显 ----
# A4: EditorRow 新属性
check("A4 EditorRow.ShowSelectCheckBox 属性存在",
      "public bool ShowSelectCheckBox" in ROW and "SelectCheckBoxVisibility" in ROW)
# A5: 总览行模板复选框列
check("A5 HlOverviewRowTemplate 行首复选框绑定 SelectCheckBoxVisibility",
      'Visibility="{x:Bind SelectCheckBoxVisibility}"' in XAML)
# A6: 警示色徽章（两个模板）
check("A6a 总览模板禁用徽章警示色胶囊",
      XAML.count('Background="{ThemeResource HlWarningSubtleBrush}"') >= 2
      and XAML.count('Foreground="{ThemeResource HlWarningBrush}" />') >= 2)
check("A6b 条件行模板徽章同步警示色",
      XAML.find('CornerRadius="8" Padding="7,1"') != -1 and
      XAML.count('CornerRadius="8" Padding="7,1"') >= 2)
# A6c: 灰色小字徽章已消失
check("A6c 旧灰色小字徽章已移除",
      '<TextBlock Text="已禁用" FontSize="11" VerticalAlignment="Center"' not in XAML)
# A7: 链列表行带复选框
check("A7 ChainOverviewRows ShowSelectCheckBox = draggable",
      "ShowSelectCheckBox = draggable," in XCS)

# ---- 需求 2b/3：批量控制覆盖拔出链 ----
# A8: 停止链批量工具条
check("A8 StopSelectionBar 工具条存在 + 固定状态 Toast",
      'x:Name="StopSelectionBar"' in XAML and 'x:Name="StatusToastText"' in XAML)
check("A8b 工具条五个按钮 Tag=stop",
      XAML.count('Tag="stop" Click="BtnBatchDisable_Click"') == 1 and
      XAML.count('Tag="stop" Click="BtnBatchEnable_Click"') == 1 and
      XAML.count('Tag="stop" Click="BtnBatchDelete_Click"') == 1 and
      XAML.count('Tag="stop" Click="BtnSelectAll_Click"') == 1 and
      XAML.count('Tag="stop" Click="BtnSelectNone_Click"') == 1)
# A9: BarOf/UpdateSelectionBars 覆盖 stop
check("A9a BarOf stop 分支", '"stop" => StopSelectionBar,' in XCS)
check("A9b UpdateSelectionBars 含 stop",
      re.search(r'foreach \(var kind in new\[\] \{[^}]*"stop"', XCS) is not None)
# A10: RefreshKind stop 分支
check("A10 RefreshKind(\"stop\") 存在", 'case "stop": RefreshChainViews(); break;' in XCS)
# A10b: DeleteRows 已有 stop 分支（既有）
check("A10b DeleteRows stop 分支存在", 'case ("stop", ChainItem it):' in XCS)

# ---- 需求 3：拔出链文案统一 ----
# A11: 旧键/旧文案移除
check("A11a XAML 无「停止时自动包含的动作」", "停止时自动包含的动作" not in XAML)
check("A11b resw 无旧键", "停止时自动包含的动作" not in ZH and "停止时自动包含的动作" not in EN)
# A12: 新键对称
for label, text in (("zh-CN", ZH), ("en-US", EN)):
    v = resw_value(text, "拔出时自动包含的动作")
    check("A12 %s 新键存在" % label, v is not None, "value=%r" % v)
check("A12c XAML 新文案", "拔出时自动包含的动作" in XAML)
# A13: Tip 三键 zh 值为拔出
tips = {
    "Tip.Editor.StopAdd": "拔出时执行",
    "Tip.Editor.StopEdit": "拔出项",
    "Tip.Editor.StopDelete": "拔出项",
}
for key, expect in tips.items():
    v = resw_value(ZH, key) or ""
    check("A13 %s zh=拔出表述" % key, expect in v, "value=%r" % v)
# A14: C# Toast 键与 resw 键一致（拔出）
for key in ("请先选中要编辑的拔出项。", "请先在拔出链上选中要移动的项目。",
            "请先选中要删除的拔出项。", "已删除拔出项。"):
    check("A14 C#/resw 键一致: %s" % key,
          ('L10n.Translate("%s")' % key) in XCS and resw_value(ZH, key) is not None
          and resw_value(EN, key) is not None)

# ---- 第 19 轮：文案统一（项计数 / 断开→拔出） ----
# A15: 概览行计数键统一「 项」（resw 既有带前导空格键），不再用缺失裸键/「附加项」
check("A15a C# 概览计数用「 项」键",
      'L10n.Translate(" 项")' in XCS and 'L10n.Translate("项")' not in XCS
      and 'L10n.Translate("附加项")' not in XCS)
check("A15b resw 裸键「 项」双语对称",
      resw_value(ZH, " 项") is not None and resw_value(EN, " 项") is not None)
# A16: 旧「断开」表述键已移除
check("A16a XAML 无「设备断开时 · 本程序的停止策略」",
      "设备断开时 · 本程序的停止策略" not in XAML)
check("A16b XAML 无「断开时动作/断开时启动的程序」",
      "断开时动作" not in XAML and "断开时启动的程序" not in XAML)
check("A16c resw 无旧「断开」键（双语）",
      "设备断开时 · 本程序的停止策略" not in ZH and "设备断开时 · 本程序的停止策略" not in EN
      and "断开时动作" not in ZH and "断开时动作" not in EN
      and "断开时启动的程序（自定义动作）" not in ZH
      and "断开时启动的程序（自定义动作）" not in EN)
# A17: 新「拔出」表述键双语对称存在
for key in ("设备拔出时 · 本程序的停止策略", "拔出时动作", "拔出时启动的程序（自定义动作）"):
    vz, ve = resw_value(ZH, key), resw_value(EN, key)
    check("A17 新键对称: %s" % key, vz is not None and ve is not None,
          "zh=%r en=%r" % (vz, ve))
# A18: Tip.Editor.DiscAction/DiscCustomApp zh 值为拔出表述
check("A18 DiscAction zh=拔出表述", "设备拔出时" in (resw_value(ZH, "Tip.Editor.DiscAction") or ""))
check("A18b DiscCustomApp zh=拔出表述", "设备拔出后" in (resw_value(ZH, "Tip.Editor.DiscCustomApp") or ""))
# A19: XAML 三处 Tip.Editor.Stop* 内联死文案（竖线后）同步为「拔出项」
check("A19 XAML Stop* Tip 内联文案同步",
      'Tip.Editor.StopAdd|新建一个拔出项' in XAML
      and 'Tip.Editor.StopEdit|编辑选中的拔出项' in XAML
      and 'Tip.Editor.StopDelete|删除选中的拔出项' in XAML)

# A20 (v1.8.3): 启动项导入路径必须压撤销栈（否则保存按钮禁用，需再编辑一次才能保存）
check("A20 导入路径压撤销栈", "if (imported > 0) RecordUndoPoint();" in XCS)
# A20b: 关键草稿修改路径的压栈锚点存在（删除/导入）
check("A20b DeleteRows 压栈", "if (list.Count == 0) return;\n        RecordUndoPoint();" in XCS)
check("A20c 导入后先行判定 imported", "if (imported > 0) RecordUndoPoint();" in XCS
      and XCS.find("if (imported > 0) RecordUndoPoint();") < XCS.find("foreach (var app in importResult.apps)"))

# A21 (v1.8.3 第 22 轮)：SelectorBar 选中指示条宽度由 4 调到 12（选中态 48px）
check("A21 SelectorBar PillWidth=12",
      '<x:Double x:Key="SelectorBarItemPillWidth">12</x:Double>' in STYLES)

# A22：两条链批量工具条移到列表卡片之前（勾选后不被滚出视口）
check("A22a ChainSelectionBar 在启动链列表上方",
      XAML.find('x:Name="ChainSelectionBar"') < XAML.find('<!-- 统一执行链列表'))
check("A22b StopSelectionBar 在拔出链列表上方",
      XAML.find('x:Name="StopSelectionBar"') < XAML.find('<!-- 停止链列表'))

# A23：两个页面卸载时停止 Toast 定时器与动画（防持有控件子树）
check("A23a LogPage 卸载停 Toast",
      "_toastAnimation?.Stop();" in LOGCS and "_toastTimer?.Stop();" in LOGCS)
check("A23b RuleEditorPage 卸载停 Toast",
      "Unloaded += (_, _) =>" in XCS and "_toastTimer?.Stop();" in XCS)

# A24：性能与长期驻留上界
check("A24a L10n 反射属性缓存", "_propCache" in L10N and "ConcurrentDictionary<Type, CachedProps>" in L10N)
check("A24b 日志行显示文案预计算", "ActionText = LogPhrases.T(Action);" in DEV_DSP
      and "public string ActionText { get; }" in DEV_DSP)
check("A24c 规则求值零拷贝(仅 initial 过滤时构造副本)",
      "std::unordered_set<std::wstring> out;" in ENGINE
      and "const std::vector<DeviceInfo>* evalDevices = &devices;" in ENGINE)
check("A24d 事件去重表上界清理", "kMaxTrackedKeys = 2048" in DISPATCHER)

# A25：规则总览展开箭头——直接切换 E70D/E76C 字形，不用 Rotation（默认 CenterPoint=(0,0) 会甩出按钮）
check("A25a 展开箭头按状态切换字形",
      'public string ExpandGlyph => IsExpanded ? "\\uE70D" : "\\uE76C";' in ROW
      and 'Glyph="{x:Bind ExpandGlyph}"' in XAML)
check("A25b 展开箭头不再使用 Rotation", "ExpandGlyphAngle" not in ROW and "Rotation=" not in XAML)

print("\n==== %d passed, %d failed ====" % (PASS, FAIL))
sys.exit(0 if FAIL == 0 else 1)
