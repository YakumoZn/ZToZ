# ZToZ (Z2z)

[![LINUX DO](https://img.shields.io/badge/LINUX%20DO-linux.do-blue)](https://linux.do)

[简体中文](README.md) | English

A lightweight real-time 2D/3D compositing, recording, and streaming tool for Windows.

Built with pure Win32 + D3D11 + Dear ImGui, with zero external DLL dependencies in the core executable (~2.1 MB) and no bundled Qt or CEF frameworks. The Browser Source runs as an optional on-demand subprocess. It pairs an OBS-style workflow with After Effects-style **3D layers, Null & camera parenting**, an **extensible effect stack**, and **3D spatial audio**.

![ZToZ Preview](https://i.ibb.co/W414Nzrq/cc6c5f0d25717098e853b8067377001f.png)

## Key Features

- **Seamless 2D / 3D Interleaving**  
  Toggle 3D on any layer at any time. Mix 2D screen-space layers and 3D perspective layers in depth order, with an independent 3D perspective camera per scene.
- **AE-Style Null Objects & Camera Parenting**  
  Add Null objects and build parent-child hierarchies for both layers and the main 3D camera. Objects stay in place when parenting or unparenting, and camera parenting stays synced across 3D rendering, viewport picking, and 3D spatial audio listener orientation.
- **Flexible Capture Sources (WGC, Zero-Injection Game Capture, Region & Camera)**  
  - **Window Capture**: Native `Windows.Graphics.Capture` GPU capture (60/144fps+) with client-area cropping, live cursor toggle, Win11 capture border hiding, auto-reconnection by executable/class/title, and GDI `PrintWindow` fallback.
  - **Game Capture**: Zero DLL injection, offering fullscreen auto-attach, specific window capture, and foreground hotkey capture (`F9`–`F12` / `Ctrl+Shift+G`), with automatic DXGI Desktop Duplication fallback for legacy exclusive-fullscreen titles.
  - **Region Capture**: Add via `Layers → + Add → Region Capture`, name the layer in the creation dialog, and drag-select any region across the virtual desktop. Handles multi-monitor coordinate mapping and reuses desktop capture with pixel Crop.
  - **Camera**: Powered by Windows Media Foundation (`IMFSourceReader`), persisted by device `symbolic_link` with deduplicated resolution/fps options and horizontal mirror support. Skips Z2z's own virtual camera by default when adding a new layer.
- **Extensible Component Effect Stack (GPU Filters)**  
  Unity-style searchable **+ Add Effect** workflow, scoped automatically by layer type with collapsible cards, bypass toggles, reordering, and modular handlers under `src/effects/`. Ships with in-place **pixel Crop (`px`)**, **YCbCr Chroma Key** (with presets and a cross-window **global screen eyedropper**), **Kawase Blur** (with edge lock), **Shape Mask** (rectangle, ellipse/circle, rounded rectangle, diamond with feather and invert), **Drop Shadow / Outer Glow**, and unified premultiplied-alpha layer Opacity.
- **2D / 3D Spatial Audio**  
  Native WASAPI capture for desktop audio and microphone with real-time L/R level meters. When 3D is enabled on an audio layer, the main camera acts as the listener—sound attenuates and pans dynamically based on distance and direction (attach an audio layer to a 3D Null for surround effects).
- **Native Recording, Virtual Camera & RTMP Streaming**  
  - **Local Recording**: Off-screen clean feed output (no UI panels), saved to the system Videos folder by default. Defaults to Windows Media Foundation encoding (H.264 hardware first with software fallback) and 192 kbps AAC in fragmented MP4 (fMP4), so footage captured before an unexpected exit usually remains playable. Includes a dedicated video bitrate control (2000–50000 kbps), pause/resume, and lossless PNG screenshots. An FFmpeg recording backend (NVENC / AMF / QSV) remains available under `Settings → Output`.
  - **Virtual Camera**: Hand-written x64/x86 DirectShow filters (`z2z_vcam64.dll` / `z2z_vcam32.dll`) running at up to 60 FPS for OBS, Bilibili Livehime, browsers, WeChat, Tencent Meeting, and more. Falls back to the standby screen when stopped or closed. One-time admin prompt for global registration; uninstall anytime in Settings.
  - **Native RTMP Streaming**: Stream directly to Bilibili, Twitch, YouTube, or any custom RTMP server without OBS. Supports hardware encoding, CBR / 2s GOP, and runs alongside recording and the virtual camera. The stream key is masked by default and saved locally in `config.json` (never inside `.z2z` project files).
- **Global Hotkeys, System Tray & Click Highlight**  
  - **Global Hotkeys**: Namespace-based registry (`core.*`) with name filtering, in-app and system conflict detection, per-item reset/clear, and `config.json` persistence that preserves unregistered IDs for future extensions.
  - **System Tray**: Dynamic status tooltip and right-click menu (show window, start/stop recording, start/stop streaming, quit), automatic icon rebuild after `explorer.exe` restarts, and optional minimize-to-tray on close (off by default).
  - **Mouse Click Highlight**: Polling-based (no global mouse hooks), toggled in Settings, drawing fading expanding rings for left/right/middle clicks mapped to visible 2D desktop and region layers.
- **OBS-Style Workflow**  
  - Sources: Desktop capture (DXGI Desktop Duplication), WGC window capture, game capture, region capture, camera, local images, solid color layers, text, media/video sources, nested scene compositions, and an optional **Browser Source** (standalone CEF 158 off-screen rendering with transparency, custom CSS, and audio capture).
  - Editing: Multi-scene switching, dockable multi-pane workspace, rounded card-style Settings UI, WYSIWYG viewport selection and dragging, right-click orbit camera, full undo/redo history, instant Chinese/English/Japanese UI switching, and a built-in update checker.
  - Projects: All settings and projects are plain-text JSON (`config.json` / `.z2z`), portable, backward-compatible with earlier projects, with automatic workspace saving on exit.

## Quick Start

1. Requires **Windows 10 (1903+) / Windows 11 x64** (hiding the WGC yellow capture border requires Windows 11).
2. Download the latest release zip from [Releases](https://github.com/YakumoZn/ZToZ/releases) and extract it (keep the executable alongside `z2z_vcam64.dll`, `z2z_vcam32.dll`, `lang/`, and `assets/`).
3. Double-click `z2z_render.exe` to run. Local recording and screenshots work out of the box, and first launch loads the built-in demo scene.
4. For **RTMP streaming** (or switching to the FFmpeg recording backend), configure or download `ffmpeg.exe` under `Settings → Output` (or add it to `PATH` / `C:\ffmpeg\bin\`).
5. To use the **Virtual Camera**, click **Start Virtual Camera** in the Controls panel and approve the one-time admin prompt; uninstall anytime under `Settings → Virtual Camera`.
6. To use **Browser Source**, add a Browser layer in the app and click **Download & Install Browser Module** (takes effect without restarting), or manually download it from [browser-cef158](https://github.com/YakumoZn/ZToZ/releases/tag/browser-cef158) and extract to `%LOCALAPPDATA%\z2z\browser\`.

### Common Controls

| Action | Description |
| :--- | :--- |
| Left-click / drag in preview | Select and move layers, Nulls, or 3D audio markers |
| Right-drag / scroll in preview | Orbit / zoom the current scene's 3D camera |
| `Ctrl + Z` / `Ctrl + Y` | Undo / Redo |
| `Ctrl + D` | Duplicate selected layer |
| `Ctrl + S` | Save `.z2z` project |
| `Delete` | Delete selected layer |
| `Ctrl + Alt + R` | Default global hotkey: start / stop recording (editable or clearable in Settings) |
| `Ctrl + Alt + P` | Default global hotkey: pause / resume recording |
| `Ctrl + Alt + S` | Default global hotkey: screenshot |
| `Ctrl + Alt + L` | Default global hotkey: start / stop streaming |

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
   src\image.cpp src\project.cpp src\output.cpp src\mf_recorder.cpp ^
   src\vcam_output.cpp src\streamer.cpp ^
   src\wgc_capture.cpp src\window_capture.cpp src\game_capture.cpp ^
   src\camera_source.cpp src\region_selector.cpp src\mouse_highlight.cpp ^
   src\hotkey_manager.cpp src\tray_icon.cpp ^
   src\settings.cpp src\i18n.cpp src\audio.cpp src\updater.cpp ^
   src\text_source.cpp src\media_source.cpp ^
   src\browser_source.cpp src\browser_installer.cpp src\z2z.res ^
   third_party\imgui\imgui.cpp third_party\imgui\imgui_draw.cpp ^
   third_party\imgui\imgui_tables.cpp third_party\imgui\imgui_widgets.cpp ^
   third_party\imgui\imgui_impl_win32.cpp third_party\imgui\imgui_impl_dx11.cpp ^
   /link d3d11.lib dxgi.lib d3dcompiler.lib dxguid.lib user32.lib ^
   windowscodecs.lib ole32.lib comdlg32.lib shell32.lib gdi32.lib ^
   winhttp.lib gdiplus.lib mf.lib mfplat.lib mfreadwrite.lib mfuuid.lib ^
   winmm.lib runtimeobject.lib dwmapi.lib mmdevapi.lib
```

To rebuild the dual-architecture virtual camera filters, run `vcam\build_vcam64.bat` and `vcam\build_vcam32.bat`, then copy `z2z_vcam64.dll` and `z2z_vcam32.dll` next to `z2z_render.exe`.