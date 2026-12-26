@echo off
chcp 65001 >nul
REM ============================================================
REM PlugOrbit 一键构建脚本
REM 1) Prefer portable toolchain on D:  2) Fall back to local Visual Studio 2026
REM ============================================================
setlocal EnableExtensions EnableDelayedExpansion
cd /d "%~dp0"

REM Portable toolchain on D: (optional); otherwise use local Visual Studio 2026
set "TOOLS=D:\PlugOrbit\tools"
set "MINGW_BIN=%TOOLS%\w64devkit\w64devkit\bin"
set "CMAKE_BIN=%TOOLS%\cmake-extract\cmake-4.5.2-windows-x86_64\bin"

if exist "%MINGW_BIN%\g++.exe" if exist "%CMAKE_BIN%\cmake.exe" (
    set "PATH=%MINGW_BIN%;%CMAKE_BIN%;%PATH%"
    set "CMAKE=%CMAKE_BIN%\cmake.exe"
    set "BUILD_DIR=build"
    set "GENERATOR=MinGW Makefiles"
    set "EXTRA_ARGS=-DCMAKE_BUILD_TYPE=Release"
    set "BUILD_ARGS=--parallel 4"
    set "TEST_EXE=%CD%\build\PlugOrbitTests.exe"
    echo [信息] 使用便携工具链（MinGW + CMake）
    goto :build
)

echo [信息] 便携工具链未找到，尝试本机 Visual Studio 2026...
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto :no_vs
set "VSINSTALL="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -property installationPath`) do set "VSINSTALL=%%i"
if not defined VSINSTALL goto :no_vs
set "CMAKE=%VSINSTALL%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
if not exist "%CMAKE%" goto :no_vs
set "BUILD_DIR=build-vs"
set "GENERATOR=Visual Studio 18 2026"
set "EXTRA_ARGS=-A x64"
set "BUILD_ARGS=--config Release --parallel 4"
set "TEST_EXE=%CD%\build-vs\Release\PlugOrbitTests.exe"
echo [信息] 使用 Visual Studio 2026：%VSINSTALL%
goto :build

:no_vs
echo.
echo 构建失败：既未找到 D:\PlugOrbit\tools 便携工具链，也未找到 Visual Studio 2026。
echo 请安装 VS2026（含“使用 C++ 的桌面开发”与 CMake 组件），或恢复便携工具链。
exit /b 1

:build
echo [1/3] 配置工程...
"%CMAKE%" -S . -B "%BUILD_DIR%" -G "%GENERATOR%" %EXTRA_ARGS% -DHL_BUILD_TESTS=ON -DHL_BUILD_TEST_TARGET=ON
if errorlevel 1 goto :fail

echo [2/3] 编译...
"%CMAKE%" --build "%BUILD_DIR%" %BUILD_ARGS%
if errorlevel 1 goto :fail

echo [3/3] 运行单元测试...
"%TEST_EXE%"
if errorlevel 1 goto :fail

REM release\ is populated by two build chains: daemon via CMake POST_BUILD;
REM WinUI main app via build-ui.bat. Legacy Win32 exe is no longer written to release\.
echo.
echo ============================================================
echo Build OK!
echo   Daemon EXE: %CD%\build-vs\bin\Release\PlugOrbit.Daemon.exe
echo   Daemon synced to release\PlugOrbit.Daemon.exe by POST_BUILD
echo   WinUI main app (PlugOrbit.exe) is built by build-ui.bat
echo ============================================================
exit /b 0

:fail
echo.
echo 构建失败，请检查上方错误信息。
exit /b 1
