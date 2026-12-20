rem Copyright (c) 2026 softwareSkycmd
rem 协议：PolyForm Noncommercial License 1.0.0，详见 LICENSE。
@echo off
setlocal EnableDelayedExpansion
title 编译 U 盘设备识别助手
cd /d "%~dp0"

echo ============================================
echo   U 盘设备识别助手 - 编译脚本
echo ============================================
echo.

rem ---------- 定位 gcc ----------
set "GCC="
for %%P in (
    "%LOCALAPPDATA%\Microsoft\WinGet\Packages\BrechtSanders.WinLibs.POSIX.UCRT_Microsoft.Winget.Source_8wekyb3d8bbwe\mingw64\bin\gcc.exe"
    "%ProgramFiles%\mingw64\bin\gcc.exe"
    "%ProgramFiles(x86)%\mingw64\bin\gcc.exe"
    "%ProgramFiles%\WinLibs\mingw64\bin\gcc.exe"
    "C:\mingw64\bin\gcc.exe"
) do (
    if exist %%P set "GCC=%%~P"
)
if not defined GCC (
    for /f "delims=" %%i in ('where gcc 2^>nul') do set "GCC=%%i"
)
if not defined GCC (
    echo [错误] 未找到 gcc。请先安装 MinGW-w64（WinLibs UCRT x86_64）。
    pause
    exit /b 1
)
echo 使用编译器: !GCC!

rem ---------- 编译链接 ----------
echo [编译] usb_detector.c ...
"!GCC!" -O2 -municode -mwindows ^
    usb_detector.c ^
    -o "U盘设备识别助手.exe" ^
    -lsetupapi -lcomctl32 -lshell32 -luser32 -lgdi32 -lkernel32 -ladvapi32
if errorlevel 1 (
    echo [错误] 编译失败。
    pause
    exit /b 1
)

rem ---------- 完成 ----------
echo.
echo [完成] 编译成功。
if exist "U盘设备识别助手.exe" (
    for %%F in ("U盘设备识别助手.exe") do echo 产物: %%~fF  (%%~zF 字节)
)
echo.
echo 说明：程序运行时会自动申请管理员权限（弹出 UAC，点"是"即可）。
pause
