@echo off
setlocal
if not exist "third_party\sqlite\sqlite3.c" (
    echo [ERROR] Please place sqlite3.c and sqlite3.h in third_party\sqlite\
    echo         Download from https://www.sqlite.org/download.html
    exit /b 1
)

cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 exit /b 1

cmake --build build --config Release --parallel
if errorlevel 1 exit /b 1

echo.
echo Built: build\Release\raven_x.exe
