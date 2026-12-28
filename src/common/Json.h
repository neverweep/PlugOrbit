#pragma once
// 轻量单文件 JSON 解析器/序列化器（无第三方依赖）
// 支持 null / bool / number / string / array / object，UTF-8，转义与代理对。
// 目标：配置文件规模，追求正确性与体积，而非极致性能。
#include <string>
#include <vector>
#include <map>
#include <utility>
#include <sstream>
#include <iomanip>
#include <cstdlib>
#include <cctype>
#include <cmath>
#include <climits>

namespace hl {
namespace json {

class Json {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    Json() : type_(Type::Null) {}
    Json(std::nullptr_t) : type_(Type::Null) {}
    Json(bool b) : type_(Type::Bool), bool_(b) {}
    Json(int n) : type_(Type::Number), num_(static_cast<double>(n)) {}
    Json(unsigned n) : type_(Type::Number), num_(static_cast<double>(n)) {}
    Json(double n) : type_(Type::Number), num_(n) {}
    Json(const char* s) : type_(Type::String), str_(s ? s : "") {}
    Json(const std::string& s) : type_(Type::String), str_(s) {}
    Json(std::string&& s) : type_(Type::String), str_(std::move(s)) {}

    static Json array() { Json j; j.type_ = Type::Array; return j; }
    static Json object() { Json j; j.type_ = Type::Object; return j; }

    Type type() const { return type_; }
    bool isNull() const { return type_ == Type::Null; }
    bool isBool() const { return type_ == Type::Bool; }
    bool isNumber() const { return type_ == Type::Number; }
    bool isString() const { return type_ == Type::String; }
    bool isArray() const { return type_ == Type::Array; }
    bool isObject() const { return type_ == Type::Object; }

    bool asBool(bool def = false) const { return type_ == Type::Bool ? bool_ : def; }
    double asDouble(double def = 0.0) const { return type_ == Type::Number ? num_ : def; }
    int asInt(int def = 0) const {
        if (type_ != Type::Number || !std::isfinite(num_)) return def;
        // 越界 double 转 int 是未定义行为，夹取到 int 边界。
        if (num_ >= static_cast<double>(INT_MAX)) return INT_MAX;
        if (num_ <= static_cast<double>(INT_MIN)) return INT_MIN;
        return static_cast<int>(num_);
    }
    std::string asString(const std::string& def = "") const { return type_ == Type::String ? str_ : def; }

    const std::vector<Json>& asArray() const { return arr_; }
    std::vector<Json>& asArray() { return arr_; }
    const std::map<std::string, Json>& asObject() const { return obj_; }
    std::map<std::string, Json>& asObject() { return obj_; }

    // 对象访问；不存在的键返回静态 Null 引用（只读）。
    const Json& operator[](const std::string& key) const {
        static const Json nullValue;
        if (type_ != Type::Object) return nullValue;
        auto it = obj_.find(key);
        return it == obj_.end() ? nullValue : it->second;
    }
    Json& operator[](const std::string& key) {
        if (type_ != Type::Object) type_ = Type::Object;
        return obj_[key];
    }
    const Json& operator[](size_t idx) const {
        static const Json nullValue;
        return (type_ == Type::Array && idx < arr_.size()) ? arr_[idx] : nullValue;
    }
    Json& operator[](size_t idx) {
        if (type_ != Type::Array) type_ = Type::Array;
        if (idx >= arr_.size()) arr_.resize(idx + 1);
        return arr_[idx];
    }

    bool contains(const std::string& key) const {
        return type_ == Type::Object && obj_.find(key) != obj_.end();
    }
    size_t size() const {
        if (type_ == Type::Array) return arr_.size();
        if (type_ == Type::Object) return obj_.size();
        return 0;
    }
    void push_back(Json v) { if (type_ != Type::Array) type_ = Type::Array; arr_.push_back(std::move(v)); }

    // ------------------------------------------------------------ 解析
    /// <summary>
    /// 解析 JSON 文本。会自动跳过 UTF-8 BOM（EF BB BF）。
    ///
    /// <para>
    /// 跳过 BOM 不是锦上添花，而是必需：Windows 上记事本、VS Code、PowerShell 的
    /// <c>Set-Content -Encoding UTF8</c> 默认都会写 BOM，而配置文件恰恰是用户会手工编辑的文件。
    /// 解析器若不识别 BOM，第一个字节 0xEF 就触发 "Unrecognized character"，
    /// 整个文档解析失败 —— 而配置解析失败的代价是「全部规则与设置被重置为默认值」，
    /// 用户只是加了个 BOM 就丢掉全部配置。
    /// </para>
    /// </summary>
    static bool parse(const std::string& text, Json& out, std::string& err) {
        // BOM 只允许出现在文档开头；跳过 3 字节即可，其余内容原样解析。
        size_t begin = 0;
        if (text.size() >= 3 &&
            static_cast<unsigned char>(text[0]) == 0xEF &&
            static_cast<unsigned char>(text[1]) == 0xBB &&
            static_cast<unsigned char>(text[2]) == 0xBF) {
            begin = 3;
        }
        Parser p(text, err, begin);
        out = p.parseDocument();
        return !p.failed();
    }

