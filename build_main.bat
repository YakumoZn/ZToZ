@echo off
rem ============================================================
rem Z2z main program build - 64-bit: z2z_render.exe
rem   SDK : D:\WinSDK_22621 (x64 headers + x64 libs)
rem   Tool : MSVC 2022 (14.40.33807), /MT static CRT, 0 error/0 warning
rem ============================================================
setlocal
cd /d "%~dp0"

set "MSVC_ROOT=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\MSVC\14.40.33807"

call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 ( echo [ERROR] vcvars64.bat failed & exit /b 1 )

set "INCLUDE=D:\WinSDK_22621\c\Include\10.0.22621.0\um;D:\WinSDK_22621\c\Include\10.0.22621.0\shared;D:\WinSDK_22621\c\Include\10.0.22621.0\ucrt;D:\WinSDK_22621\c\Include\10.0.22621.0\winrt;%MSVC_ROOT%\include"
set "LIB=D:\WinSDK_22621\c\um\x64;D:\WinSDK_22621\c\ucrt\x64;%MSVC_ROOT%\lib\x64"

rem resource (rc.exe from D:\WinSDK_22621)
"D:\WinSDK_22621\c\bin\10.0.22621.0\x64\rc.exe" /nologo /fo src\z2z.res src\z2z.rc
if errorlevel 1 ( echo [ERROR] rc.exe failed & exit /b 1 )

cl /nologo /utf-8 /D_CRT_SECURE_NO_WARNINGS /EHsc /O2 /MT /std:c++20 ^
   /I src /I third_party /I third_party\imgui /Fe:z2z_render.exe ^
   src\main.cpp src\compositor.cpp src\effect.cpp src\texture.cpp ^
   src\capture.cpp src\command.cpp src\ui.cpp src\ui_preview.cpp ^
   src\ui_layers.cpp src\ui_properties.cpp src\ui_mixer.cpp src\ui_settings.cpp ^
   src\effects\effect_registry.cpp src\effects\effect_crop.cpp ^
   src\effects\effect_chroma_key.cpp src\effects\effect_audio_gain.cpp ^
   src\effects\effect_audio_gate.cpp src\effects\effect_audio_compressor.cpp ^
   src\effects\effect_color_correction.cpp src\effects\effect_rounded_rect.cpp ^
   src\effects\effect_blur.cpp src\effects\effect_shape_mask.cpp src\effects\effect_drop_shadow.cpp ^
   src\image.cpp src\project.cpp src\output.cpp src\mf_recorder.cpp src\vcam_output.cpp src\streamer.cpp src\camera_source.cpp src\hotkey_manager.cpp src\tray_icon.cpp src\region_selector.cpp src\mouse_highlight.cpp src\replay_buffer.cpp src\diagnostics.cpp src\plugin_manager.cpp src\plugin_ui.cpp ^
   src\wgc_capture.cpp src\window_capture.cpp src\game_capture.cpp ^
   src\settings.cpp src\i18n.cpp src\audio.cpp src\updater.cpp ^
   src\text_source.cpp src\media_source.cpp src\browser_source.cpp ^
   src\browser_installer.cpp src\ffmpeg_installer.cpp src\z2z.res ^
   third_party\imgui\imgui.cpp third_party\imgui\imgui_draw.cpp ^
   third_party\imgui\imgui_tables.cpp third_party\imgui\imgui_widgets.cpp ^
   third_party\imgui\imgui_impl_win32.cpp third_party\imgui\imgui_impl_dx11.cpp ^
   /link d3d11.lib dxgi.lib d3dcompiler.lib dxguid.lib user32.lib ^
   windowscodecs.lib ole32.lib comdlg32.lib shell32.lib gdi32.lib ^
   winhttp.lib bcrypt.lib gdiplus.lib mfplat.lib mfreadwrite.lib mfuuid.lib ^
   winmm.lib runtimeobject.lib dwmapi.lib mmdevapi.lib advapi32.lib mf.lib
if errorlevel 1 ( echo [ERROR] cl.exe failed & exit /b 1 )

echo.
echo [OK] z2z_render.exe built.
endlocal
