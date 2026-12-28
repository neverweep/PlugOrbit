# 编译说明

> 当前架构：C# WinUI 3 主程序 + C++17 daemon。两条构建链分别产出 `release\PlugOrbit.exe` 与 `release\PlugOrbit.Daemon.exe`。旧 D2D 单 EXE 的 `build-vs\...\PlugOrbit.exe` 已不再生成。

## 前置条件

| 依赖 | 要求 | 获取方式 |
| --- | --- | --- |
| .NET SDK | 10.0 或更高（验证环境 11.0.101） | 系统安装；`dotnet --version` 可检查 |
| C++ 工具链 | VS2026「使用 C++ 的桌面开发」+ CMake 3.20+；或 `D:\PlugOrbit\tools` 便携工具链 | `build.bat` 自动选择，优先便携工具链 |
| Windows App SDK NuGet 包 | `Microsoft.WindowsAppSDK 1.8.260804001`、`Microsoft.Windows.SDK.BuildTools 10.0.26100.4654` 及其依赖 | `download-packages.bat` 预下载到 `packages-cache\`；`NuGet.config` 本地源优先 |
| 目标框架 / 系统 | `net10.0-windows10.0.19041.0`，最低 Windows 10 1809 x64 | 非打包 WinUI 3 桌面应用 |

离线构建：先运行 `download-packages.bat`，看到 `Done. 15 packages in packages-cache` 后再构建。

## 方式一：一键构建（推荐）

```bat
build-all.bat
```

执行顺序：

1. 停止本仓库目录下正在运行的 `PlugOrbit.exe` / `PlugOrbit.Daemon.exe`，避免 EXE 被占用。
2. 调用 `build.bat`：配置 CMake、编译 daemon、运行 146 个 C++ 单元测试，POST_BUILD 把 daemon 同步到 `release\`。
3. 调用 `build-ui.bat /NoPause`：`dotnet build PlugOrbit.UI.csproj -c Release`，把自包含运行时复制到 `release\`。
4. 同步 `config\rules.default.json` 到 `release\config\`（不覆盖已有的 `rules.json`）。
5. 校验 `release\` 关键产物，启动主程序做 IPC 冒烟检查，随后关闭本次启动的进程。

可选参数：

```bat
build-all.bat /NoSmoke   :: 跳过启动冒烟检查
build-all.bat /NoPause   :: 失败后不暂停，适合 CI
```

日志：`build-all.log`（步骤汇总）、`build-ui.log`（dotnet 详细输出）。

## 方式二：分别构建

### 2.1 C++ daemon 与单元测试

```bat
build.bat
```

工具链选择逻辑：

1. 存在 `D:\PlugOrbit\tools\w64devkit` 与 `D:\PlugOrbit\tools\cmake-extract` 时使用 MinGW + CMake。
2. 否则通过 `vswhere` 查找 VS2026，使用 VS 自带 CMake。

等价手动命令（便携工具链）：

```bat
set PATH=D:\PlugOrbit\tools\w64devkit\w64devkit\bin;D:\PlugOrbit\tools\cmake-extract\cmake-4.5.2-windows-x86_64\bin;%PATH%
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release -DHL_BUILD_TESTS=ON -DHL_BUILD_TEST_TARGET=ON
cmake --build build --parallel 4
build\PlugOrbitTests.exe
```

等价手动命令（VS2026 / MSVC）：

```bat
cmake -S . -B build-vs -G "Visual Studio 18 2026" -A x64 -DHL_BUILD_TESTS=ON -DHL_BUILD_TEST_TARGET=ON
cmake --build build-vs --config Release --parallel 4
build-vs\Release\PlugOrbitTests.exe
```

产物：

| 工具链 | Daemon | 单元测试 |
| --- | --- | --- |
| 便携工具链 | `build\bin\PlugOrbit.Daemon.exe` | `build\PlugOrbitTests.exe` |
| VS2026 | `build-vs\bin\Release\PlugOrbit.Daemon.exe` | `build-vs\Release\PlugOrbitTests.exe` |

CMake 的 POST_BUILD 会自动把 daemon 复制到 `release\PlugOrbit.Daemon.exe`。单元测试当前 146 个（基线 136 + 第 1 轮命令执行器 10）。

MSVC 注意：`app.rc` 已嵌入 manifest，CMake 为 MSVC 目标关闭了链接器自动生成 manifest，避免 `MANIFEST` 资源重复；宽字符入口与 `/utf-8` 已在 CMakeLists 统一处理。

### 2.2 C# WinUI 3 主程序

```bat
build-ui.bat
```

内部执行：

```bat
dotnet build PlugOrbit.UI.csproj -c Release -v:m
xcopy /E /Y /D bin\Release\net10.0-windows10.0.19041.0\win-x64\* release\
```

产物目录：`bin\Release\net10.0-windows10.0.19041.0\win-x64\`，同步到 `release\` 的关键文件包括 `PlugOrbit.exe`、`PlugOrbit.dll`、`PlugOrbit.pri`、`PlugOrbit.ico` 以及 Windows App SDK 运行时 DLL。

## 产物矩阵

| 文件 | 来源 | 说明 |
| --- | --- | --- |
| `release\PlugOrbit.exe` | `build-ui.bat` | WinUI 3 主程序，用户唯一入口 |
| `release\PlugOrbit.Daemon.exe` | `build.bat` / CMake POST_BUILD | 无界面后台托盘服务 |
| `release\PlugOrbit.ico` | csproj `None Include` | 任务栏 / 标题栏图标 |
| `release\PlugOrbit.pri` | WinUI XAML 编译 | 资源索引；缺失会导致启动崩溃，不能删 |
| `release\config\rules.default.json` | `build-all.bat` 从 `config\` 同步 | 配置回退模板 |
| `release\config\rules.json` | 用户数据 | 构建脚本不会覆盖 |

## 常见编译问题

| 现象 | 原因与处理 |
| --- | --- |
| `WMC0141: Style BasedOn property must be a Style, not 'ThemeResourceExtension'` | `Style.BasedOn` 只能用 `{StaticResource ...}`；见 `docs/UI_DESIGN_SYSTEM.md` |
| `CS5001` 没有入口 / XAML 编译 Pass2 崩溃 | `src\ui\App.xaml` 必须在 csproj 中显式声明为 `ApplicationDefinition`，不能当 `Page` |
| XAML 输出路径翻倍（`WMC9999` / 空 `.g.cs`） | csproj 已把 `BaseIntermediateOutputPath` / `BaseOutputPath` 绝对化，勿改回相对路径 |
| 启动即崩溃、找不到资源 | `.pri` 未随 exe 复制；确认 `WindowsAppSDKSelfContained=true` 且未设置 `EnableCoreMrtTooling=false` |
| NuGet 还原失败 | 先运行 `download-packages.bat`；`NuGet.config` 中 `local` 源优先 |
| daemon 复制失败 / 文件被占用 | 先关闭正在运行的 `PlugOrbit.exe` 与 `PlugOrbit.Daemon.exe`，或直接用 `build-all.bat` |
| 中文乱码 | 源码 UTF-8；MSVC 已加 `/utf-8`，PowerShell 脚本按 UTF-8 BOM 保存 |
