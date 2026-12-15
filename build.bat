@echo off
setlocal
cd /d "%~dp0"

set "VISE_SDK_DIR=%~1"
set "BUILD_DIR=%~dp0bin\build"

where cmake >nul 2>nul || (echo cmake is not on PATH. & exit /b 1)

if defined VISE_SDK_DIR (
    cmake -S . -B "%BUILD_DIR%" -A x64 "-DVEXARDISCORDPORTVI_VISE_SDK:PATH=%VISE_SDK_DIR%" || exit /b 1
) else (
    cmake -S . -B "%BUILD_DIR%" -A x64 "-DVEXARDISCORDPORTVI_VISE_SDK:PATH=" || exit /b 1
)
cmake --build "%BUILD_DIR%" --config Release || exit /b 1

echo Output: %BUILD_DIR%\Release\VexarDiscordPortVI.exe
