#include "ProcessDetector.h"
#include "Utils.h"
#include <tlhelp32.h>
#include <algorithm>

namespace hl {

std::vector<ProcessSnapshot> ProcessDetector::snapshot() {
    std::vector<ProcessSnapshot> out;
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return out;
    out.reserve(128);
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(hSnap, &pe)) {
        do {
            ProcessSnapshot s;
            s.pid = pe.th32ProcessID;
            s.parentPid = pe.th32ParentProcessID;
            s.processName = pe.szExeFile;
            // 获取完整路径与创建时间。
            // CPU 优化：PID 0/4 是 System Idle Process / System，没有用户态镜像路径，
            // 对它们 OpenProcess 必然失败（且后台轮询每秒都会重复一次系统调用）。
            if (pe.th32ProcessID != 0 && pe.th32ProcessID != 4) {
                HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
                if (hProc) {
                    FILETIME ftCreate{}, ftExit{}, ftKernel{}, ftUser{};
                    if (GetProcessTimes(hProc, &ftCreate, &ftExit, &ftKernel, &ftUser))
                        s.creationTime = ftCreate;
                    DWORD len = MAX_PATH;
                    wchar_t path[MAX_PATH]{};
                    if (QueryFullProcessImageNameW(hProc, 0, path, &len))
                        s.executablePath = path;
                    CloseHandle(hProc);
                }
            }
            out.push_back(std::move(s));
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);
    return out;
}

std::vector<ProcessSnapshot> ProcessDetector::snapshotLight(bool withPaths) {
    std::vector<ProcessSnapshot> out;
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return out;
    out.reserve(128);
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(hSnap, &pe)) {
        do {
            ProcessSnapshot s;
            s.pid = pe.th32ProcessID;
            s.parentPid = pe.th32ParentProcessID;
            // Toolhelp32 的 szExeFile 已经是进程名，无需任何额外系统调用。
            s.processName = pe.szExeFile;
            if (withPaths && pe.th32ProcessID != 0 && pe.th32ProcessID != 4) {
                // 只有「条件里出现路径形态的 pattern」时才取路径。
                HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
                if (hProc) {
                    DWORD len = MAX_PATH;
                    wchar_t path[MAX_PATH]{};
                    if (QueryFullProcessImageNameW(hProc, 0, path, &len))
                        s.executablePath = path;
                    CloseHandle(hProc);
                }
            }
            out.push_back(std::move(s));
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);
    return out;
}

ProcessIndex ProcessIndex::build() {
    ProcessIndex idx;
    for (auto& s : ProcessDetector::snapshot()) {
        if (s.executablePath.empty()) continue;
        // 小写化只做一次（旧实现是每个查询路径都全量小写化一遍）。
        idx.byPath_[utils::ToLower(s.executablePath)].push_back(std::move(s));
    }
    return idx;
}

std::vector<ProcessSnapshot> ProcessIndex::findByPath(const std::wstring& exePath) const {
    auto it = byPath_.find(utils::ToLower(exePath));
    if (it == byPath_.end()) return {};
    return it->second;
}

bool ProcessIndex::isRunning(const std::wstring& exePath) const {
    auto it = byPath_.find(utils::ToLower(exePath));
    return it != byPath_.end() && !it->second.empty();
}

DWORD ProcessIndex::firstPid(const std::wstring& exePath) const {
    auto it = byPath_.find(utils::ToLower(exePath));
    if (it == byPath_.end() || it->second.empty()) return 0;
    return it->second.front().pid;
}

std::vector<ProcessSnapshot> ProcessDetector::findByPath(const std::wstring& exePath) {
    return ProcessIndex::build().findByPath(exePath);
}

std::vector<ProcessSnapshot> ProcessDetector::findByName(const std::wstring& name) {
    std::vector<ProcessSnapshot> result;
    std::wstring target = utils::ToLower(name);
    for (auto& s : snapshot()) {
        if (utils::ToLower(s.processName) == target ||
            utils::ToLower(utils::FileNameOf(s.executablePath)) == target) {
            result.push_back(std::move(s));
        }
    }
    return result;
}

bool ProcessDetector::findByPid(DWORD pid, ProcessSnapshot& out) {
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return false;
    FILETIME ftCreate{}, ftExit{}, ftKernel{}, ftUser{};
    GetProcessTimes(hProc, &ftCreate, &ftExit, &ftKernel, &ftUser);
    DWORD len = MAX_PATH;
    wchar_t path[MAX_PATH]{};
    if (QueryFullProcessImageNameW(hProc, 0, path, &len)) out.executablePath = path;
    out.pid = pid;
    out.creationTime = ftCreate;
    CloseHandle(hProc);
    return true;
}

bool ProcessDetector::isSameProcess(DWORD pid, const FILETIME& creationTime) {
    ProcessSnapshot s;
    if (!findByPid(pid, s)) return false;
    return CompareFileTime(&s.creationTime, &creationTime) == 0;
}

bool ProcessDetector::isRunning(const std::wstring& exePath, ProcessSnapshot* found) {
    auto matches = findByPath(exePath);
    if (matches.empty()) return false;
    if (found) *found = matches.front();
    return true;
}

} // namespace hl
