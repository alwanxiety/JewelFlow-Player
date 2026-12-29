@echo off
setlocal
set "APPDIR=%~dp0release\JewelFlow"
if not exist "%APPDIR%\JewelPlayer.exe" (
    echo JewelPlayer.exe not found in "%APPDIR%"
    pause
    exit /b 1
)
cd /d "%APPDIR%"
start "" "JewelPlayer.exe" --shortcut-prompt
endlocal