    // ------------------------------------------------------------ 序列化
    std::string dump(int indent = -1) const {
        std::ostringstream os;
        write(os, indent, 0);
        return os.str();
    }

private:
    Type type_ = Type::Null;
    bool bool_ = false;
    double num_ = 0.0;
    std::string str_;
    std::vector<Json> arr_;
    std::map<std::string, Json> obj_;

    void write(std::ostringstream& os, int indent, int depth) const {
        auto nl = [&] { if (indent >= 0) { os << '\n' << std::string((depth) * indent, ' '); } };
        switch (type_) {
        case Type::Null: os << "null"; break;
        case Type::Bool: os << (bool_ ? "true" : "false"); break;
        case Type::Number: {
            // NaN / Inf 无法表示为合法 JSON 数值；越界转 long long 是未定义行为。
            if (!std::isfinite(num_)) { os << "null"; break; }
            constexpr double kLongLongUpper = 9223372036854775808.0; // 2^63
            if (num_ >= -kLongLongUpper && num_ < kLongLongUpper &&
                std::fabs(num_ - static_cast<double>(static_cast<long long>(num_))) < 1e-9) {
                os << static_cast<long long>(num_);
            } else {
                os << std::setprecision(17) << num_;
            }
            break;
        }
        case Type::String: writeString(os, str_); break;
        case Type::Array: {
            os << '[';
            for (size_t i = 0; i < arr_.size(); ++i) {
                if (i) os << ',';
                nl();
                arr_[i].write(os, indent, depth + 1);
            }
            if (!arr_.empty()) nl();
            os << ']';
            break;
        }
        case Type::Object: {
            os << '{';
            bool first = true;
            for (const auto& kv : obj_) {
                if (!first) os << ',';
                first = false;
                nl();
                writeString(os, kv.first);
                os << ':';
                if (indent >= 0) os << ' ';
                kv.second.write(os, indent, depth + 1);
            }
            if (!obj_.empty()) nl();
            os << '}';
            break;
        }
        }
    }

    static void writeString(std::ostringstream& os, const std::string& s) {
        os << '"';
        for (unsigned char c : s) {
            switch (c) {
            case '"': os << "\\\""; break;
            case '\\': os << "\\\\"; break;
            case '\b': os << "\\b"; break;
            case '\f': os << "\\f"; break;
            case '\n': os << "\\n"; break;
            case '\r': os << "\\r"; break;
            case '\t': os << "\\t"; break;
            default:
                if (c < 0x20) os << "\\u" << std::hex << std::setw(4) << std::setfill('0') << (int)c << std::dec;
                else os << static_cast<char>(c);
            }
        }
        os << '"';
    }

    class Parser {
    public:
        /// <param name="begin">起始偏移（用于跳过 UTF-8 BOM）。</param>
        Parser(const std::string& s, std::string& err, size_t begin = 0)
            : s_(s), err_(err), pos_(begin) {}
        bool failed() const { return failed_; }

        Json parseDocument() {
            skipWs();
            Json v = parseValue();
            skipWs();
            if (pos_ != s_.size()) fail("Unexpected trailing content in JSON");
            return v;
        }

    private:
        // 解析深度上限：手写递归下降解析器无上限时，深层嵌套会让 daemon 栈溢出崩溃。
        // 64 层远超配置/IPC 正常需求，同时防止恶意或畸形 JSON 耗尽线程栈。
        static constexpr int kMaxDepth = 64;

        const std::string& s_;
        std::string& err_;
        size_t pos_ = 0;
        int depth_ = 0;
        bool failed_ = false;

        struct DepthGuard {
            Parser& p;
            explicit DepthGuard(Parser& parser) : p(parser) {
                if (++p.depth_ > kMaxDepth) p.fail("JSON nesting depth exceeds limit");
            }
            ~DepthGuard() { --p.depth_; }
        };

        void fail(const std::string& msg) {
            if (!failed_) { failed_ = true; err_ = msg + " (at offset " + std::to_string(pos_) + ")"; }
        }
        void skipWs() {
            while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\n' || s_[pos_] == '\r')) ++pos_;
        }
        bool eat(char c) { if (pos_ < s_.size() && s_[pos_] == c) { ++pos_; return true; } return false; }

