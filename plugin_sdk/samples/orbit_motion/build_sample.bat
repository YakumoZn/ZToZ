@echo off
rem ============================================================
rem ZToZ v0.5.0 5.0-B orbit_motion pure C sample plugin build
rem   Tool : MSVC 2022 (14.40.33807), /TC /W4 /utf-8 /MT
rem   Out  : orbit_motion.dll (no third-party DLL dependencies)
rem ============================================================
setlocal
cd /d "%~dp0"

set "MSVC_ROOT=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\MSVC\14.40.33807"

call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 ( echo [ERROR] vcvars64.bat failed & exit /b 1 )

set "INCLUDE=D:\WinSDK_22621\c\Include\10.0.22621.0\um;D:\WinSDK_22621\c\Include\10.0.22621.0\shared;D:\WinSDK_22621\c\Include\10.0.22621.0\ucrt;D:\WinSDK_22621\c\Include\10.0.22621.0\winrt;%MSVC_ROOT%\include"
set "LIB=D:\WinSDK_22621\c\um\x64;D:\WinSDK_22621\c\ucrt\x64;%MSVC_ROOT%\lib\x64"

cl /nologo /TC /W4 /utf-8 /MT /LD /I "..\..\..\src" orbit_motion.c /Fe:orbit_motion.dll
if errorlevel 1 ( echo [ERROR] cl.exe failed & exit /b 1 )

echo.
echo [OK] orbit_motion.dll built.
endlocal
