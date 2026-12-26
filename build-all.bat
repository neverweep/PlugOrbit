@echo off
chcp 65001 >nul
REM ============================================================
REM Hardware Launcher unified build entry
REM 1) Stop running processes owned by this repo
REM 2) build.bat: C++ daemon + 87 unit tests
REM 3) build-ui.bat /NoPause: WinUI 3 main app
REM 4) Sync config template and verify release outputs
REM 5) Smoke-Build.ps1: launch app, verify daemon and IPC
REM ============================================================
setlocal EnableExtensions EnableDelayedExpansion
cd /d "%~dp0"
set "ROOT=%CD%"
set "LOG=%CD%\build-all.log"
set "NO_SMOKE="
set "NO_PAUSE="

if "%~1"=="" goto :args_done
for %%A in (%*) do (
    if /I "%%~A"=="/NoSmoke" set "NO_SMOKE=1"
    if /I "%%~A"=="/NoPause" set "NO_PAUSE=1"
)
:args_done

type nul > "%LOG%"
call :log "==== Hardware Launcher unified build %DATE% %TIME% ===="
call :log "Root: %CD%"

call :log "[1/5] Stop running processes owned by this repo..."
powershell -NoProfile -Command "$root=$env:ROOT; Get-CimInstance Win32_Process -Filter 'Name=''PlugOrbit.exe'' OR Name=''PlugOrbit.Daemon.exe'' OR Name=''PlugOrbit.Prompt.exe'' OR Name=''RestartAgent.exe''' | Where-Object { $_.ExecutablePath -and $_.ExecutablePath.StartsWith($root,[System.StringComparison]::OrdinalIgnoreCase) } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }"
if errorlevel 1 call :log "WARN: failed to stop processes; build may fail if files are locked."

call :log "[2/5] Build C++ daemon and unit tests..."
call build.bat
if errorlevel 1 goto :fail

call :log "[3/5] Build C# WinUI 3 main app..."
call build-ui.bat /NoPause
if errorlevel 1 goto :fail

call :log "[4/5] Verify strict language packs and release outputs..."
python "%CD%\scripts\acceptance\check_l10n.py"
if errorlevel 1 goto :fail
if not exist "%CD%\release\config" mkdir "%CD%\release\config"
if exist "%CD%\config\rules.default.json" copy /Y "%CD%\config\rules.default.json" "%CD%\release\config\rules.default.json" >nul

set "MISSING="
if not exist "%CD%\release\PlugOrbit.exe" set "MISSING=!MISSING! PlugOrbit.exe"
if not exist "%CD%\release\PlugOrbit.Daemon.exe" set "MISSING=!MISSING! PlugOrbit.Daemon.exe"
if not exist "%CD%\release\PlugOrbit.Prompt.exe" set "MISSING=!MISSING! PlugOrbit.Prompt.exe"
if not exist "%CD%\release\PlugOrbit.ico" set "MISSING=!MISSING! PlugOrbit.ico"
if not exist "%CD%\release\PlugOrbit.pri" set "MISSING=!MISSING! PlugOrbit.pri"
if not exist "%CD%\release\config\rules.default.json" set "MISSING=!MISSING! config\rules.default.json"
if not exist "%CD%\release\lang\zh-CN\Resources.resw" set "MISSING=!MISSING! lang\zh-CN\Resources.resw"
if not exist "%CD%\release\lang\en-US\Resources.resw" set "MISSING=!MISSING! lang\en-US\Resources.resw"
if defined MISSING (
    call :log "FAIL: release missing:!MISSING!"
    goto :fail
)
call :log "    release outputs verified."

if defined NO_SMOKE goto :skip_smoke
call :log "[5/5] Post-build smoke test (app / daemon / IPC)..."
powershell -NoProfile -ExecutionPolicy Bypass -File "%CD%\scripts\acceptance\Smoke-Build.ps1" -Root "%CD%"
if errorlevel 1 goto :fail
goto :success

:skip_smoke
call :log "[5/5] Smoke test skipped (/NoSmoke)."

:success
call :log "Build OK: release\PlugOrbit.exe + release\PlugOrbit.Daemon.exe"
if not defined NO_PAUSE pause
exit /b 0

:fail
call :log "Build FAILED. See build-all.log and build-ui.log."
if not defined NO_PAUSE pause
exit /b 1

:log
echo %~1
echo %~1 >> "%LOG%"
exit /b 0
