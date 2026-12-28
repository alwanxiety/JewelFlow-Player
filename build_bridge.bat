@echo off
setlocal enabledelayedexpansion

echo ============================================================
echo   Building standalone ym_bridge onedir runtime for JewelPlayer
echo ============================================================

set "PY=python"
python -c "import sys" >nul 2>nul
if not errorlevel 1 goto :python_ready
set "PY="
for /d %%D in ("%LOCALAPPDATA%\Programs\Python\Python*") do (
    if exist "%%D\python.exe" set "PY=%%D\python.exe"
)
:python_ready
if not defined PY (
    echo [ERROR] Python not found. Install Python 3 and retry.
    pause
    exit /b 1
)

echo Using: %PY%
"%PY%" -m PyInstaller --onedir --noconfirm --noconsole --clean --collect-all playwright --exclude-module cryptography ym_bridge.py
if errorlevel 1 goto :build_failed
"%PY%" scripts\trim_bridge_runtime.py dist\ym_bridge
if errorlevel 1 goto :build_failed

if not exist dist\ym_bridge\ym_bridge.exe (
    echo.
    echo [ERROR] PyInstaller failed to build dist\ym_bridge\ym_bridge.exe
    goto :build_failed
)
if exist cmake-build-release\_internal rmdir /s /q cmake-build-release\_internal
if errorlevel 1 goto :build_failed
xcopy /e /i /y /q dist\ym_bridge\* cmake-build-release\
if errorlevel 1 goto :build_failed
echo.
echo [SUCCESS] dist\ym_bridge built and copied to cmake-build-release\
pause
exit /b 0

:build_failed
echo.
echo [ERROR] Bridge build failed.
pause
exit /b 1
