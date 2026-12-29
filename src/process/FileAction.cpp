#include "FileAction.h"
#include <algorithm>
#include <cwctype>
#include <vector>

namespace hl {

namespace {

constexpr int kMaxDepth = 32;
constexpr int kMaxFiles = 100000;

std::wstring LastErrorText(DWORD err) {
    if (err == 0) return L"";
    wchar_t* buf = nullptr;
    const DWORD n = ::FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, err, 0, reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    std::wstring text;
    if (buf && n > 0) {
        text.assign(buf, n);
        ::LocalFree(buf);
        while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n')) text.pop_back();
    }
    return L"Win32 error " + std::to_wstring(err) + (text.empty() ? L"" : L": " + text);
}

bool EqualNoCase(const std::wstring& a, const std::wstring& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::towlower(a[i]) != std::towlower(b[i])) return false;
    }
    return true;
}

// 去掉目录路径尾部的反斜杠（盘根 C:\ 保留）
std::wstring TrimTrailingSlash(std::wstring p) {
    while (p.size() > 3 && p.back() == L'\\') p.pop_back();
    return p;
}

// 递归创建目录及其父目录；已存在目录视为成功。
DWORD EnsureDirectory(const std::wstring& dir) {
    if (dir.empty()) return ERROR_INVALID_PARAMETER;
    const DWORD attr = ::GetFileAttributesW(dir.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES) {
        return (attr & FILE_ATTRIBUTE_DIRECTORY) ? ERROR_SUCCESS : ERROR_ALREADY_EXISTS;
    }
    // 先建父目录
    const size_t pos = dir.find_last_of(L'\\');
    if (pos != std::wstring::npos && pos > 2) {
        const DWORD parentErr = EnsureDirectory(dir.substr(0, pos));
        if (parentErr != ERROR_SUCCESS) return parentErr;
    }
    if (!::CreateDirectoryW(dir.c_str(), nullptr)) return ::GetLastError();
    return ERROR_SUCCESS;
}

DWORD ParentOf(const std::wstring& path, std::wstring& parent) {
    const size_t pos = path.find_last_of(L'\\');
    if (pos == std::wstring::npos || pos <= 2) return ERROR_INVALID_PARAMETER;
    parent = path.substr(0, pos);
    return ERROR_SUCCESS;
}

bool CopyTree(const std::wstring& srcDir, const std::wstring& dstDir,
              bool overwrite, const std::function<bool()>& cancel,
              int depth, int& processed, std::wstring& error) {
    if (depth > kMaxDepth) {
        error = L"Directory depth exceeds limit (" + std::to_wstring(kMaxDepth) + L")";
        return false;
    }
    if (cancel && cancel()) {
        error = L"Cancelled";
        return false;
    }
    const DWORD mkErr = EnsureDirectory(dstDir);
    if (mkErr != ERROR_SUCCESS) {
        error = LastErrorText(mkErr);
        return false;
    }
    const std::wstring pattern = srcDir + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE h = ::FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        error = LastErrorText(::GetLastError());
        return false;
    }
    bool ok = true;
    do {
        if (cancel && cancel()) { error = L"Cancelled"; ok = false; break; }
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        const std::wstring s = srcDir + L"\\" + name;
        const std::wstring d = dstDir + L"\\" + name;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            ok = CopyTree(s, d, overwrite, cancel, depth + 1, processed, error);
            if (!ok) break;
        } else {
            if (++processed > kMaxFiles) {
                error = L"File count exceeds limit (" + std::to_wstring(kMaxFiles) + L")";
                ok = false;
                break;
            }
            if (!::CopyFileW(s.c_str(), d.c_str(), overwrite ? FALSE : TRUE)) {
                error = LastErrorText(::GetLastError()) + L" (" + s + L")";
                ok = false;
                break;
            }
        }
    } while (::FindNextFileW(h, &fd));
    ::FindClose(h);
    return ok;
}

} // namespace

bool FileAction::NormalizePath(const std::wstring& raw, std::wstring& out) {
    if (raw.empty()) return false;
    DWORD need = ::ExpandEnvironmentStringsW(raw.c_str(), nullptr, 0);
    if (need == 0) return false;
    std::vector<wchar_t> expanded(need);
    if (::ExpandEnvironmentStringsW(raw.c_str(), expanded.data(), need) != need) return false;
    const std::wstring src(expanded.data());
    std::vector<wchar_t> full(MAX_PATH);
    DWORD n = ::GetFullPathNameW(src.c_str(), static_cast<DWORD>(full.size()), full.data(), nullptr);
    if (n == 0) return false;
    if (n > full.size()) {
        full.resize(n);
        n = ::GetFullPathNameW(src.c_str(), static_cast<DWORD>(full.size()), full.data(), nullptr);
        if (n == 0 || n > full.size()) return false;
    }
    out = TrimTrailingSlash(std::wstring(full.data(), n));
    return !out.empty();
}

bool FileAction::ValidatePath(const std::wstring& raw, std::wstring& error) {
    std::wstring norm;
    if (!NormalizePath(raw, norm)) {
        error = L"Invalid path: " + raw;
        return false;
    }
    if (norm.find_first_of(L"*?\"<>|") != std::wstring::npos) {
        error = L"Path contains invalid characters: " + norm;
        return false;
    }
    // 盘根（C:\）或 UNC 根（\\server\share）禁止作为操作对象，避免误操作整个卷
    if (norm.size() <= 3 || norm.compare(0, 2, L"\\\\") == 0) {
        error = L"Volume root is not allowed: " + norm;
        return false;
    }
    return true;
}

