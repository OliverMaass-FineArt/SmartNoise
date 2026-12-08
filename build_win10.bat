@echo off
setlocal enabledelayedexpansion

echo ========================================================
echo  SlateSmartNoise VST3 Builder - Windows 10 (Ableton Live 10)
echo ========================================================

where cmake >nul 2>nul
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] CMake not found in PATH. Install CMake 3.22+ first.
    exit /b 1
)

if not exist build mkdir build

cmake -B build -A x64
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] CMake configure failed. Ensure Visual Studio C++ Desktop workload is installed.
    exit /b 1
)

cmake --build build --config Release --target SlateSmartNoise_VST3 --parallel
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] VST3 build failed.
    exit /b 1
)

set "VST3_OUT=build\SlateSmartNoise_artefacts\Release\VST3\SlateSmartNoise.vst3"
echo.
echo [SUCCESS] Built VST3 bundle at: %VST3_OUT%
echo Copy "%VST3_OUT%" into "C:\Program Files\Common Files\VST3\"
pause
