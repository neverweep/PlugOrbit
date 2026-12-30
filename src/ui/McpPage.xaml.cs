using PlugOrbit.Helpers;
using PlugOrbit.Models;
using PlugOrbit.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace PlugOrbit;

/// <summary>
/// MCP 页面（v1.8.2）：从设置页拆出的独立页，位于左侧导航「设置」上方。
/// 配置项：启用开关 / 端口 / Token + 测试连接；草稿+保存流程与设置页一致：
/// 修改先落工作副本，点「保存设置」才写 daemon（settings.update），「放弃更改」回滚。
/// </summary>
public sealed partial class McpPage : Page
{
    /// <summary>与其它页面同一个服务实例（daemon 在线走 IPC，离线回退内存演示源）。</summary>
    private readonly ILauncherService _service = LauncherServiceProvider.Shared;

    private Settings _draft = new();
    private bool _dirty;
    private bool _syncing;

    public McpPage()
    {
        InitializeComponent();
        TxtMcpPort.TextChanged += MarkDirty;
        TxtMcpToken.TextChanged += MarkDirty;
    }

    protected override void OnNavigatedTo(Microsoft.UI.Xaml.Navigation.NavigationEventArgs e)
    {
        base.OnNavigatedTo(e);
        if (!_dirty) LoadDraft();
    }

    private void MarkDirty(object sender, object e)
    {
        if (_syncing) return;
        ReadControlsIntoDraft();
        SetDirty(true);
        UpdatePrompt();
    }

    private void SetDirty(bool dirty)
    {
        _dirty = dirty;
        BtnSave.IsEnabled = dirty;
        BtnRevert.IsEnabled = dirty;
        TxtStatus.Text = L10n.Translate(dirty ? "有未保存的修改" : "已与配置文件同步");
    }

    private void LoadDraft()
    {
        _draft = _service.GetSettings();
        _syncing = true;
        TglMcp.IsOn = _draft.McpEnabled;
        TxtMcpPort.Text = _draft.McpPort.ToString();
        TxtMcpToken.Text = _draft.McpToken;
        UpdateMcpStatus();
        UpdatePrompt();
        _syncing = false;
        SetDirty(false);
    }

    private void ReadControlsIntoDraft()
    {
        _draft.McpEnabled = TglMcp.IsOn;
        _draft.McpPort = int.TryParse(TxtMcpPort.Text.Trim(), out int p) ? p : 9377;
        _draft.McpToken = TxtMcpToken.Text.Trim();
    }

    /// <summary>MCP 状态行文案：按草稿开关拼装预期描述（真实状态以「测试连接」实测为准）。</summary>
    private void UpdateMcpStatus()
    {
        TxtMcpStatus.Text = TglMcp.IsOn
            ? L10n.Translate("将在保存后监听 http://127.0.0.1:") + TxtMcpPort.Text.Trim() +
              (string.IsNullOrWhiteSpace(TxtMcpToken.Text) ? "" : L10n.Translate("（带 Token 鉴权）"))
            : L10n.Translate("已关闭，外部 agent 无法访问规则接口");
    }

    /// <summary>开关切换（进草稿，随「保存设置」落盘生效；同步刷新状态行）。</summary>
    private void TglMcp_Toggled(object sender, RoutedEventArgs e)
    {
        if (_syncing) return;
        ReadControlsIntoDraft();
        SetDirty(true);
        UpdateMcpStatus();
        UpdatePrompt();
    }

    private async void BtnSave_Click(object sender, RoutedEventArgs e)
    {
        ReadControlsIntoDraft();
        BtnSave.IsEnabled = false;
        try
        {
            // settings.update 是同步 IPC：放后台线程执行，避免 daemon 忙时卡住 UI 线程
            await Task.Run(() => _service.SaveSettings(_draft));
        }
        catch (Exception ex)
        {
            TxtStatus.Text = L10n.Translate("保存失败：") + ex.Message;
            BtnSave.IsEnabled = true;
            return;
        }
        SetDirty(false);
        TxtStatus.Text = L10n.Translate("设置已保存");
    }

    private void BtnRevert_Click(object sender, RoutedEventArgs e) => LoadDraft();

