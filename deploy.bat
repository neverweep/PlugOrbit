@echo off
chcp 65001 >nul
REM 同步 release\ 到部署目录；必须保护用户运行配置，禁止用构建产物里的旧快照覆盖。
REM rules.json / rules.json.bak* 只在用户明确要求重置规则时手工复制。
setlocal
set "SRC=%~dp0release"
set "DST=D:\Program Files\PlugOrbit"
if not exist "%SRC%" (echo 缺少 release 目录 & exit /b 1)
if not exist "%DST%" (echo 缺少部署目录 %DST% & exit /b 1)

robocopy "%SRC%" "%DST%" /E ^
  /XF PlugOrbit.Daemon.exe rules.json rules.json.bak rules.json.bak.1 rules.json.bak.2 rules.json.bak.3 ^
  /NFL /NDL /NJH /NJS
if errorlevel 8 (echo 部署失败，robocopy 退出码 %ERRORLEVEL% & exit /b 1)
echo 已部署到 %DST%（用户规则配置已保留）
