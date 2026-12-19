@echo off
rem Build libcef_dll_wrapper.lib + z2z_browser.exe and deploy (no CMake)
setlocal enabledelayedexpansion

set ROOT=%~dp0..
set CEF=%ROOT%\third_party\cef
set OBJ=%ROOT%\browser_host\build_obj
set OUT=%ROOT%\browser

if not exist "%OBJ%" mkdir "%OBJ%"
if not exist "%OUT%" mkdir "%OUT%"

call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1

set DEFS=/DWIN32 /D_WIN32 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 /D__STDC_CONSTANT_MACROS /D__STDC_FORMAT_MACROS /D_FILE_OFFSET_BITS=64 /DNDEBUG /DWRAPPING_CEF_SHARED /DCEF_API_VERSION=CEF_API_VERSION_LAST /D_CRT_SECURE_NO_WARNINGS
set INC=/I"%CEF%" /I"%ROOT%\src" /I"%ROOT%\third_party"
set CFLAGS=/nologo /MP /O2 /MT /EHsc /std:c++20 %DEFS% %INC%

if not exist "%OBJ%\libcef_dll_wrapper.lib" (
  echo [build] compiling libcef_dll_wrapper ...
  dir /s /b "%CEF%\libcef_dll\*.cc" > "%OBJ%\srcs.txt"
  > "%OBJ%\compile.rsp" echo %CFLAGS% /c /Fo"%OBJ%\\"
  for /f "usebackq delims=" %%f in ("%OBJ%\srcs.txt") do >> "%OBJ%\compile.rsp" echo "%%f"
  cl @"%OBJ%\compile.rsp" 2>&1
  if errorlevel 1 (echo WRAPPER COMPILE FAILED & exit /b 1)
  dir /b "%OBJ%\*.obj" > "%OBJ%\objs.txt"
  set OBJS=
  for /f "delims=" %%f in (%OBJ%\objs.txt) do set OBJS=!OBJS! "%OBJ%\%%f"
  lib /nologo /OUT:"%OBJ%\libcef_dll_wrapper.lib" !OBJS! 2>&1
  if errorlevel 1 (echo LIB FAILED & exit /b 1)
  del "%OBJ%\*.obj" 2>nul
)
echo [build] libcef_dll_wrapper.lib ready

cl %CFLAGS% /c /Fo"%OBJ%\main.obj" "%ROOT%\browser_host\main.cpp" 2>&1
if errorlevel 1 (echo MAIN COMPILE FAILED & exit /b 1)

set SYSLIBS=user32.lib gdi32.lib ole32.lib oleaut32.lib uuid.lib comdlg32.lib advapi32.lib shell32.lib shlwapi.lib winmm.lib comctl32.lib d3d9.lib d3d11.lib dxgi.lib dxguid.lib dbghelp.lib propsys.lib psapi.lib rpcrt4.lib version.lib wininet.lib ws2_32.lib delayimp.lib
link /nologo /OUT:"%OUT%\z2z_browser.exe" /SUBSYSTEM:WINDOWS /MACHINE:X64 "%OBJ%\main.obj" "%OBJ%\libcef_dll_wrapper.lib" "%CEF%\Release\libcef.lib" %SYSLIBS% 2>&1
if errorlevel 1 (echo LINK FAILED & exit /b 1)
echo [build] z2z_browser.exe OK

copy /y "%CEF%\Release\*.dll" "%OUT%\" >nul
copy /y "%CEF%\Release\*.bin" "%OUT%\" >nul
copy /y "%CEF%\Release\*.json" "%OUT%\" >nul
copy /y "%CEF%\Resources\*.pak" "%OUT%\" >nul
copy /y "%CEF%\Resources\icudtl.dat" "%OUT%\" >nul
if not exist "%OUT%\locales" mkdir "%OUT%\locales"
copy /y "%CEF%\Resources\locales\zh-CN.pak" "%OUT%\locales\" >nul
copy /y "%CEF%\Resources\locales\en-US.pak" "%OUT%\locales\" >nul
echo [deploy] browser\ ready
endlocal
