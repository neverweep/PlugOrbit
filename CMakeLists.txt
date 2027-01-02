cmake_minimum_required(VERSION 3.20)
project(PlugOrbit VERSION 1.12.0 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 全局编译定义：Unicode、精简 Win32、无最小/最大宏干扰
add_compile_definitions(
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
    _SILENCE_CXX17_CODECVT_HEADER_DEPRECATION_WARNING
    _WIN32_WINNT=0x0A00
    WINVER=0x0A00
)

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8 /EHsc)
    # Release 优化：速度优先 + 关闭运行时错误检查以降低体积；
    # 保留 /Zi + /DEBUG + /MAP 以便崩溃栈（logs\daemon-crash.log 中的模块+RVA）符号化
    set(CMAKE_CXX_FLAGS_RELEASE "/O2 /Oi /GL /Zi /DNDEBUG")
    set(CMAKE_EXE_LINKER_FLAGS_RELEASE "/LTCG /DEBUG /MAP /INCREMENTAL:NO /OPT:REF /OPT:ICF")
else() # MinGW / GCC (例如 w64devkit)
    add_compile_options(-Wall -Wextra -municode)
    add_link_options(-municode)
    set(CMAKE_CXX_FLAGS_RELEASE "-O2 -s -DNDEBUG")
endif()

set(HL_COMMON
    src/common/Utils.cpp
    src/common/Logger.cpp
)
set(HL_CONFIG
    src/config/ConfigManager.cpp
    src/config/ModelJson.cpp
)
set(HL_HARDWARE
    src/hardware/DeviceMonitor.cpp
    src/hardware/UsbMonitor.cpp
    src/hardware/PnpMonitor.cpp
    src/hardware/BluetoothMonitor.cpp
    src/hardware/DisplayMonitor.cpp
    src/hardware/NetworkMonitor.cpp
    src/hardware/StorageMonitor.cpp
    src/hardware/AudioMonitor.cpp
    src/audio/AudioControl.cpp
    src/engine/ResourceSnapshot.cpp
)
set(HL_ENGINE
    src/engine/Debouncer.cpp
    src/engine/DeviceRegistry.cpp
    src/engine/EventDispatcher.cpp
    src/engine/ExecutionHistory.cpp
    src/engine/MatchPattern.cpp
    src/engine/ConditionEval.cpp
    src/engine/DryRun.cpp
    src/engine/RuleStateMachine.cpp
    src/engine/RuleEngine.cpp
    src/engine/SourceNeeds.cpp
    src/engine/StateManager.cpp
    src/engine/WindowsNotifier.cpp
    src/engine/RunResultAggregator.cpp
)
set(HL_PROCESS
    src/process/ProcessDetector.cpp
    src/process/ProcessLauncher.cpp
    src/process/ProcessTerminator.cpp
    src/process/ProcessManager.cpp
    src/process/ProcessCoordinator.cpp
    src/process/CommandRunner.cpp
    src/process/FileAction.cpp
)
set(HL_STARTUP
    src/startup/StartupManager.cpp
)
# Windows 服务控制（SCM 列举/启停 + UAC 提权兜底）+ 执行前用户确认弹窗
set(HL_SERVICE
    src/service/ServiceManager.cpp
    src/service/UserPrompt.cpp
)
# 旧托盘（daemon 复用；旧 D2D UI 源码已随 WinUI 3 迁移完成删除）
set(HL_TRAY
    src/main/TrayIcon.cpp
)

# IPC（daemon 独占服务端；协议头为共享定义）
set(HL_IPC
    src/ipc/IpcServer.cpp
)

# Daemon：无界面后台托盘服务（业务全家桶 + IPC 服务端 + MCP 服务端 + 托盘，不含 UI）
set(HL_DAEMON
    ${HL_TRAY}
    src/daemon/DaemonMain.cpp
    src/daemon/IpcDataHandlers.cpp
    src/daemon/McpServer.cpp
)

# 将 manifest / 图标的绝对路径注入 RC 模板（windres 以构建目录为工作目录）
set(HL_MANIFEST_PATH "${CMAKE_CURRENT_SOURCE_DIR}/resources/app.manifest")
string(REPLACE "/" "\\\\" HL_MANIFEST_PATH "${HL_MANIFEST_PATH}")
set(HL_ICON_PATH "${CMAKE_CURRENT_SOURCE_DIR}/resources/icons/PlugOrbit.ico")
string(REPLACE "/" "\\\\" HL_ICON_PATH "${HL_ICON_PATH}")
# 版本资源按 target 生成：所有 exe 共用同一个 RC 模板（含主图标），
# 仅 FileDescription / InternalName / OriginalFilename 不同，任务管理器据此区分进程
set(HL_FILE_DESCRIPTION "PlugOrbit - hardware event driven software launcher")
set(HL_INTERNAL_NAME "PlugOrbit")
set(HL_ORIGINAL_FILENAME "PlugOrbit.exe")
configure_file(resources/app.rc.in "${CMAKE_CURRENT_BINARY_DIR}/app.rc" @ONLY)
set(HL_FILE_DESCRIPTION "PlugOrbit Daemon")
set(HL_INTERNAL_NAME "PlugOrbit.Daemon")
set(HL_ORIGINAL_FILENAME "PlugOrbit.Daemon.exe")
configure_file(resources/app.rc.in "${CMAKE_CURRENT_BINARY_DIR}/app-daemon.rc" @ONLY)
set(HL_FILE_DESCRIPTION "PlugOrbit Prompt")
set(HL_INTERNAL_NAME "PlugOrbit.Prompt")
set(HL_ORIGINAL_FILENAME "PlugOrbit.Prompt.exe")
configure_file(resources/app.rc.in "${CMAKE_CURRENT_BINARY_DIR}/app-prompt.rc" @ONLY)
set(HL_FILE_DESCRIPTION "PlugOrbit Test Target")
set(HL_INTERNAL_NAME "HLTestTarget")
set(HL_ORIGINAL_FILENAME "HLTestTarget.exe")
configure_file(resources/app.rc.in "${CMAKE_CURRENT_BINARY_DIR}/app-testtarget.rc" @ONLY)

