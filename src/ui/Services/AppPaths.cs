using System.Text.Json;
using System.Text.Json.Nodes;

namespace PlugOrbit.Services;

/// <summary>
/// 程序数据目录的统一口径：配置（config\rules.json）与日志/诊断文件（logs\）
/// 都跟随 exe 所在目录，不再向 %LOCALAPPDATA%\PlugOrbit 或注册表写入运行期数据。
/// 语言与主题保存在 config\rules.json 的 settings 节点（与 daemon ConfigManager 一致）。
/// </summary>
public static class AppPaths
{
    /// <summary>程序目录（exe 所在目录，与 daemon 的 utils::GetModuleDir() 一致）。</summary>
    public static string BaseDir => AppContext.BaseDirectory.TrimEnd('\\', '/');

    /// <summary>配置目录：HL_CONFIG_DIR 覆盖优先，否则 exe 同级 config\。</summary>
    public static string ConfigDir
    {
        get
        {
            var dir = Environment.GetEnvironmentVariable("HL_CONFIG_DIR");
            if (!string.IsNullOrWhiteSpace(dir)) return dir.TrimEnd('\\', '/');
            return Path.Combine(BaseDir, "config");
        }
    }

    /// <summary>daemon 读写的主配置文件。</summary>
    public static string ConfigPath => Path.Combine(ConfigDir, "rules.json");

    /// <summary>默认日志目录：exe 同级 logs\。</summary>
    public static string LogsDir => Path.Combine(BaseDir, "logs");

    /// <summary>旧版诊断目录（%LOCALAPPDATA%\PlugOrbit）：仅用于卸载清理残留，不再写入。</summary>
    public static string LegacyDataDir => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "PlugOrbit");

    /// <summary>诊断文件路径：exe 同级 logs\&lt;filename&gt;（目录按需创建）。</summary>
    public static string DiagPath(string fileName)
    {
        Directory.CreateDirectory(LogsDir);
        return Path.Combine(LogsDir, fileName);
    }

    /// <summary>读取 config\rules.json 中 settings[key]（字符串）；缺失/损坏返回空串。</summary>
    public static string ReadSetting(string key)
    {
        try
        {
            var path = ConfigPath;
            if (!File.Exists(path)) return "";
            using var doc = JsonDocument.Parse(File.ReadAllText(path));
            if (!doc.RootElement.TryGetProperty("settings", out var s) ||
                s.ValueKind != JsonValueKind.Object) return "";
            if (!s.TryGetProperty(key, out var v) || v.ValueKind != JsonValueKind.String) return "";
            return v.GetString() ?? "";
        }
        catch { return ""; }
    }

    /// <summary>
    /// 只更新 config\rules.json 中 settings[key] 的字符串值，保留其余键。
    /// 供语言/主题的本地即时生效（daemon 运行时优先走 IPC 保存，避免并发覆盖）。
    /// </summary>
    public static void WriteSetting(string key, string value)
    {
        try
        {
            var path = ConfigPath;
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            JsonObject root;
            if (File.Exists(path))
            {
                root = JsonNode.Parse(File.ReadAllText(path)) as JsonObject ?? new JsonObject();
            }
            else root = new JsonObject();
            var settings = root["settings"] as JsonObject ?? new JsonObject();
            settings[key] = value;
            root["settings"] = settings;
            File.WriteAllText(path, root.ToJsonString(new JsonSerializerOptions { WriteIndented = true }));
        }
        catch { /* 配置不可写时保持本次会话设置 */ }
    }
}
