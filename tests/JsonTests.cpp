#include "TestCommon.h"
#include "Json.h"
#include <cmath>
#include <limits>
#include <climits>

using hl::json::Json;

void registerJsonTests();

TTEST(json_parse_primitives) {
    Json j;
    std::string err;
    EXPECT(Json::parse(R"({"a":1,"b":true,"c":"hi","d":null,"e":1.5})", j, err));
    EXPECT(j.isObject());
    EXPECT(j["a"].asInt() == 1);
    EXPECT(j["b"].asBool() == true);
    EXPECT(j["c"].asString() == "hi");
    EXPECT(j["d"].isNull());
    EXPECT(std::fabs(j["e"].asDouble() - 1.5) < 0.001);
    return true;
}

TTEST(json_parse_nested_array) {
    Json j;
    std::string err;
    EXPECT(Json::parse(R"({"arr":[{"x":1},{"x":2},{"x":3}]})", j, err));
    EXPECT(j["arr"].isArray());
    EXPECT(j["arr"].size() == 3);
    EXPECT(j["arr"][1]["x"].asInt() == 2);
    return true;
}

TTEST(json_unicode_escape) {
    Json j;
    std::string err;
    EXPECT(Json::parse(R"({"s":"\u4F60\u597D"})", j, err)); // 你好
    EXPECT(j["s"].asString() == "\xE4\xBD\xA0\xE5\xA5\xBD");
    return true;
}

TTEST(json_surrogate_pair) {
    Json j;
    std::string err;
    EXPECT(Json::parse(R"({"s":"\uD83D\uDE00"})", j, err)); // emoji
    EXPECT(j["s"].asString() == "\xF0\x9F\x98\x80");
    return true;
}

TTEST(json_roundtrip) {
    Json j = Json::object();
    j["name"] = "test";
    j["n"] = 42;
    j["ok"] = true;
    Json arr = Json::array();
    arr.push_back(1);
    arr.push_back("two");
    j["arr"] = arr;
    std::string dumped = j.dump();
    Json parsed;
    std::string err;
    EXPECT(Json::parse(dumped, parsed, err));
    EXPECT(parsed["name"].asString() == "test");
    EXPECT(parsed["n"].asInt() == 42);
    EXPECT(parsed["arr"][1].asString() == "two");
    return true;
}

TTEST(json_invalid_rejected) {
    Json j;
    std::string err;
    EXPECT(!Json::parse(R"({"a":1,})", j, err)); // 尾随逗号
    EXPECT(!Json::parse(R"({a:1})", j, err));    // 无引号键
    EXPECT(!Json::parse(R"([1 2])", j, err));    // 缺逗号
    return true;
}

// 递归下降解析器必须有深度上限：深层嵌套曾可让 daemon 栈溢出崩溃。
TTEST(json_depth_limit_rejects_deep_nesting) {
    Json j;
    std::string err;
    auto nested = [](int depth, char open, char close) {
        std::string s;
        for (int i = 0; i < depth; ++i) s.push_back(open);
        for (int i = 0; i < depth; ++i) s.push_back(close);
        return s;
    };
    // 对象嵌套必须带键名才算合法 JSON
    auto nestedObj = [](int depth) {
        std::string s;
        for (int i = 0; i < depth; ++i) s += "{\"a\":";
        s += '0';
        for (int i = 0; i < depth; ++i) s += '}';
        return s;
    };
    EXPECT(Json::parse(nested(64, '[', ']'), j, err));
    EXPECT(!Json::parse(nested(65, '[', ']'), j, err));
    EXPECT(!err.empty());
    EXPECT(Json::parse(nestedObj(64), j, err));
    EXPECT(!Json::parse(nestedObj(65), j, err));
    // 极深输入必须在有限栈内被拒绝，不能崩溃
    EXPECT(!Json::parse(nested(5000, '[', ']'), j, err));
    return true;
}

// NaN / Inf / 越界数值不得产生非法 JSON 或未定义行为。
TTEST(json_number_nonfinite_and_overflow) {
    Json root = Json::object();
    root["nan"] = Json(std::nan(""));
    root["inf"] = Json(std::numeric_limits<double>::infinity());
    root["huge"] = Json(1e300);
    const std::string dumped = root.dump();
    Json parsed;
    std::string err;
    EXPECT(Json::parse(dumped, parsed, err));
    EXPECT(parsed["nan"].isNull());
    EXPECT(parsed["inf"].isNull());
    EXPECT(parsed["huge"].isNumber());
    EXPECT(parsed["huge"].asDouble() > 1e299);
    EXPECT(Json(1e30).asInt() == INT_MAX);
    EXPECT(Json(-1e30).asInt() == INT_MIN);
    return true;
}

// UTF-8 BOM 必须被跳过。
//
// 回归背景：解析器原先不识别 BOM，配置文件由记事本 / VS Code / PowerShell
// 保存后带 EF BB BF，解析直接失败 → daemon 判定「配置非法」→ 全部规则与设置
// 被重置为默认值。用户只是换了个编辑器就丢掉全部配置。
TTEST(json_parse_skips_utf8_bom) {
    Json j;
    std::string err;
    const std::string withBom =
        std::string("\xEF\xBB\xBF") + R"({"a":1,"b":[2,3],"c":"x"})";
    EXPECT(Json::parse(withBom, j, err));
    EXPECT(j.isObject());
    EXPECT(j["a"].asInt() == 1);
    EXPECT(j["b"].isArray());
    EXPECT(j["b"].size() == 2);
    EXPECT(j["b"][1].asInt() == 3);
    EXPECT(j["c"].asString() == "x");
    return true;
}

// BOM 后面必须仍是完整文档：BOM 只跳过 3 字节，不能把后续内容吃掉。
TTEST(json_parse_bom_keeps_document_intact) {
    Json j;
    std::string err;
    const std::string withBom =
        std::string("\xEF\xBB\xBF") + R"({"settings":{"hidden_device_types":["Camera"]}})";
    EXPECT(Json::parse(withBom, j, err));
    EXPECT(j["settings"].isObject());
    EXPECT(j["settings"]["hidden_device_types"].isArray());
    EXPECT(j["settings"]["hidden_device_types"].size() == 1);
    EXPECT(j["settings"]["hidden_device_types"][0].asString() == "Camera");
    return true;
}

// 只有一个 BOM 也算非法（长度不足时不得越界读取）。
TTEST(json_parse_short_bom_is_rejected) {
    Json j;
    std::string err;
    EXPECT(!Json::parse(std::string("\xEF\xBB"), j, err));
    EXPECT(!Json::parse(std::string("\xEF"), j, err));
    EXPECT(!Json::parse(std::string(""), j, err));
    return true;
}

void registerJsonTests() {}
