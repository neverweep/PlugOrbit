// 文件操作动作测试（第 7 轮，审计 1.10）：纯函数 + 隔离临时目录中的真实文件系统操作。
// 全部写入 %TEMP%\PlugOrbitFileActionTests\ 下独立子目录，只清理本测试创建的条目。
#include "TestCommon.h"
#include "FileAction.h"
#include "ModelJson.h"
#include <windows.h>
#include <shlobj.h>
#include <algorithm>
#include <cwctype>
#include <fstream>
#include <string>

using namespace hl;

namespace {

std::wstring TempRoot() {
    wchar_t buf[MAX_PATH]{};
    const DWORD n = ::GetTempPathW(MAX_PATH, buf);
    return std::wstring(buf, n) + L"PlugOrbitFileActionTests";
}

// 清理测试隔离目录（仅在 %TEMP%\PlugOrbitFileActionTests 下）
void CleanupTree(const std::wstring& dir) {
    const std::wstring pattern = dir + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE h = ::FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        const std::wstring p = dir + L"\\" + name;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            CleanupTree(p);
            ::RemoveDirectoryW(p.c_str());
        } else {
            ::DeleteFileW(p.c_str());
        }
    } while (::FindNextFileW(h, &fd));
    ::FindClose(h);
    ::RemoveDirectoryW(dir.c_str());
}

bool Exists(const std::wstring& path) {
    return ::GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool EnsureTestDir(const std::wstring& dir) {
    if (Exists(dir)) CleanupTree(dir);
    // SHCreateDirectoryExW 自动建父链（%TEMP%\PlugOrbitFileActionTests 及子目录）
    return ::SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr) == ERROR_SUCCESS;
}

bool WriteFileText(const std::wstring& path, const std::string& text) {
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f << text;
    return f.good();
}

bool ReadFileText(const std::wstring& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

bool EqNoCase(const std::wstring& a, const std::wstring& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::towlower(a[i]) != std::towlower(b[i])) return false;
    return true;
}

} // namespace

// ---------------------------------------------------------------- 纯函数

TTEST(fileaction_normalize_expands_env) {
    std::wstring out;
    EXPECT(FileAction::NormalizePath(L"%TEMP%\\PlugOrbitFileActionTests\\a.txt", out));
    EXPECT(out.find(L"PlugOrbitFileActionTests\\a.txt") != std::wstring::npos);
    EXPECT(out.find(L"%TEMP%") == std::wstring::npos);
    return true;
}

TTEST(fileaction_validate_rejects_unsafe_paths) {
    std::wstring err;
    EXPECT(!FileAction::NormalizePath(L"", err) || !FileAction::ValidatePath(L"", err));
    EXPECT(!FileAction::ValidatePath(L"C:\\", err));
    EXPECT(!FileAction::ValidatePath(L"C:\\Windows\\a*b.txt", err));
    EXPECT(!FileAction::ValidatePath(L"C:\\Windows\\a?.txt", err));
    EXPECT(FileAction::ValidatePath(L"%TEMP%\\PlugOrbitFileActionTests\\ok.txt", err));
    return true;
}

TTEST(fileaction_path_within_case_insensitive) {
    EXPECT(FileAction::IsPathWithin(L"C:\\Backup", L"c:\\backup\\sub\\a.txt"));
    EXPECT(FileAction::IsPathWithin(L"C:\\Backup", L"C:\\Backup"));
    EXPECT(!FileAction::IsPathWithin(L"C:\\Backup", L"C:\\Backup2\\a.txt"));
    return true;
}

TTEST(fileaction_json_roundtrip_fields) {
    RuleConfig r;
    r.id = L"file_rule";
    ActionStep s;
    s.kind = ActionStepKind::FileOperation;
    s.fileOp = 1;
    s.fileSource = L"%USERPROFILE%\\Docs";
    s.fileDestination = L"D:\\Backup\\Docs";
    s.fileOverwrite = true;
    s.fileCreateDirs = false;
    r.addAction(s);
    const std::string json = modeljson::ruleToJson(r).dump();
    EXPECT(json.find("\"file_operation\"") != std::string::npos);
    json::Json parsed;
    std::string jerr;
    EXPECT(json::Json::parse(json, parsed, jerr));
    RuleConfig back;
    std::wstring werr;
    EXPECT(modeljson::ruleFromJson(parsed, back, werr));
    EXPECT(back.actionsOf(ChainPhase::Start).size() == 1);
    EXPECT(back.actionsOf(ChainPhase::Start)[0].kind == ActionStepKind::FileOperation);
    EXPECT(back.actionsOf(ChainPhase::Start)[0].fileOp == 1);
    EXPECT(back.actionsOf(ChainPhase::Start)[0].fileSource == L"%USERPROFILE%\\Docs");
    EXPECT(back.actionsOf(ChainPhase::Start)[0].fileOverwrite);
    EXPECT(!back.actionsOf(ChainPhase::Start)[0].fileCreateDirs);
    return true;
}

