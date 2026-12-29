@echo off
setlocal
set "APPDIR=%~dp0release\JewelFlow"
if not exist "%APPDIR%\JewelPlayer.exe" (
    echo JewelPlayer.exe not found in "%APPDIR%"
    pause
    exit /b 1
)
echo 1 - VK Music
echo 2 - Yandex Music
choice /c 12 /n /m "Select service (1 - VK, 2 - Yandex): "
if errorlevel 2 (
    set "HINT_FLAG=--search-auth-hint=yandex"
) else (
    set "HINT_FLAG=--search-auth-hint=vk"
)
cd /d "%APPDIR%"
start "" "JewelPlayer.exe" %HINT_FLAG%
endlocal