# 主程序（WinUI 3，C#）由 build-ui.bat（dotnet build）构建，产出同步到 release\。
# CMake 只负责 daemon 与测试目标，不再产出界面 exe。

# ---- Daemon 目标：无界面后台托盘服务 ----
add_executable(PlugOrbit.Daemon WIN32
    ${HL_COMMON} ${HL_CONFIG} ${HL_HARDWARE} ${HL_ENGINE}
    ${HL_PROCESS} ${HL_STARTUP} ${HL_SERVICE} ${HL_IPC} ${HL_DAEMON}
    "${CMAKE_BINARY_DIR}/app-daemon.rc"
)
# daemon 引用 C++/WinRT（蓝牙连接状态权威探测），C++17 下会命中
# 已废弃的 <experimental/coroutine>，需要 C++20
set_target_properties(PlugOrbit.Daemon PROPERTIES CXX_STANDARD 20)
if(MSVC)
    set_target_properties(PlugOrbit.Daemon PROPERTIES VS_GLOBAL_GenerateManifest FALSE)
    target_link_options(PlugOrbit.Daemon PRIVATE /MANIFEST:NO)
endif()
target_include_directories(PlugOrbit.Daemon PRIVATE
    src
    src/common
    src/config
    src/hardware
    src/engine
    src/process
    src/service
    src/startup
    src/ipc
    src/main
    src/audio
)
target_link_libraries(PlugOrbit.Daemon PRIVATE
    kernel32 user32 gdi32 shell32 ole32 advapi32
    comctl32 dwmapi uxtheme shlwapi setupapi cfgmgr32
    psapi bthprops comdlg32 windowsapp
    iphlpapi wlanapi taskschd mmdevapi wtsapi32
    ws2_32
)
set_target_properties(PlugOrbit.Daemon PROPERTIES
    OUTPUT_NAME "PlugOrbit.Daemon"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
# 构建完成后同步到 release\（与 WinUI 3 主程序并排）
add_custom_command(TARGET PlugOrbit.Daemon POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_SOURCE_DIR}/release"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:PlugOrbit.Daemon>"
        "${CMAKE_SOURCE_DIR}/release/"
)

