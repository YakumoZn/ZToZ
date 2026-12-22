@echo off
rem ============================================================
rem Z2z Virtual Camera - 32-bit build: z2z_vcam32.dll
rem   SDK : Windows Kits 10.0.16299.0 (x86 headers + x86 libs, whole set)
rem   Tool : MSVC 2022 (14.40.33807) vcvarsamd64_x86, /MT static CRT
rem ============================================================
setlocal
cd /d "%~dp0"

set "MSVC_ROOT=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\MSVC\14.40.33807"
set "SDK16299=C:\Program Files (x86)\Windows Kits\10"

call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvarsamd64_x86.bat" >nul
if errorlevel 1 ( echo [ERROR] vcvarsamd64_x86.bat failed & exit /b 1 )

set "INCLUDE=%SDK16299%\Include\10.0.16299.0\um;%SDK16299%\Include\10.0.16299.0\shared;%SDK16299%\Include\10.0.16299.0\ucrt;%MSVC_ROOT%\include"
set "LIB=%SDK16299%\Lib\10.0.16299.0\um\x86;%SDK16299%\Lib\10.0.16299.0\ucrt\x86;%MSVC_ROOT%\lib\x86"

cl /nologo /c /O2 /MT /EHsc /utf-8 /std:c++17 /W4 /WX /D_WINDLL /D_WIN32_WINNT=0x0A00 /DUNICODE /D_UNICODE vcam_filter.cpp vcam_dll.cpp
if errorlevel 1 ( echo [ERROR] cl.exe failed & exit /b 1 )

link /nologo /DLL /OUT:z2z_vcam32.dll /DEF:vcam.def /SUBSYSTEM:WINDOWS /MACHINE:X86 vcam_filter.obj vcam_dll.obj strmiids.lib ole32.lib oleaut32.lib advapi32.lib uuid.lib winmm.lib
if errorlevel 1 ( echo [ERROR] link.exe failed & exit /b 1 )

echo.
echo [OK] z2z_vcam32.dll built.
endlocal
