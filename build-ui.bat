@echo off
chcp 65001 >nul
REM ============================================================
REM PlugOrbit UI (WinUI 3 C#) one-shot build script
REM 1) dotnet restore (packages-cache local source first)
REM 2) dotnet build Release x64 (self-contained)
REM 3) Copy output (exe + runtime) to release\
REM Full output also written to build-ui.log for troubleshooting
REM ============================================================
setlocal EnableExtensions
cd /d "%~dp0"
set "DOTNET_CLI_UI_LANGUAGE=en"

rem /NoPause: do not wait for a key press (used by build-all.bat / CI).
set "HL_NO_PAUSE="
if "%~1"=="" goto :args_done
for %%A in (%*) do if /I "%%~A"=="/NoPause" set "HL_NO_PAUSE=1"
:args_done

if not exist build-ui mkdir build-ui
type nul > build-ui.log

where dotnet >nul 2>nul
if errorlevel 1 goto :no_dotnet

echo [1/2] 还原并编译（Release x64 自包含）...
echo [1/2] dotnet build >> build-ui.log
dotnet build PlugOrbit.UI.csproj -c Release -v:m >> build-ui.log 2>&1
if errorlevel 1 goto :fail

echo [2/2] 同步产物到 release\...
if not exist release mkdir release
set "OUTDIR=%CD%\bin\Release\net10.0-windows10.0.19041.0\win-x64"
if not exist "%OUTDIR%" goto :no_outdir
REM Guard: OUTDIR once contained a leftover release\ directory, which xcopy /E
REM copied into release\release\ recursively (grew to 8GB+). Clean both before sync.
if exist "%OUTDIR%\release" rmdir /S /Q "%OUTDIR%\release"
if exist "%CD%\release\release" rmdir /S /Q "%CD%\release\release"
xcopy /E /Y /D "%OUTDIR%\*" "%CD%\release\" >nul
REM Sync failure must be fatal: previously xcopy Sharing violation was ignored
REM and Build OK was printed even though release\ still held the old exe.
if errorlevel 1 (
    echo [ERROR] Failed to sync release\ - target files may be locked by a running PlugOrbit.
    echo Close the tray app and main window, then retry. See build-ui.log.
    echo xcopy failed >> build-ui.log
    if not defined HL_NO_PAUSE pause
    exit /b 1
)
REM Sync repo release\ to the real installed runtime directory.
REM Without this step "Build OK" only updated the staging folder while the user
REM kept running stale dll/pri from the install dir (config/ and logs/ untouched).
set "INSTALL_DIR=%HL_INSTALL_DIR%"
if not defined INSTALL_DIR set "INSTALL_DIR=D:\Program Files\PlugOrbit"
if exist "%INSTALL_DIR%\*" (
    where python >nul 2>nul
    if errorlevel 1 (
        echo [ERROR] python not found; cannot sync installed runtime directory: %INSTALL_DIR%
        exit /b 1
    )
    python "%CD%\scripts\sync-runtime.py" --from "%CD%\release" --to "%INSTALL_DIR%"
    if errorlevel 1 (
        echo [ERROR] Installed runtime sync incomplete: %INSTALL_DIR%
        echo Build and release sync succeeded; exit the running PlugOrbit UI and tray daemon,
        echo then rerun: python scripts\sync-runtime.py --from "%CD%\release" --to "%INSTALL_DIR%"
        exit /b 1
    )
)

echo.
echo ============================================================
echo Build OK!
echo   Main app: release\PlugOrbit.exe
echo   Self-contained: .NET and WinUI runtimes are bundled in release\
echo ============================================================
echo.
if not defined HL_NO_PAUSE pause
exit /b 0

:no_dotnet
echo 构建失败：未找到 dotnet SDK（需要 .NET 10/11 SDK）。
echo dotnet not found >> build-ui.log
if not defined HL_NO_PAUSE pause
exit /b 1

:no_outdir
echo 构建成功但未找到输出目录：%OUTDIR%
echo output dir not found >> build-ui.log
if not defined HL_NO_PAUSE pause
exit /b 1

:fail
echo.
echo 构建失败，详细日志见 build-ui.log，最后 40 行：
powershell -NoProfile -Command "Get-Content build-ui.log -Tail 40"
if not defined HL_NO_PAUSE pause
exit /b 1