bool FileAction::IsPathWithin(const std::wstring& parent, const std::wstring& child) {
    const std::wstring p = TrimTrailingSlash(parent);
    const std::wstring c = TrimTrailingSlash(child);
    if (EqualNoCase(p, c)) return true;
    if (p.size() >= c.size()) return false;
    for (size_t i = 0; i < p.size(); ++i) {
        if (std::towlower(p[i]) != std::towlower(c[i])) return false;
    }
    return c[p.size()] == L'\\';
}

FileActionResult FileAction::Execute(const FileActionRequest& req,
                                     const std::function<bool()>& cancel) {
    FileActionResult res;
    std::wstring src, dst;
    const bool needSource = req.kind != FileActionKind::CreateDirectory;
    if (needSource && !ValidatePath(req.source, res.error)) return res;
    if (!ValidatePath(req.destination, res.error)) return res;
    if (needSource && !NormalizePath(req.source, src)) {
        res.error = L"Invalid source path";
        return res;
    }
    if (!NormalizePath(req.destination, dst)) {
        res.error = L"Invalid destination path";
        return res;
    }

    // 防自嵌套：目标不能位于源目录之内（复制目录 / 移动目录会无限递归）
    if (req.kind == FileActionKind::CopyDirectory || req.kind == FileActionKind::MoveFile) {
        if (IsPathWithin(src, dst)) {
            res.error = L"Destination must not be inside the source path";
            return res;
        }
    }
    if (needSource && EqualNoCase(src, dst)) {
        res.error = L"Source and destination are the same";
        return res;
    }
    if (cancel && cancel()) {
        res.error = L"Cancelled";
        return res;
    }

    const DWORD srcAttr = needSource ? ::GetFileAttributesW(src.c_str()) : INVALID_FILE_ATTRIBUTES;
    const DWORD dstAttr = ::GetFileAttributesW(dst.c_str());
    const bool dstExists = dstAttr != INVALID_FILE_ATTRIBUTES;
    const bool srcIsDir = srcAttr != INVALID_FILE_ATTRIBUTES && (srcAttr & FILE_ATTRIBUTE_DIRECTORY);

    switch (req.kind) {
    case FileActionKind::CopyFile: {
        if (srcAttr == INVALID_FILE_ATTRIBUTES) {
            res.error = LastErrorText(::GetLastError()) + L" (" + src + L")";
            return res;
        }
        if (srcIsDir) { res.error = L"Source is a directory; use CopyDirectory"; return res; }
        if (dstExists && (dstAttr & FILE_ATTRIBUTE_DIRECTORY)) {
            res.error = L"Destination is a directory: " + dst;
            return res;
        }
        if (dstExists && !req.overwrite) {
            res.error = L"Destination already exists (overwrite disabled): " + dst;
            return res;
        }
        if (req.createDirs) {
            std::wstring parent;
            if (ParentOf(dst, parent) == ERROR_SUCCESS) {
                const DWORD e = EnsureDirectory(parent);
                if (e != ERROR_SUCCESS) { res.error = LastErrorText(e); return res; }
            }
        }
        if (!::CopyFileW(src.c_str(), dst.c_str(), req.overwrite ? FALSE : TRUE)) {
            res.error = LastErrorText(::GetLastError());
            return res;
        }
        res.filesProcessed = 1;
        res.detail = L"Copy file: " + src + L" -> " + dst;
        break;
    }
    case FileActionKind::MoveFile: {
        if (srcAttr == INVALID_FILE_ATTRIBUTES) {
            res.error = LastErrorText(::GetLastError()) + L" (" + src + L")";
            return res;
        }
        if (dstExists && !req.overwrite) {
            res.error = L"Destination already exists (overwrite disabled): " + dst;
            return res;
        }
        if (req.createDirs) {
            std::wstring parent;
            if (ParentOf(dst, parent) == ERROR_SUCCESS) {
                const DWORD e = EnsureDirectory(parent);
                if (e != ERROR_SUCCESS) { res.error = LastErrorText(e); return res; }
            }
        }
        DWORD flags = MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH;
        if (req.overwrite) flags |= MOVEFILE_REPLACE_EXISTING;
        if (!::MoveFileExW(src.c_str(), dst.c_str(), flags)) {
            res.error = LastErrorText(::GetLastError());
            return res;
        }
        res.filesProcessed = 1;
        res.detail = L"Move: " + src + L" -> " + dst;
        break;
    }
    case FileActionKind::CreateDirectory: {
        if (dstExists && !(dstAttr & FILE_ATTRIBUTE_DIRECTORY)) {
            res.error = L"Destination exists and is not a directory: " + dst;
            return res;
        }
        const DWORD e = EnsureDirectory(dst);
        if (e != ERROR_SUCCESS) { res.error = LastErrorText(e); return res; }
        res.filesProcessed = 1;
        res.detail = L"Create directory: " + dst;
        break;
    }
    case FileActionKind::CopyDirectory: {
        if (srcAttr == INVALID_FILE_ATTRIBUTES || !srcIsDir) {
            res.error = L"Source directory not found: " + src;
            return res;
        }
        if (dstExists && !(dstAttr & FILE_ATTRIBUTE_DIRECTORY)) {
            res.error = L"Destination is not a directory: " + dst;
            return res;
        }
        int processed = 0;
        if (!CopyTree(src, dst, req.overwrite, cancel, 0, processed, res.error)) {
            res.filesProcessed = processed;
            return res;
        }
        res.filesProcessed = processed;
        res.detail = L"Copy directory: " + src + L" -> " + dst +
                     L" (" + std::to_wstring(processed) + L" files)";
        break;
    }
    }

    res.ok = true;
    return res;
}

} // namespace hl
