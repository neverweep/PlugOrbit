#include "TestCommon.h"
#include "Utils.h"

using namespace hl;

void registerImportTests() {}

TTEST(import_quoted_path_with_args) {
    std::wstring exe, args;
    EXPECT(utils::ParseStartupCommand(L"\"C:\\Program Files\\OBS\\obs64.exe\" --start --minimize", exe, args));
    EXPECT(exe == L"C:\\Program Files\\OBS\\obs64.exe");
    EXPECT(args == L"--start --minimize");
    return true;
}

TTEST(import_unquoted_path_with_args) {
    std::wstring exe, args;
    EXPECT(utils::ParseStartupCommand(L"C:\\Tools\\app.exe -a -b", exe, args));
    EXPECT(exe == L"C:\\Tools\\app.exe");
    EXPECT(args == L"-a -b");
    return true;
}

TTEST(import_path_only) {
    std::wstring exe, args;
    EXPECT(utils::ParseStartupCommand(L"  C:\\Tools\\app.exe   ", exe, args));
    EXPECT(exe == L"C:\\Tools\\app.exe");
    EXPECT(args.empty());
    return true;
}

TTEST(import_empty_command) {
    std::wstring exe, args;
    EXPECT(!utils::ParseStartupCommand(L"   ", exe, args));
    EXPECT(!utils::ParseStartupCommand(L"", exe, args));
    return true;
}

TTEST(import_expands_env_vars) {
    std::wstring exe, args;
    EXPECT(utils::ParseStartupCommand(L"%SystemRoot%\\system32\\notepad.exe test.txt", exe, args));
    EXPECT(exe.find(L"system32\\notepad.exe") != std::wstring::npos);
    EXPECT(args == L"test.txt");
    return true;
}

TTEST(import_quote_without_close) {
    std::wstring exe, args;
    EXPECT(utils::ParseStartupCommand(L"\"C:\\My App\\app.exe", exe, args));
    EXPECT(exe == L"C:\\My App\\app.exe");
    return true;
}
