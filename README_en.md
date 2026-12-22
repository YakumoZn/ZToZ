# ZToZ (Z2z)

[![LINUX DO](https://img.shields.io/badge/LINUX%20DO-linux.do-blue)](https://linux.do)

[简体中文](README.md) | English

A lightweight real-time 2D/3D compositing, recording, and streaming tool for Windows.

Built with pure Win32 + D3D11 + Dear ImGui, keeping the core executable free of external DLLs and heavy frameworks like Qt or CEF (~1.4 MB zipped; the Browser Source runs as an optional on-demand subprocess). The core idea is simple: record and stream as lightly as OBS while bringing After Effects-style **3D layers, Null & camera parenting**, an **extensible effect stack**, and **3D spatial audio** straight into real-time compositing.

![ZToZ Preview](https://i.ibb.co/SXgH5kgT/Z2z-p2.png)

## Key Features

- **Seamless 2D / 3D Interleaving**  
  Toggle 3D on any layer at any time. Mix 2D screen-space layers and 3D perspective layers freely in depth order, with an independent 3D perspective camera per scene.
- **AE-Style Null Objects & Camera Parenting**  
  Add Null objects and build parent-child hierarchies for both layers and the main 3D camera. Objects stay in place when parenting or unparenting, and camera parenting stays synced across 3D rendering, viewport picking, and 3D spatial audio listener orientation.
- **Modern GPU Capture (WGC & Zero-Injection Game Capture)**  
  - **Window Capture**: Powered by native `Windows.Graphics.Capture` for 60/144fps+ GPU capture with client-area cropping, live cursor toggle, Win11 capture border hiding, auto-reconnection by executable/class/title, and GDI `PrintWindow` fallback.
  - **Game Capture**: Zero DLL injection and anti-cheat safe, offering fullscreen auto-attach, specific window capture, and foreground hotkey capture (`F9`–`F12` / `Ctrl+Shift+G`), with automatic DXGI Desktop Duplication fallback for legacy exclusive-fullscreen titles.
- **Extensible Component Effect Stack (GPU Filters)**  
  Unity-style searchable **+ Add Effect** workflow, scoped automatically by layer type with collapsible cards, bypass toggles, reordering, and modular handlers under `src/effects/`. Ships with in-place **pixel Crop (`px`)**, **YCbCr Chroma Key** (with presets and a cross-window **global screen eyedropper**), **Kawase Blur** (with edge lock), **Shape Mask** (rectangle, ellipse/circle, rounded rectangle, diamond with feather and invert), **Drop Shadow / Outer Glow**, and unified premultiplied-alpha layer Opacity.
- **2D / 3D Spatial Audio**  
  Native WASAPI capture for desktop audio and microphone with real-time L/R level meters. When 3D is enabled on an audio layer, the main camera acts as the listener—sound attenuates and pans dynamically based on distance and direction (attach an audio layer to a 3D Null for instant surround effects).
- **Virtual Camera & Native RTMP Streaming**  
  - **Virtual Camera**: Hand-written x64/x86 DirectShow filters (`z2z_vcam64.dll` / `z2z_vcam32.dll`) running at up to 60 FPS for OBS, Bilibili Livehime, browsers, WeChat, Tencent Meeting, and more. Falls back to the standby screen when stopped or closed. One-click admin prompt for global registration; uninstall anytime in Settings.
  - **Native RTMP Streaming**: Stream directly to Bilibili, Twitch, YouTube, or any custom RTMP server without OBS. Supports hardware encoding, CBR / 2s GOP, and runs alongside recording and the virtual camera. Your stream key is masked by default and saved locally in `config.json` (never inside `.z2z` project files).
- **OBS-Style Workflow**  
  - Sources: Desktop capture (DXGI Desktop Duplication), WGC window capture, game capture, local images, solid color layers, text, media/video sources, nested scene compositions, and an optional **Browser Source** (standalone CEF 158 off-screen rendering with transparency, custom CSS, and audio capture).
  - Recording: Off-screen clean feed output (no UI panels), defaults to your system Videos folder, with pause/resume, hardware encoding (NVENC / AMF / QSV), and lossless PNG screenshots—runnable alongside streaming and the virtual camera.
  - Editing: Multi-scene switching, dockable multi-pane workspace, WYSIWYG viewport selection and dragging, right-click orbit camera, full undo/redo history, instant Chinese/English/Japanese UI switching, and a built-in update checker.
  - Projects: All settings and projects are plain-text JSON (`config.json` / `.z2z`), fully portable, backward-compatible with earlier projects, with automatic workspace saving on exit.

## Quick Start

1. Requires **Windows 10 (1903+) / Windows 11 x64** (hiding the WGC yellow capture border requires Windows 11).
2. Download the latest release zip from [Releases](https://github.com/YakumoZn/ZToZ/releases) and extract it (keep the executable alongside `z2z_vcam64.dll`, `z2z_vcam32.dll`, `lang/`, and `assets/`).
3. For recording or streaming, make sure `ffmpeg.exe` is installed (either in your system `PATH` or in `C:\ffmpeg\bin\`, or download it inside the app).
4. To use the **Virtual Camera**, click **Start Virtual Camera** in the Controls panel and approve the one-time admin prompt; uninstall anytime under `Settings → Virtual Camera`.
5. To use **Browser Source**, add a Browser layer in the app and click **Download & Install Browser Module** (takes effect without restarting), or manually download it from [browser-cef158](https://github.com/YakumoZn/ZToZ/releases/tag/browser-cef158) and extract to `%LOCALAPPDATA%\z2z\browser\`.
6. Double-click `z2z_render.exe` to run. First launch automatically loads the built-in demo scene.

### Common Controls

| Action | Description |
| :--- | :--- |
| Left-click / drag in preview | Select and move layers, Nulls, or 3D audio markers |
| Right-drag / scroll in preview | Orbit / zoom the current scene's 3D camera |
| `Ctrl + Z` / `Ctrl + Y` | Undo / Redo |
| `Ctrl + D` | Duplicate selected layer |
| `Ctrl + S` | Save `.z2z` project |
| `Delete` | Delete selected layer |

## Building from Source

Requires Windows 10/11, **Windows 11 SDK (`10.0.22000.0` or newer; `10.0.22621.0` recommended)**, and MSVC (Visual Studio 2022 Developer Command Prompt).

Run `build_main.bat` in the repository root, or build the main executable manually with:

```bat
rc /nologo /fo src\z2z.res src\z2z.rc
cl /nologo /utf-8 /D_CRT_SECURE_NO_WARNINGS /EHsc /O2 /MT /std:c++20 ^
   /I src /I third_party /I third_party\imgui /Fe:z2z_render.exe ^
   src\main.cpp src\compositor.cpp src\effect.cpp src\texture.cpp ^
   src\capture.cpp src\command.cpp src\ui.cpp src\ui_preview.cpp ^
   src\ui_layers.cpp src\ui_properties.cpp src\ui_mixer.cpp src\ui_settings.cpp ^
   src\effects\effect_registry.cpp src\effects\effect_crop.cpp ^
   src\effects\effect_chroma_key.cpp src\effects\effect_blur.cpp ^
   src\effects\effect_shape_mask.cpp src\effects\effect_drop_shadow.cpp ^
   src\image.cpp src\project.cpp src\output.cpp ^
   src\vcam_output.cpp src\streamer.cpp ^
   src\wgc_capture.cpp src\window_capture.cpp src\game_capture.cpp ^
   src\settings.cpp src\i18n.cpp src\audio.cpp src\updater.cpp ^
   src\text_source.cpp src\media_source.cpp ^
   src\browser_source.cpp src\browser_installer.cpp src\z2z.res ^
   third_party\imgui\imgui.cpp third_party\imgui\imgui_draw.cpp ^
   third_party\imgui\imgui_tables.cpp third_party\imgui\imgui_widgets.cpp ^
   third_party\imgui\imgui_impl_win32.cpp third_party\imgui\imgui_impl_dx11.cpp ^
   /link d3d11.lib dxgi.lib d3dcompiler.lib dxguid.lib user32.lib ^
   windowscodecs.lib ole32.lib comdlg32.lib shell32.lib gdi32.lib ^
   winhttp.lib gdiplus.lib mfplat.lib mfreadwrite.lib mfuuid.lib ^
   winmm.lib runtimeobject.lib dwmapi.lib mmdevapi.lib
```

To rebuild the dual-architecture virtual camera filters, run `vcam\build_vcam64.bat` and `vcam\build_vcam32.bat`, then copy `z2z_vcam64.dll` and `z2z_vcam32.dll` next to `z2z_render.exe`.