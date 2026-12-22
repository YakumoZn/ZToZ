@echo off
rem ============================================================
rem Z2z Virtual Camera - 64-bit build: z2z_vcam64.dll
rem   SDK : D:\WinSDK_22621 (x64 headers + x64 libs)
rem   Tool : MSVC 2022 (14.40.33807), /MT static CRT
rem ============================================================
setlocal
cd /d "%~dp0"

set "MSVC_ROOT=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\MSVC\14.40.33807"

call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 ( echo [ERROR] vcvars64.bat failed & exit /b 1 )

set "INCLUDE=D:\WinSDK_22621\c\Include\10.0.22621.0\um;D:\WinSDK_22621\c\Include\10.0.22621.0\shared;D:\WinSDK_22621\c\Include\10.0.22621.0\ucrt;%MSVC_ROOT%\include"
set "LIB=D:\WinSDK_22621\c\um\x64;D:\WinSDK_22621\c\ucrt\x64;%MSVC_ROOT%\lib\x64"

cl /nologo /c /O2 /MT /EHsc /utf-8 /std:c++17 /W4 /WX /D_WINDLL /D_WIN32_WINNT=0x0A00 /DUNICODE /D_UNICODE vcam_filter.cpp vcam_dll.cpp
if errorlevel 1 ( echo [ERROR] cl.exe failed & exit /b 1 )

link /nologo /DLL /OUT:z2z_vcam64.dll /DEF:vcam.def /SUBSYSTEM:WINDOWS vcam_filter.obj vcam_dll.obj strmiids.lib ole32.lib oleaut32.lib advapi32.lib uuid.lib winmm.lib
if errorlevel 1 ( echo [ERROR] link.exe failed & exit /b 1 )

echo.
echo [OK] z2z_vcam64.dll built.
endlocal
