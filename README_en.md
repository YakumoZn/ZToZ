# ZToZ (Z2z)

[简体中文](README.md) | English

A lightweight real-time 2D/3D compositing and screen recording tool for Windows.

Built with pure Win32 + D3D11 + Dear ImGui, keeping the core executable free of heavy frameworks like Qt or CEF (~0.96 MB zipped; the Browser Source runs as an optional on-demand subprocess). The core idea is simple: record as lightly as OBS while bringing After Effects-style **3D layers, null parenting**, and **3D spatial audio** straight into real-time compositing.

![ZToZ Preview](https://i.ibb.co/RkKN2rQD/Z2z-233.png)

## Key Features

- **Seamless 2D / 3D Interleaving**  
  Toggle 3D on any layer at any time. Mix 2D screen-space layers and 3D perspective layers freely in depth order, with an independent 3D perspective camera per scene.
- **AE-Style Null Objects & Parenting**  
  Add Null objects and build parent-child layer hierarchies. Layers stay in place when parenting or unparenting, making it easy to link multiple visual or audio layers together.
- **2D / 3D Spatial Audio**  
  Native WASAPI capture for desktop audio and microphone with real-time L/R level meters. When 3D is enabled on an audio layer, the main camera acts as the listener—sound attenuates and pans dynamically based on distance and direction (attach an audio layer to a 3D Null for instant surround effects).
- **OBS-Style Workflow**  
  - Sources: Desktop capture (DXGI Desktop Duplication), window capture, local images, solid color layers, text, media/video sources, nested scene compositions, and an optional **Browser Source** (standalone CEF 158 off-screen rendering with transparency, custom CSS, and audio capture).
  - Recording: Off-screen clean feed output (no UI panels), pause/resume, hardware encoding (NVENC / AMF / QSV), and lossless PNG screenshots.
  - Editing: Multi-scene switching, WYSIWYG viewport selection and dragging, right-click orbit camera, resizable panels, undo/redo history, and instant Chinese/English UI switching.
  - Projects: All settings and projects are plain-text JSON (`config.json` / `.z2z`), fully portable, with automatic workspace saving on exit.

## Quick Start

1. Download the latest release zip from [Releases](https://github.com/YakumoZn/ZToZ/releases) and extract it (keep the executable alongside `lang/` and `assets/`).
2. For screen recording, make sure `ffmpeg.exe` is installed (either in your system `PATH` or in `C:\ffmpeg\bin\`).
3. To use **Browser Source**, add a Browser layer in the app and click **Download & Install Browser Module** (takes effect without restarting), or manually download it from [browser-cef158](https://github.com/YakumoZn/ZToZ/releases/tag/browser-cef158) and extract to `%LOCALAPPDATA%\z2z\browser\`.
4. Double-click `z2z_render.exe` to run. First launch automatically loads the built-in demo scene.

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

Requires Windows 10/11 and MSVC (Visual Studio 2022 Developer Command Prompt). Build the main executable with a single command:

```bat
rc /nologo /fo src\z2z.res src\z2z.rc
cl /nologo /utf-8 /D_CRT_SECURE_NO_WARNINGS /EHsc /std:c++20 ^
   /I src /I third_party /I third_party\imgui /Fe:z2z_render.exe ^
   src\main.cpp src\compositor.cpp src\effect.cpp src\texture.cpp ^
   src\capture.cpp src\command.cpp src\ui.cpp src\image.cpp src\project.cpp ^
   src\output.cpp src\window_capture.cpp src\settings.cpp src\i18n.cpp src\audio.cpp ^
   src\updater.cpp src\text_source.cpp src\media_source.cpp ^
   src\browser_source.cpp src\browser_installer.cpp src\z2z.res ^
   third_party\imgui\imgui.cpp third_party\imgui\imgui_draw.cpp ^
   third_party\imgui\imgui_tables.cpp third_party\imgui\imgui_widgets.cpp ^
   third_party\imgui\imgui_impl_win32.cpp third_party\imgui\imgui_impl_dx11.cpp ^
   /link d3d11.lib dxgi.lib d3dcompiler.lib dxguid.lib user32.lib ^
   windowscodecs.lib ole32.lib comdlg32.lib shell32.lib gdi32.lib ^
   gdiplus.lib mfplat.lib mfreadwrite.lib mfuuid.lib winmm.lib winhttp.lib