# ---- 确认弹窗 mini exe：daemon 执行「需用户确认」的动作前调用 ----
# 独立进程：弹窗代码崩溃不影响规则引擎；自绘轻量 Win32 对话框，跟随 UI 主题与语言。
add_executable(PlugOrbit.Prompt WIN32
    src/prompt/PromptMain.cpp
    "${CMAKE_BINARY_DIR}/app-prompt.rc"
)
target_include_directories(PlugOrbit.Prompt PRIVATE src/common)
set_target_properties(PlugOrbit.Prompt PROPERTIES
    OUTPUT_NAME "PlugOrbit.Prompt"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
target_link_libraries(PlugOrbit.Prompt PRIVATE user32 shell32 gdi32)
# RC 已自带 app.manifest，关闭 VS 自动生成的默认清单，避免 CVT1100 资源重复
if(MSVC)
    set_target_properties(PlugOrbit.Prompt PROPERTIES VS_GLOBAL_GenerateManifest FALSE)
    target_link_options(PlugOrbit.Prompt PRIVATE /MANIFEST:NO)
endif()
add_custom_command(TARGET PlugOrbit.Prompt POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:PlugOrbit.Prompt>"
        "${CMAKE_SOURCE_DIR}/release/"
)

# ---- 分离启动中间进程：daemon 经它拉起规则程序后立刻退出 ----
# 切断任务管理器「进程」页的父子分组，被启动程序的内存不再计入 PlugOrbit。
# 协议见 src/spawn/SpawnMain.cpp 头注释（参数走环境变量，结果走 stdout 单行）。
add_executable(PlugOrbit.Spawn
    src/spawn/SpawnMain.cpp
)
target_include_directories(PlugOrbit.Spawn PRIVATE src/common)
set_target_properties(PlugOrbit.Spawn PROPERTIES
    OUTPUT_NAME "PlugOrbit.Spawn"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
add_custom_command(TARGET PlugOrbit.Spawn POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:PlugOrbit.Spawn>"
        "${CMAKE_SOURCE_DIR}/release/"
)

# ---- 验收测试目标程序 ----
# 真机验收脚本用它作为"被硬件事件拉起的程序"，验证启动/归属/关闭链路。
option(HL_BUILD_TEST_TARGET "Build the acceptance test target program" ON)
if(HL_BUILD_TEST_TARGET)
    add_executable(HLTestTarget WIN32 tests/TestTarget.cpp "${CMAKE_BINARY_DIR}/app-testtarget.rc")
    set_target_properties(HLTestTarget PROPERTIES
        OUTPUT_NAME "HLTestTarget"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    target_link_libraries(HLTestTarget PRIVATE user32)
    if(MSVC)
        set_target_properties(HLTestTarget PROPERTIES VS_GLOBAL_GenerateManifest FALSE)
        target_link_options(HLTestTarget PRIVATE /MANIFEST:NO)
    endif()
endif()

# ---- 单元测试（纯逻辑，不依赖 GUI）----
option(HL_BUILD_TESTS "Build unit tests" ON)
if(HL_BUILD_TESTS)
    add_executable(PlugOrbitTests
        tests/TestsMain.cpp
        tests/JsonTests.cpp
        tests/ConditionTests.cpp
        tests/StateMachineTests.cpp
        tests/ImportTests.cpp
        tests/RegressionTests.cpp
        tests/ConfigTests.cpp
        tests/DeviceNameTests.cpp
        tests/DryRunTests.cpp
        tests/MatchTests.cpp
        tests/LauncherTests.cpp
        tests/SourceFeatureTests.cpp
        tests/SourceNeedsTests.cpp
        tests/ServiceStepTests.cpp
        tests/CommandRunnerTests.cpp
        tests/FileActionTests.cpp
        tests/ExecutionHistoryTests.cpp
        tests/DeviceRegistryTests.cpp
        tests/EventDispatcherTests.cpp
        tests/NetworkStableTests.cpp
        tests/PriorityTests.cpp
        tests/StateManagerPersistTests.cpp
        tests/ResourceSnapshotTests.cpp
        tests/NotificationTests.cpp
        src/common/Utils.cpp
        src/config/ConfigManager.cpp
        src/config/ModelJson.cpp
        src/engine/MatchPattern.cpp
        src/engine/ConditionEval.cpp
        src/engine/DryRun.cpp
        src/engine/RuleStateMachine.cpp
        src/engine/SourceNeeds.cpp
        src/engine/Debouncer.cpp
        src/engine/DeviceRegistry.cpp
        src/engine/EventDispatcher.cpp
        src/engine/ExecutionHistory.cpp
        src/engine/StateManager.cpp
        src/engine/ResourceSnapshot.cpp
        src/engine/RunResultAggregator.cpp
        src/common/Logger.cpp
        src/hardware/StorageMonitor.cpp
        src/hardware/PnpMonitor.cpp
        src/process/ProcessLauncher.cpp
        src/process/ProcessDetector.cpp
        src/process/CommandRunner.cpp
        src/process/FileAction.cpp
        src/service/ServiceManager.cpp
    )
    target_include_directories(PlugOrbitTests PRIVATE
        src src/common src/config src/engine src/hardware src/process tests)
    # Utils.cpp 含 SystemDeviceName（SetupAPI），测试目标需链接相应系统库。
    target_link_libraries(PlugOrbitTests PRIVATE shlwapi setupapi cfgmgr32 shell32 ole32)
    add_test(NAME PlugOrbitTests COMMAND PlugOrbitTests)
    enable_testing()
endif()

# ---- 采集层 micro-benchmark（第 6 轮 A：CPU/内存优化的实测基线）----
# 单独的可执行文件，不参与 ctest：跑一次打印「每秒轮询到底花多少毫秒」，
# 让 CPU 优化有可对照的数字依据，而不是凭直觉改代码。
option(HL_BUILD_BENCH "Build the collection-layer micro-benchmark" ON)
if(HL_BUILD_BENCH)
    add_executable(PlugOrbitBench
        tests/BenchCollection.cpp
        src/common/Utils.cpp
        src/common/Logger.cpp
        src/config/ConfigManager.cpp
        src/config/ModelJson.cpp
        src/engine/MatchPattern.cpp
        src/engine/ConditionEval.cpp
        src/engine/DryRun.cpp
        src/engine/RuleStateMachine.cpp
        src/engine/SourceNeeds.cpp
        src/process/ProcessDetector.cpp
    )
    target_include_directories(PlugOrbitBench PRIVATE
        src src/common src/config src/engine src/process tests)
    target_link_libraries(PlugOrbitBench PRIVATE shlwapi setupapi cfgmgr32 shell32 ole32)
    target_compile_definitions(PlugOrbitBench PRIVATE HL_WITH_SOURCE_NEEDS)
    set_target_properties(PlugOrbitBench PROPERTIES
        OUTPUT_NAME "PlugOrbitBench"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endif()
