#pragma once
// 统一文本匹配器：精确 / 包含 / 通配符 / 正则 / 不包含 五种模式，默认不区分大小写。
// 供 ConditionEval 与试运行共用；正则模式做合法性验证与异常保护，
// 非法模式一律返回 false 并写日志，绝不影响 daemon 后台运行。
#include "Types.h"
#include <string>

namespace hl {
namespace matcher {

// 单值匹配。pattern 为空串时视为「不限」恒成立。
bool MatchText(const std::wstring& value, const MatchPattern& p);

// 容量匹配：容量（字节）与模式（如 "64GB"、">=32GB"、"<1TB"、"512MB"）比较。
// 支持运算符 >=、<=、>、<、=（缺省 = 精确比较，留 10% 容差应对标称/实际差异）。
bool MatchCapacity(uint64_t bytes, const MatchPattern& p);

// 验证正则表达式合法性（不匹配，只验证）。合法返回空串，非法返回错误描述。
std::wstring ValidateRegex(const std::wstring& pattern);

// 验证一个 MatchPattern；非法返回错误描述（当前只有 regex 需要验证）。
std::wstring Validate(const MatchPattern& p);

} // namespace matcher
} // namespace hl
