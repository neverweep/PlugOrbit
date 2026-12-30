#include "MatchPattern.h"
#include "Utils.h"
#include "Logger.h"
#include <regex>
#include <shlwapi.h>
#include <memory>
#include <mutex>
#include <unordered_map>

#pragma comment(lib, "shlwapi.lib")

namespace hl {
namespace matcher {
namespace {

// 正则编译缓存：规则求值每秒会对同一批 pattern 反复调用 MatchText，
// 每次重新构造 std::wregex（解析 + 编译状态机）是明显的 CPU 热点。
// 编译结果只读共享；std::regex_search 是 const 操作，多线程并发安全。
// 缓存上限兜底：配置里正则数量天然有限（每个正则 <= 256 字符）。
constexpr size_t kRegexCacheMax = 256;

struct RegexCacheEntry {
    std::shared_ptr<const std::wregex> re;   // 空 = 编译失败，按不匹配处理
};

std::mutex& RegexCacheMutex() {
    static std::mutex m;
    return m;
}

std::unordered_map<std::wstring, RegexCacheEntry>& RegexCache() {
    static std::unordered_map<std::wstring, RegexCacheEntry> cache;
    return cache;
}

std::shared_ptr<const std::wregex> GetCompiledRegex(const std::wstring& pattern) {
    std::lock_guard<std::mutex> lk(RegexCacheMutex());
    auto& cache = RegexCache();
    auto it = cache.find(pattern);
    if (it != cache.end()) return it->second.re;
    std::shared_ptr<const std::wregex> result;
    try {
        result = std::make_shared<const std::wregex>(
            pattern, std::regex_constants::ECMAScript | std::regex_constants::icase);
    } catch (...) {
        result.reset();   // 非法正则：缓存失败结果，避免每次重试编译
    }
    if (cache.size() >= kRegexCacheMax) cache.clear();
    cache.emplace(pattern, RegexCacheEntry{result});
    return result;
}

// 把模式里的数值 + 单位解析成字节数。支持 B/KB/MB/GB/TB（按 1024 进制，
// 与 Windows 资源管理器标称一致）。解析失败返回 false。
bool ParseCapacityText(const std::wstring& text, uint64_t& out) {
    // 提取前导数字（支持小数）
    size_t i = 0;
    while (i < text.size() && ((text[i] >= L'0' && text[i] <= L'9') || text[i] == L'.')) ++i;
    if (i == 0) return false;
    const double value = wcstod(text.substr(0, i).c_str(), nullptr);
    if (value <= 0) return false;

    // 单位部分（不区分大小写，忽略空格）
    std::wstring unit = utils::Trim(text.substr(i));
    unit = utils::ToLower(unit);
    uint64_t scale = 1;
    if (unit.empty() || unit == L"b" || unit == L"bytes" || unit == L"字节") scale = 1;
    else if (unit == L"kb" || unit == L"k") scale = 1024ull;
    else if (unit == L"mb" || unit == L"m") scale = 1024ull * 1024;
    else if (unit == L"gb" || unit == L"g") scale = 1024ull * 1024 * 1024;
    else if (unit == L"tb" || unit == L"t") scale = 1024ull * 1024 * 1024 * 1024;
    else return false;

    out = static_cast<uint64_t>(value * static_cast<double>(scale));
    return true;
}

} // namespace

std::wstring ValidateRegex(const std::wstring& pattern) {
    if (pattern.size() > 256) return L"Regex too long (max 256 chars)";
    try {
        // 仅验证：语法非法会在此抛异常（std::regex_error）
        std::wregex re(pattern, std::regex_constants::ECMAScript | std::regex_constants::icase);
        return {};
    } catch (const std::regex_error& e) {
        return utils::Utf8ToWide(std::string("regex: ") + e.what());
    } catch (...) {
        return L"Regex compile failed";
    }
}

std::wstring Validate(const MatchPattern& p) {
    if (p.mode == MatchMode::Regex && !p.pattern.empty()) {
        return ValidateRegex(p.pattern);
    }
    return {};
}

bool MatchText(const std::wstring& value, const MatchPattern& p) {
    // 空 pattern = 该字段不限，恒成立
    if (p.pattern.empty()) return true;

    switch (p.mode) {
    case MatchMode::Exact:
        // 精确匹配：忽略大小写（默认语义）
        return _wcsicmp(value.c_str(), p.pattern.c_str()) == 0;

    case MatchMode::Contains:
        return utils::ContainsI(value, p.pattern);

    case MatchMode::NotContains:
        // 负向排除：值不含 pattern 才成立（不区分大小写）。
        // 空 pattern 已在函数入口按「不限」处理（恒成立），不会走到这里。
        return !utils::ContainsI(value, p.pattern);

    case MatchMode::Wildcard:
        // 通配符 * ?；PathMatchSpecW 天然不区分大小写
        return PathMatchSpecW(value.c_str(), p.pattern.c_str()) == TRUE;

    case MatchMode::Regex: {
        // 正则：regex_search（子串语义更实用）；异常保护，绝不外抛
        auto re = GetCompiledRegex(p.pattern);
        if (!re) {
            // 配置加载期已验证；此处兜底防御构造期异常，避免后台线程崩溃
            HL_LOG(1, EventType::Warning, L"", L"", L"Matcher",
                   L"Regex evaluation error; treated as no match: " + p.pattern);
            return false;
        }
        try {
            return std::regex_search(value, *re);
        } catch (...) {
            return false;
        }
    }
    }
    return false;
}

bool MatchCapacity(uint64_t bytes, const MatchPattern& p) {
    if (p.pattern.empty()) return true;
    std::wstring text = utils::Trim(p.pattern);
    if (text.empty()) return true;

    // 解析可选的运算符前缀
    uint64_t target = 0;
    enum Op { Eq, Ge, Le, Gt, Lt } op = Eq;
    if (text.compare(0, 2, L">=") == 0) { op = Ge; text = text.substr(2); }
    else if (text.compare(0, 2, L"<=") == 0) { op = Le; text = text.substr(2); }
    else if (text[0] == L'>') { op = Gt; text = text.substr(1); }
    else if (text[0] == L'<') { op = Lt; text = text.substr(1); }
    else if (text[0] == L'=') { text = text.substr(1); }

    if (!ParseCapacityText(utils::Trim(text), target)) {
        HL_LOG(1, EventType::Warning, L"", L"", L"Matcher",
               L"Capacity expression could not be parsed; treated as no match: " + p.pattern);
        return false;
    }

    // 标称容量与实际容量存在约 5%-10% 的厂商标称差（如 64GB 实际 62.7GB），
    // 精确比较时给 8% 容差；其余运算符为精确数值比较。
    const uint64_t tolerance = static_cast<uint64_t>(target / 12);
    switch (op) {
    case Ge: return bytes >= target - tolerance;
    case Le: return bytes <= target + tolerance;
    case Gt: return bytes > target + tolerance;
    case Lt: return bytes < target - tolerance;
    case Eq: {
        const uint64_t lo = target > tolerance ? target - tolerance : 0;
        return bytes >= lo && bytes <= target + tolerance;
    }
    }
    return false;
}

} // namespace matcher
} // namespace hl
