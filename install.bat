@echo off
setlocal EnableExtensions
title Vexar DiscordPort VI Installer

set "APP_DIR=%LOCALAPPDATA%\VexarDiscordPortVI"
set "APP_EXE=%APP_DIR%\VexarDiscordPortVI.exe"
set "APP_DOWNLOAD=%APP_DIR%\VexarDiscordPortVI.exe.download"
set "APP_URL=https://github.com/aliabdolalinezhad-boop/Vexar-DiscordPort-VI/releases/download/v1.2.0/VexarDiscordPortVI.exe"
set "RELEASES_URL=https://github.com/aliabdolalinezhad-boop/Vexar-DiscordPort-VI/releases/latest"

echo.
echo  Vexar DiscordPort VI v1.2.0 - Installer
echo  ---------------------------------------
echo.
echo  Install folder: %APP_DIR%
echo.

if not exist "%APP_DIR%" mkdir "%APP_DIR%" >nul 2>nul
if not exist "%APP_DIR%" (
    echo  Could not create the install folder.
    echo.
    pause
    exit /b 1
)

if exist "%APP_DOWNLOAD%" del /f /q "%APP_DOWNLOAD%" >nul 2>nul

echo  Downloading VexarDiscordPortVI.exe from GitHub...
curl.exe -L --fail --silent --show-error --output "%APP_DOWNLOAD%" "%APP_URL%" >nul 2>nul
if errorlevel 1 (
    powershell -NoProfile -ExecutionPolicy Bypass -Command "try { [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12; Invoke-WebRequest -UseBasicParsing -Uri '%APP_URL%' -OutFile '%APP_DOWNLOAD%'; exit 0 } catch { exit 1 }" >nul 2>nul
)
if not exist "%APP_DOWNLOAD%" goto :failed

for %%F in ("%APP_DOWNLOAD%") do if %%~zF LSS 1024 (
    del /f /q "%APP_DOWNLOAD%" >nul 2>nul
    goto :failed
)

echo  Stopping the previous version if it is running...
taskkill /f /im VexarDiscordPortVI.exe >nul 2>nul

move /y "%APP_DOWNLOAD%" "%APP_EXE%" >nul 2>nul
if errorlevel 1 goto :failed
if not exist "%APP_EXE%" goto :failed

if exist "%~dp0VexarDiscordPortVI.ini" copy /y "%~dp0VexarDiscordPortVI.ini" "%APP_DIR%\" >nul 2>nul

rem Remove the "downloaded from internet" mark so Windows does not block the app.
powershell -NoProfile -ExecutionPolicy Bypass -Command "Unblock-File -LiteralPath '%APP_EXE%' -ErrorAction SilentlyContinue" >nul 2>nul

echo  Starting Vexar DiscordPort VI...
start "" "%APP_EXE%"
exit /b 0

:failed
del /f /q "%APP_DOWNLOAD%" >nul 2>nul
echo.
echo  Download failed. Check your internet connection and try again.
echo  You can also download VexarDiscordPortVI.exe yourself from:
echo  %RELEASES_URL%
echo.
pause
exit /b 1