// ---------------------------------------------------------------- 真实文件系统

TTEST(fileaction_copy_file_no_overwrite_and_create_dirs) {
    const std::wstring root = TempRoot() + L"\\copy_file";
    EXPECT(EnsureTestDir(root));
    const std::wstring src = root + L"\\src.txt";
    const std::wstring dst = root + L"\\nested\\deep\\dst.txt";
    EXPECT(WriteFileText(src, "hello"));

    FileActionRequest req;
    req.kind = FileActionKind::CopyFile;
    req.source = src;
    req.destination = dst;
    req.createDirs = true;
    auto res = FileAction::Execute(req);
    EXPECT(res.ok);
    EXPECT(res.filesProcessed == 1);
    std::string content;
    EXPECT(ReadFileText(dst, content) && content == "hello");

    // overwrite=false：重复复制应失败且不改动目标
    EXPECT(WriteFileText(dst, "KEEP"));
    auto again = FileAction::Execute(req);
    EXPECT(!again.ok);
    EXPECT(ReadFileText(dst, content) && content == "KEEP");

    req.overwrite = true;
    auto forced = FileAction::Execute(req);
    EXPECT(forced.ok);
    EXPECT(ReadFileText(dst, content) && content == "hello");
    CleanupTree(root);
    return true;
}

TTEST(fileaction_copy_directory_recursive) {
    const std::wstring root = TempRoot() + L"\\copy_dir";
    EXPECT(EnsureTestDir(root));
    EXPECT(::SHCreateDirectoryExW(nullptr, (root + L"\\src\\sub").c_str(), nullptr) == ERROR_SUCCESS);
    EXPECT(WriteFileText(root + L"\\src\\a.txt", "A"));
    EXPECT(WriteFileText(root + L"\\src\\sub\\b.txt", "B"));

    FileActionRequest req;
    req.kind = FileActionKind::CopyDirectory;
    req.source = root + L"\\src";
    req.destination = root + L"\\dst";
    auto res = FileAction::Execute(req);
    EXPECT(res.ok);
    EXPECT(res.filesProcessed == 2);
    std::string content;
    EXPECT(ReadFileText(root + L"\\dst\\a.txt", content) && content == "A");
    EXPECT(ReadFileText(root + L"\\dst\\sub\\b.txt", content) && content == "B");

    // 防自嵌套：目标位于源内部必须拒绝
    req.destination = root + L"\\src\\inside";
    auto nested = FileAction::Execute(req);
    EXPECT(!nested.ok);
    EXPECT(nested.error.find(L"inside the source") != std::wstring::npos);
    CleanupTree(root);
    return true;
}

TTEST(fileaction_move_file_and_create_directory) {
    const std::wstring root = TempRoot() + L"\\move_mkdir";
    EXPECT(EnsureTestDir(root));
    const std::wstring src = root + L"\\a.txt";
    const std::wstring dst = root + L"\\out\\b.txt";
    EXPECT(WriteFileText(src, "MOVE"));

    FileActionRequest mv;
    mv.kind = FileActionKind::MoveFile;
    mv.source = src;
    mv.destination = dst;
    auto r1 = FileAction::Execute(mv);
    EXPECT(r1.ok);
    EXPECT(!Exists(src));
    std::string content;
    EXPECT(ReadFileText(dst, content) && content == "MOVE");

    FileActionRequest mk;
    mk.kind = FileActionKind::CreateDirectory;
    mk.destination = root + L"\\x\\y\\z";
    auto r2 = FileAction::Execute(mk);
    EXPECT(r2.ok);
    EXPECT(Exists(root + L"\\x\\y\\z"));
    // 幂等：目录已存在仍成功
    EXPECT(FileAction::Execute(mk).ok);
    CleanupTree(root);
    return true;
}

TTEST(fileaction_cancel_stops_execution) {
    const std::wstring root = TempRoot() + L"\\cancel";
    EXPECT(EnsureTestDir(root));
    const std::wstring src = root + L"\\a.txt";
    EXPECT(WriteFileText(src, "A"));
    FileActionRequest req;
    req.kind = FileActionKind::CopyFile;
    req.source = src;
    req.destination = root + L"\\b.txt";
    auto res = FileAction::Execute(req, []() { return true; });
    EXPECT(!res.ok);
    EXPECT(EqNoCase(res.error, L"Cancelled"));
    EXPECT(!Exists(root + L"\\b.txt"));
    CleanupTree(root);
    return true;
}
