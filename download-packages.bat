@echo off
chcp 65001 >nul
REM Thin wrapper: run the PowerShell downloader, keep window open.
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\download-packages.ps1"
echo.
pause
