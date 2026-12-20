@echo off
setlocal
echo Building XboxSmartProxy (C++20, LLVM-MinGW)...
llvm-windres app.rc -O coff -o app.res
if errorlevel 1 exit /b 1
clang++ -O3 -std=c++20 -mwindows -Wall -Wextra main.cpp app.res -o XboxSmartProxy.exe -lws2_32 -lwinhttp -lcomctl32 -lgdi32 -lshell32 -ladvapi32 -liphlpapi
if errorlevel 1 exit /b 1
echo Build succeeded: XboxSmartProxy.exe