        Json parseValue() {
            if (failed_) return Json();
            skipWs();
            if (pos_ >= s_.size()) { fail("Unexpected end of input"); return Json(); }
            char c = s_[pos_];
            if (c == 'n') return parseLiteral("null", Json());
            if (c == 't') return parseLiteral("true", Json(true));
            if (c == 'f') return parseLiteral("false", Json(false));
            if (c == '"') return Json(parseString());
            if (c == '[') return parseArray();
            if (c == '{') return parseObject();
            if (c == '-' || (c >= '0' && c <= '9')) return parseNumber();
            fail("Unrecognized character");
            return Json();
        }

        Json parseLiteral(const char* lit, Json v) {
            size_t n = std::char_traits<char>::length(lit);
            if (s_.compare(pos_, n, lit) != 0) fail("Invalid literal");
            else pos_ += n;
            return v;
        }

        Json parseNumber() {
            size_t start = pos_;
            if (eat('-')) {}
            if (pos_ >= s_.size()) { fail("Incomplete number"); return Json(); }
            if (eat('0')) {
                // 前导零后不允许再跟数字
            } else if (s_[pos_] >= '1' && s_[pos_] <= '9') {
                while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
            } else { fail("Invalid number"); return Json(); }
            if (eat('.')) {
                if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) fail("Invalid fraction part");
                while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
            }
            if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
                ++pos_;
                if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
                if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) fail("Invalid exponent part");
                while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
            }
            if (failed_) return Json();
            return Json(std::strtod(s_.substr(start, pos_ - start).c_str(), nullptr));
        }

        static void appendUtf8(std::string& out, unsigned cp) {
            if (cp <= 0x7F) out.push_back(static_cast<char>(cp));
            else if (cp <= 0x7FF) {
                out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else if (cp <= 0xFFFF) {
                out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else {
                out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
        }

        unsigned readHex4() {
            unsigned v = 0;
            for (int i = 0; i < 4; ++i) {
                if (pos_ >= s_.size()) { fail("Incomplete Unicode escape"); return 0; }
                char c = s_[pos_++];
                v <<= 4;
                if (c >= '0' && c <= '9') v |= (c - '0');
                else if (c >= 'a' && c <= 'f') v |= (c - 'a' + 10);
                else if (c >= 'A' && c <= 'F') v |= (c - 'A' + 10);
                else { fail("Invalid Unicode escape"); return 0; }
            }
            return v;
        }

        std::string parseString() {
            std::string out;
            if (!eat('"')) { fail("String missing opening quote"); return out; }
            while (pos_ < s_.size()) {
                unsigned char c = static_cast<unsigned char>(s_[pos_++]);
                if (c == '"') return out;
                if (c == '\\') {
                    if (pos_ >= s_.size()) { fail("Incomplete escape sequence"); return out; }
                    char e = s_[pos_++];
                    switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        unsigned cp = readHex4();
                        if (cp >= 0xD800 && cp <= 0xDBFF && pos_ + 1 < s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                            pos_ += 2;
                            unsigned lo = readHex4();
                            if (lo >= 0xDC00 && lo <= 0xDFFF)
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            else fail("Invalid surrogate pair");
                        }
                        appendUtf8(out, cp);
                        break;
                    }
                    default: fail("Unknown escape sequence"); break;
                    }
                } else if (c < 0x20) {
                    fail("String contains unescaped control character");
                } else {
                    out.push_back(static_cast<char>(c));
                }
            }
            fail("Unterminated string");
            return out;
        }

        Json parseArray() {
            DepthGuard depth(*this);
            Json arr = Json::array();
            if (failed_) return arr;
            eat('[');
            skipWs();
            if (eat(']')) return arr;
            while (!failed_) {
                arr.push_back(parseValue());
                skipWs();
                if (eat(']')) break;
                if (!eat(',')) { fail("Array missing ',' or ']'"); break; }
                skipWs();
            }
            return arr;
        }

        Json parseObject() {
            DepthGuard depth(*this);
            Json obj = Json::object();
            if (failed_) return obj;
            eat('{');
            skipWs();
            if (eat('}')) return obj;
            while (!failed_) {
                skipWs();
                if (pos_ >= s_.size() || s_[pos_] != '"') { fail("Object key must be a string"); break; }
                std::string key = parseString();
                skipWs();
                if (!eat(':')) { fail("Object missing ':'"); break; }
                obj[key] = parseValue();
                skipWs();
                if (eat('}')) break;
                if (!eat(',')) { fail("Object missing ',' or '}'"); break; }
                skipWs();
            }
            return obj;
        }
    };
};

} // namespace json
} // namespace hl
