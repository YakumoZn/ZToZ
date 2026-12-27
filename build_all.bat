@echo off
rem ============================================================
rem Z2z unified build / verification entry
rem   build_all.bat               : build main + validate language JSON
rem   build_all.bat --check       : validate only (no build)
rem   build_all.bat --with-vcam   : build main + vcam if script exists + validate
rem   build_all.bat --help        : usage
rem ============================================================
setlocal EnableExtensions EnableDelayedExpansion
cd /d "%~dp0"

if "%~1"=="" goto :do_default
if /i "%~1"=="--help" goto :usage_ok
if /i "%~1"=="--check" goto :do_check
if /i "%~1"=="--with-vcam" goto :do_with_vcam

echo [ERROR] unknown argument: %~1
goto :usage_fail

:do_default
echo [build] build_main.bat
call "%~dp0build_main.bat"
if errorlevel 1 (
    echo [FAIL] build_main.bat failed
    exit /b 1
)
cd /d "%~dp0"
call :validate_langs
if errorlevel 1 exit /b 1
call :check_exe
if errorlevel 1 exit /b 1
echo [OK] build_all completed
exit /b 0

:do_check
echo [check] language JSON + z2z_render.exe
call :validate_langs
if errorlevel 1 exit /b 1
call :check_exe
if errorlevel 1 exit /b 1
echo [OK] build_all --check completed
exit /b 0

:do_with_vcam
echo [build] build_main.bat
call "%~dp0build_main.bat"
if errorlevel 1 (
    echo [FAIL] build_main.bat failed
    exit /b 1
)
cd /d "%~dp0"
call :build_vcam
if errorlevel 1 exit /b 1
call :validate_langs
if errorlevel 1 exit /b 1
call :check_exe
if errorlevel 1 exit /b 1
echo [OK] build_all --with-vcam completed
exit /b 0

:build_vcam
if exist "build_vcam.bat" (
    echo [build] vcam: build_vcam.bat
    call "build_vcam.bat"
    if errorlevel 1 (
        echo [FAIL] build_vcam.bat failed
        exit /b 1
    )
    cd /d "%~dp0"
    exit /b 0
)
set "VCAM_FOUND=0"
if exist "vcam\build_vcam64.bat" (
    echo [build] vcam: vcam\build_vcam64.bat
    call "vcam\build_vcam64.bat"
    if errorlevel 1 (
        echo [FAIL] vcam\build_vcam64.bat failed
        exit /b 1
    )
    cd /d "%~dp0"
    set "VCAM_FOUND=1"
)
if exist "vcam\build_vcam32.bat" (
    echo [build] vcam: vcam\build_vcam32.bat
    call "vcam\build_vcam32.bat"
    if errorlevel 1 (
        echo [FAIL] vcam\build_vcam32.bat failed
        exit /b 1
    )
    cd /d "%~dp0"
    set "VCAM_FOUND=1"
)
if "!VCAM_FOUND!"=="0" (
    echo [ERROR] vcam build script not found in root or vcam\
    exit /b 1
)
exit /b 0

:validate_langs
powershell -NoProfile -ExecutionPolicy Bypass -Command "$ErrorActionPreference='Stop'; try { $files=@('lang/zh-CN.json','lang/en-US.json','lang/ja-JP.json'); $all=@(); $counts=@(); foreach($f in $files) { $p=Join-Path (Get-Location) $f; if(-not (Test-Path -LiteralPath $p)) { Write-Host ('[FAIL] missing ' + $f); exit 1 }; $raw=[IO.File]::ReadAllBytes($p); if($raw.Length -ge 3 -and $raw[0] -eq 239 -and $raw[1] -eq 187 -and $raw[2] -eq 191) { Write-Host ('[FAIL] BOM ' + $f); exit 1 }; $enc=[Text.UTF8Encoding]::new($false,$true); $text=$enc.GetString($raw); $obj=$text | ConvertFrom-Json; $props=@($obj.PSObject.Properties); $empty=@($props | Where-Object { $null -eq $_.Value -or (([string]$_.Value).Trim().Length -eq 0) }); if($empty.Count -gt 0) { Write-Host ('[FAIL] empty value ' + $f); exit 1 }; $names=@($props | ForEach-Object { $_.Name }); $all += (($names | Sort-Object) -join ([char]10)); $counts += $names.Count; Write-Host ('[OK] ' + $f + ' keys=' + $names.Count) }; if($counts[0] -ne $counts[1] -or $counts[1] -ne $counts[2] -or $all[0] -ne $all[1] -or $all[1] -ne $all[2]) { Write-Host '[FAIL] language key sets differ'; exit 1 }; Write-Host '[OK] language keys equal' } catch { Write-Host ('[FAIL] ' + $_.Exception.Message); exit 1 }"
if errorlevel 1 (
    echo [FAIL] language validation failed
    exit /b 1
)
exit /b 0

:check_exe
if not exist "z2z_render.exe" (
    echo [FAIL] z2z_render.exe not found
    exit /b 1
)
for %%F in ("z2z_render.exe") do echo [OK] z2z_render.exe bytes=%%~zF time=%%~tF
exit /b 0

:usage_ok
call :usage
exit /b 0

:usage_fail
call :usage
exit /b 2

:usage
echo Usage:
echo   build_all.bat              build main + validate language JSON
echo   build_all.bat --check      validate only, no rebuild
echo   build_all.bat --with-vcam  build main + vcam if script exists + validate
echo   build_all.bat --help       show this help
exit /b 0
