// MSIX 打包应用启动路径的纯逻辑测试（不真启动应用，只测判定与解析）。
#include "TestCommon.h"
#include "ProcessLauncher.h"
#include "Utils.h"
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace hl;

// WindowsApps 路径判定：必须放行受保护目录，同时不影响普通路径。
TTEST(msix_path_detection) {
    EXPECT(ProcessLauncher::IsMsixPackagedPath(
        L"C:\\Program Files\\WindowsApps\\Pkg_123\\app\\App.exe"));
    EXPECT(ProcessLauncher::IsMsixPackagedPath(
        L"c:\\program files\\windowsapps\\pkg_123\\app\\app.exe"));   // 大小写不敏感
    EXPECT(!ProcessLauncher::IsMsixPackagedPath(
        L"C:\\Program Files\\SomeApp\\app.exe"));
    EXPECT(!ProcessLauncher::IsMsixPackagedPath(L""));
    EXPECT(!ProcessLauncher::IsMsixPackagedPath(L"WindowsApps\\pkg\\a.exe"));  // 无前导反斜杠，不是完整路径
    // 正斜杠形式（JSON 导入/跨工具配置）同样应识别为 MSIX 路径
    EXPECT(ProcessLauncher::IsMsixPackagedPath(
        L"C:/Program Files/WindowsApps/Pkg_123/app/App.exe"));
    return true;
}

// 从 AppxManifest.xml 推导 AUMID：{PackageFamilyName}!{Application Id}。
// 面向两种常见清单写法（属性顺序不同、单/双 Application 节点）都验证。
TTEST(msix_aumid_derivation) {
    const std::wstring tmp = utils::GetModuleDir() + L"\\_msix_test_" +
                             std::to_wstring(GetCurrentProcessId());
    const std::wstring pkgDir = tmp + L"\\WindowsApps\\Fake.Pkg_abc123\\app";
    fs::create_directories(pkgDir);

    auto writeManifest = [&](const std::string& body) {
        std::ofstream ofs(utils::WideToUtf8(tmp + L"\\WindowsApps\\Fake.Pkg_abc123\\AppxManifest.xml"),
                          std::ios::binary | std::ios::trunc);
        ofs << body;
    };

    // 1) 标准写法：Id 紧跟 <Application
    writeManifest(
        "<?xml version=\"1.0\"?><Package><Applications>"
        "<Application Id=\"MyApp\" Executable=\"app\\Fake.exe\" EntryPoint=\"Windows.FullTrustApplication\">"
        "</Application></Applications></Package>");
    EXPECT(ProcessLauncher::ResolveMsixAumid(pkgDir + L"\\Fake.exe") ==
           L"Fake.Pkg_abc123!MyApp");

    // 2) 属性顺序颠倒（Executable 在 Id 之前），且存在 Applications 容器干扰
    writeManifest(
        "<?xml version=\"1.0\"?><Package><Applications>"
        "<Application Executable=\"app\\Fake.exe\" EntryPoint=\"Windows.FullTrustApplication\" Id=\"SecondId\">"
        "</Application></Applications></Package>");
    EXPECT(ProcessLauncher::ResolveMsixAumid(pkgDir + L"\\Fake.exe") ==
           L"Fake.Pkg_abc123!SecondId");

    // 2b) WindowsApps 真实目录名是「包全名」PackageFullName：
    //     <Name>_<Version>_<Arch>__<PublisherId>，必须折算成包族名 <Name>_<PublisherId>。
    //     直接拿全名当族名会拼出非法 AUMID（ActivateApplication 返回 E_INVALIDARG）。
    const std::wstring fullName = L"Fake.Pkg_1.2.3.0_x64__abc123";
    const std::wstring fullPkgDir = tmp + L"\\WindowsApps\\" + fullName + L"\\app";
    fs::create_directories(fullPkgDir);
    {
        std::ofstream ofs(utils::WideToUtf8(tmp + L"\\WindowsApps\\" + fullName + L"\\AppxManifest.xml"),
                          std::ios::binary | std::ios::trunc);
        ofs << "<?xml version=\"1.0\"?><Package><Applications>"
               "<Application Id=\"MyApp\" Executable=\"app\\Fake.exe\"></Application>"
               "</Applications></Package>";
    }
    EXPECT(ProcessLauncher::ResolveMsixAumid(fullPkgDir + L"\\Fake.exe") ==
           L"Fake.Pkg_abc123!MyApp");
    // 2c) 正斜杠路径同样应折算 AUMID
    {
        std::wstring fwd = fullPkgDir + L"\\Fake.exe";
        for (wchar_t& ch : fwd) if (ch == L'\\') ch = L'/';
        EXPECT(ProcessLauncher::ResolveMsixAumid(fwd) == L"Fake.Pkg_abc123!MyApp");
    }

    // 3) 清单缺失：返回空串而不是崩溃
    fs::remove(tmp + L"\\WindowsApps\\Fake.Pkg_abc123\\AppxManifest.xml");
    EXPECT(ProcessLauncher::ResolveMsixAumid(pkgDir + L"\\Fake.exe").empty());

    // 4) 非 WindowsApps 路径：直接返回空串（不走激活分支）
    EXPECT(ProcessLauncher::ResolveMsixAumid(L"C:\\Windows\\System32\\notepad.exe").empty());

    // 5) exe 存在性判定：不存在的路径 launch 必须给出明确错误而不是尝试激活
    ApplicationConfig app;
    app.name = L"不存在";
    app.path = tmp + L"\\WindowsApps\\Fake.Pkg_abc123\\nope.exe";
    LaunchResult r = ProcessLauncher::launch(app);
    EXPECT(!r.success);
    EXPECT(r.error.find(L"EXE not found") != std::wstring::npos);

    // 6) MSIX 路径 + runAsAdmin：明确拒绝（WindowsApps 应用不支持直接提权启动）
    { std::ofstream touch(utils::WideToUtf8(pkgDir + L"\\Fake.exe"), std::ios::binary); touch << "x"; }
    app.path = pkgDir + L"\\Fake.exe";
    app.runAsAdmin = true;
    LaunchResult ri = ProcessLauncher::launch(app);
    EXPECT(!ri.success);
    EXPECT(ri.error.find(L"MSIX apps cannot be launched elevated") != std::wstring::npos);

    std::error_code ec;
    fs::remove_all(tmp, ec);
    return true;
}