    /// <summary>
    /// 测试连接：向 127.0.0.1:{port} 发一次 MCP initialize（JSON-RPC），按响应判定可达性。
    /// Token 用当前输入框的值（未保存也能测）。
    /// </summary>
    private async void BtnMcpTest_Click(object sender, RoutedEventArgs e)
    {
        if (!int.TryParse(TxtMcpPort.Text.Trim(), out int port) || port < 1 || port > 65535)
        {
            TxtMcpStatus.Text = L10n.Translate("请输入 1-65535 之间的端口号");
            return;
        }
        BtnMcpTest.IsEnabled = false;
        TxtMcpStatus.Text = L10n.Translate("正在连接……");
        try
        {
            // 注意：必须全程 await 异步等待（见 SettingsPage 原实现注释：
            // 在 Task.Run 里同步阻塞 WinRT 网络栈会让续体无法回来，永远停在「正在连接……」）。
            var (ok, detail) = await McpProbeAsync(port, TxtMcpToken.Text.Trim());
            TxtMcpStatus.Text = ok
                ? L10n.Translate("连接成功：") + detail
                : L10n.Translate("连接失败：") + detail;
        }
        finally
        {
            BtnMcpTest.IsEnabled = true;
        }
    }

    /// <summary>按当前端口/Token/启用状态生成给 AI 代理的完整提示词（草稿即时同步）。</summary>
    private void UpdatePrompt()
    {
        var port = int.TryParse(TxtMcpPort.Text.Trim(), out int p) ? p : 9377;
        var addr = "127.0.0.1:" + port;
        var sb = new System.Text.StringBuilder();
        sb.Append(L10n.Translate("PlugOrbit 是硬件事件驱动的自动化工具，MCP 服务器地址是 "));
        sb.Append(addr);
        sb.Append(L10n.Translate("，接口 URL：http://"));
        sb.Append(addr);
        sb.Append(L10n.Translate("/，你可以使用 MCP 工具操作、编辑规则。"));
        sb.Append('\n');
        sb.Append(L10n.Translate("可用能力：查询设备与规则、创建/修改/删除规则、试运行与诊断、启停监控与场景切换。"));
        if (!string.IsNullOrWhiteSpace(TxtMcpToken.Text))
        {
            sb.Append('\n');
            sb.Append(L10n.Translate("鉴权方式：Bearer Token（请在 MCP 客户端配置 Authorization 头）。"));
        }
        if (!TglMcp.IsOn)
        {
            sb.Append('\n');
            sb.Append(L10n.Translate("注意：MCP 接口当前未启用，请先在上方开启并保存设置。"));
        }
        TxtMcpPrompt.Text = sb.ToString();
    }

    /// <summary>一键复制整段提示词到剪贴板。</summary>
    private void BtnCopyPrompt_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            var dp = new Windows.ApplicationModel.DataTransfer.DataPackage();
            dp.SetText(TxtMcpPrompt.Text);
            Windows.ApplicationModel.DataTransfer.Clipboard.SetContent(dp);
            TxtCopyStatus.Text = L10n.Translate("提示词已复制到剪贴板");
        }
        catch (Exception ex)
        {
            TxtCopyStatus.Text = L10n.Translate("复制失败：") + ex.Message;
        }
    }

    /// <summary>发一次 MCP initialize 探测。返回 (是否成功, 服务器描述或错误)。</summary>
    private static async Task<(bool Ok, string Detail)> McpProbeAsync(int port, string token)
    {
        try
        {
            using var client = new System.Net.Http.HttpClient { Timeout = TimeSpan.FromSeconds(3) };
            if (!string.IsNullOrEmpty(token))
                client.DefaultRequestHeaders.Authorization =
                    new System.Net.Http.Headers.AuthenticationHeaderValue("Bearer", token);
            const string body = """{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}""";
            using var content = new System.Net.Http.StringContent(body,
                System.Text.Encoding.UTF8, "application/json");
            using var resp = await client.PostAsync($"http://127.0.0.1:{port}/", content);
            var text = await resp.Content.ReadAsStringAsync();
            if (!resp.IsSuccessStatusCode) return (false, $"HTTP {(int)resp.StatusCode} {text}");
            using var doc = System.Text.Json.JsonDocument.Parse(text);
            string server = "";
            if (doc.RootElement.TryGetProperty("result", out var r) &&
                r.TryGetProperty("serverInfo", out var si) &&
                si.TryGetProperty("name", out var n))
            {
                server = n.GetString() ?? "";
                if (si.TryGetProperty("version", out var v)) server += " " + v.GetString();
            }
            return (true, server);
        }
        catch (Exception ex)
        {
            return (false, ex.Message);
        }
    }
}
