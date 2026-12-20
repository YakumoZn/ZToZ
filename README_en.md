# ZToZ (Z2z)

[简体中文](README.md) | English

A lightweight real-time 2D/3D compositing and screen recording tool for Windows.

Built with pure Win32 + D3D11 + Dear ImGui, keeping the core executable free of external DLLs and heavy frameworks like Qt or CEF (~1 MB zipped; the Browser Source runs as an optional on-demand subprocess). The core idea is simple: record as lightly as OBS while bringing After Effects-style **3D layers, Null & camera parenting**, an **extensible effect stack**, and **3D spatial audio** straight into real-time compositing.

![ZToZ Preview](https://i.ibb.co/SXgH5kgT/Z2z-p2.png)

## Key Features

- **Seamless 2D / 3D Interleaving**  
  Toggle 3D on any layer at any time. Mix 2D screen-space layers and 3D perspective layers freely in depth order, with an independent 3D perspective camera per scene.
- **AE-Style Null Objects & Camera Parenting**  
  Add Null objects and build parent-child hierarchies for both layers and the main 3D camera. Objects stay in place when parenting or unparenting, and camera parenting stays synced across 3D rendering, viewport picking, and 3D spatial audio listener orientation.
- **Modern GPU Capture (WGC & Zero-Injection Game Capture)**  
  - **Window Capture**: Powered by native `Windows.Graphics.Capture` for 60/144fps+ GPU capture with client-area cropping, live cursor toggle, Win11 capture border hiding, auto-reconnection by executable/class/title, and GDI `PrintWindow` fallback.
  - **Game Capture**: Zero DLL injection and anti-cheat safe, offering fullscreen auto-attach, specific window capture, and foreground hotkey capture (`F9`–`F12` / `Ctrl+Shift+G`), with automatic DXGI Desktop Duplication fallback for legacy exclusive-fullscreen titles.
- **Extensible Component Effect Stack (Single-Pass GPU Filters)**  
  Unity-style searchable **+ Add Effect** workflow, scoped automatically by layer type with collapsible cards, bypass toggles, reordering, and modular handlers under `src/effects/`. Ships with in-place **pixel Crop (`px`)**, **YCbCr Chroma Key** (with presets and a cross-window **global screen eyedropper**), and unified premultiplied-alpha layer Opacity.
- **2D / 3D Spatial Audio**  
  Native WASAPI capture for desktop audio and microphone with real-time L/R level meters. When 3D is enabled on an audio layer, the main camera acts as the listener—sound attenuates and pans dynamically based on distance and direction (attach an audio layer to a 3D Null for instant surround effects).
- **OBS-Style Workflow**  
  - Sources: Desktop capture (DXGI Desktop Duplication), WGC window capture, game capture, local images, solid color layers, text, media/video sources, nested scene compositions, and an optional **Browser Source** (standalone CEF 158 off-screen rendering with transparency, custom CSS, and audio capture).
  - Recording: Off-screen clean feed output (no UI panels), defaults to your system Videos folder, with pause/resume, hardware encoding (NVENC / AMF / QSV), and lossless PNG screenshots.
  - Editing: Multi-scene switching, dockable multi-pane workspace, WYSIWYG viewport selection and dragging, right-click orbit camera, full undo/redo history, instant Chinese/English UI switching, and a built-in update checker.
  - Projects: All settings and projects are plain-text JSON (`config.json` / `.z2z`), fully portable, backward-compatible with earlier projects, with automatic workspace saving on exit.

## Quick Start

1. Requires **Windows 10 (1903+) / Windows 11 x64** (hiding the WGC yellow capture border requires Windows 11).
2. Download the latest release zip from [Releases](https://github.com/YakumoZn/ZToZ/releases) and extract it (keep the executable alongside `lang/` and `assets/`).
3. For screen recording, make sure `ffmpeg.exe` is installed (either in your system `PATH` or in `C:\ffmpeg\bin\`).
4. To use **Browser Source**, add a Browser layer in the app and click **Download & Install Browser Module** (takes effect without restarting), or manually download it from [browser-cef158](https://github.com/YakumoZn/ZToZ/releases/tag/browser-cef158) and extract to `%LOCALAPPDATA%\z2z\browser\`.
5. Double-click `z2z_render.exe` to run. First launch automatically loads the built-in demo scene.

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

Requires Windows 10/11, **Windows 11 SDK (`10.0.22000.0` or newer; `10.0.22621.0` recommended)**, and MSVC (Visual Studio 2022 Developer Command Prompt). Build the main executable with:

```bat
rc /nologo /fo src\z2z.res src\z2z.rc
cl /nologo /utf-8 /D_CRT_SECURE_NO_WARNINGS /EHsc /O2 /std:c++20 ^
   /I src /I third_party /I third_party\imgui /Fe:z2z_render.exe ^
   src\main.cpp src\compositor.cpp src\effect.cpp src\texture.cpp ^
   src\capture.cpp src\command.cpp src\ui.cpp src\ui_preview.cpp ^
   src\ui_layers.cpp src\ui_properties.cpp src\ui_mixer.cpp src\ui_settings.cpp ^
   src\effects\effect_registry.cpp src\effects\effect_crop.cpp ^
   src\effects\effect_chroma_key.cpp src\image.cpp src\project.cpp ^
   src\output.cpp src\wgc_capture.cpp src\window_capture.cpp src\game_capture.cpp ^
   src\settings.cpp src\i18n.cpp src\audio.cpp src\updater.cpp ^
   src\text_source.cpp src\media_source.cpp ^
   src\browser_source.cpp src\browser_installer.cpp src\z2z.res ^
   third_party\imgui\imgui.cpp third_party\imgui\imgui_draw.cpp ^
   third_party\imgui\imgui_tables.cpp third_party\imgui\imgui_widgets.cpp ^
   third_party\imgui\imgui_impl_win32.cpp third_party\imgui\imgui_impl_dx11.cpp ^
   /link d3d11.lib dxgi.lib d3dcompiler.lib dxguid.lib user32.lib ^
   windowscodecs.lib ole32.lib comdlg32.lib shell32.lib gdi32.lib ^
   winhttp.lib gdiplus.lib mfplat.lib mfreadwrite.lib mfuuid.lib ^
   winmm.lib runtimeobject.lib dwmapi.lib