// 提权启动经 ShellExecuteExW(runas)：lpParameters 只能含参数，不能重复拼入 EXE 路径。
TTEST(elevated_params_exclude_exe_path) {
    ApplicationConfig a;
    a.path = L"C:\\Program Files\\Demo\\demo.exe";
    a.arguments = L"--foo \"bar baz\"";
    const std::wstring p = ProcessLauncher::BuildElevatedParameters(a);
    EXPECT(p == L"--foo \"bar baz\"");
    EXPECT(p.find(L"demo.exe") == std::wstring::npos);
    a.arguments.clear();
    EXPECT(ProcessLauncher::BuildElevatedParameters(a).empty());
    return true;
}

// waitForExit（waitForProcess 条目语义的引擎消费基础）：
// 真实进程（ping -n 模拟长任务）验证「退出前超时返回 false、退出后返回 true」。
TTEST(wait_for_exit_times_out_and_confirms) {
    // 1) 短超时等长任务：超时返回 false（ping 3 秒 > 等待 300ms）
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"cmd.exe /d /c ping -n 3 127.0.0.1 > NUL";
    std::vector<wchar_t> buf(cmd.begin(), cmd.end()); buf.push_back(L'\0');
    EXPECT(CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE,
                          CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi));
    EXPECT(!ProcessLauncher::waitForExit(pi.dwProcessId, 300, nullptr));   // 超时
    // 2) 继续等满剩余时间：进程退出后返回 true
    EXPECT(ProcessLauncher::waitForExit(pi.dwProcessId, 5000, nullptr));
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    // 3) 已退出进程：立即 true（不阻塞）
    EXPECT(ProcessLauncher::waitForExit(pi.dwProcessId, 200, nullptr));
    // 4) 不存在的 PID：OpenProcess 失败 → true（无法等待=不阻塞）
    EXPECT(ProcessLauncher::waitForExit(0x7FFFFFF0, 100, nullptr));
    // 5) PID=0：直接 true
    EXPECT(ProcessLauncher::waitForExit(0, 100, nullptr));
    return true;
}

// waitForExit 超时钳制：负数/0 统一收敛到 budget=0，循环不执行 → 按「没等到」返回 false。
// 用测试进程自身（必然存活、OpenProcess 必然成功）保证确定性；
// 不存在 PID 走 OpenProcess 失败→true（无法等待=不阻塞）路径，已在上一用例覆盖。
TTEST(wait_for_exit_clamps_timeout) {
    EXPECT(!ProcessLauncher::waitForExit(GetCurrentProcessId(), -5, nullptr));
    EXPECT(!ProcessLauncher::waitForExit(GetCurrentProcessId(), 0, nullptr));
    return true;
}

void registerLauncherTests() {}
