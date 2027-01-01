# ZToZ (Z2z)

[![LINUX DO](https://img.shields.io/badge/LINUX%20DO-linux.do-blue)](https://linux.do)

[简体中文](README.md) | English

A lightweight real-time 2D/3D compositing, recording, and streaming tool for Windows.

Think of it as **AE × OBS**.  
While delivering OBS-style lightweight recording and streaming, it brings After Effects-style **3D layers, Null & camera parenting**, a Unity-style **extensible component/effect stack**, **3D spatial audio**, and a **native C ABI plugin ecosystem** into a single real-time workspace.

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
- **Extensible Component Effect Stack (GPU Filters & Plugin Components)**  
  Unity-style searchable **+ Add Effect** workflow, scoped automatically by layer type with collapsible cards, bypass toggles, reordering, and single-click/double-click direct numeric input on sliders. Ships with in-place **pixel Crop (`px`)**, **YCbCr Chroma Key** (with presets and a cross-window **global screen eyedropper**), **Smooth / Kawase Blur** (with edge lock), **Rounded Corners & Border**, **Shape Mask** (rectangle, ellipse/circle, rounded rectangle, diamond with feather and invert), **Drop Shadow / Outer Glow**, and unified premultiplied-alpha layer Opacity.
- **Native C ABI Plugin Ecosystem (New in v0.5.0)**  
  - **Directory Isolation & Crash Sandbox**: Plugins live in self-contained folders under `plugins/<plugin_name>/` (`manifest.json` + plugin DLL) so private dependencies never pollute the core directory. All plugin callbacks are wrapped in SEH crash isolation, with `--safe-mode` startup and a `Settings → Plugins` manager.
  - **Four Extension Points**: **Unity-style Layer Components** (`on_tick` runtime transform overlays without mutating base values, managed HLSL filters, audio DSP), **OBS-style Custom Sources** (BGRA video + PCM audio), **Tools & top-bar menus**, and dockable panels under `View → Extensions`. Projects referencing missing plugins stay crash-free and preserve their original JSON parameters losslessly on save.
  - **Bundled Official Plugin**: Official releases ship with the standalone open-source [**Bilibili Live**](https://github.com/YakumoZn/ZToZ-Bilibili-Live) plugin (QR login with DPAPI-encrypted credentials, title/category editing, 60024/60043 face-verification QR handling, session-only RTMP injection, and stop-stream sync). Disable it in `Settings → Plugins` or delete `plugins/bilibili_live/` anytime if not needed.
- **2D / 3D Spatial Audio & Audio Effects**  
  Native WASAPI capture for desktop audio and microphone with real-time L/R level meters, 3-bus mixing, ducking, and built-in **Gain / Noise Gate / Compressor** audio effects. When 3D is enabled on an audio layer, the main camera acts as the listener—sound attenuates and pans dynamically based on distance and direction.
- **Native Recording, Replay Buffer, Virtual Camera & RTMP Streaming**  
  - **Local Recording & Replay Buffer**: Off-screen clean feed output (no UI panels), saved to the system Videos folder by default. Defaults to Windows Media Foundation encoding (H.264 hardware first with software fallback) and 192 kbps AAC in fragmented MP4 (fMP4), so footage captured before an unexpected exit usually remains playable. Includes custom video bitrate, pause/resume, instant replay buffer, and lossless PNG screenshots. An FFmpeg recording backend (NVENC / AMF / QSV) remains available under `Settings → Output`.
  - **Virtual Camera**: Hand-written x64/x86 DirectShow filters (`z2z_vcam64.dll` / `z2z_vcam32.dll`) running at up to 60 FPS for OBS, Bilibili Livehime, browsers, WeChat, Tencent Meeting, and more. Falls back to the standby screen when stopped or closed. One-time admin prompt for global registration; uninstall anytime in Settings.
  - **Native RTMP Streaming**: Stream directly to Bilibili, Twitch, YouTube, or any custom RTMP server without OBS. Supports hardware encoding, CBR / 2s GOP, and runs alongside recording and the virtual camera. The stream key is masked by default and saved locally in `config.json` (never inside `.z2z` project files).
- **Global Hotkeys, System Tray, Click Highlight & Auto-Updater**  
  - **Global Hotkeys & System Tray**: Namespace-based registry with search filtering, conflict detection, and per-item reset; dynamic tray status tooltip/menu with optional minimize-to-tray on close.
  - **Mouse Click Highlight**: Polling-based (no global mouse hooks), toggled in Settings, drawing fading expanding rings for left/right/middle clicks mapped to visible 2D desktop and region layers.
  - **In-App Auto-Updater**: Check for updates in-app and choose either **one-click automatic download & install** (with GitHub API 403 redirect fallback, optional mirror prefix, SHA256 verification, and rollback that preserves configs, projects, and plugin auth) or **manual download** from GitHub Releases.
- **OBS-Style Workflow**  
  - Sources: Desktop capture (DXGI Desktop Duplication), WGC window capture, game capture, region capture, camera, local images, solid color layers, text, media/video sources, nested scene compositions, custom plugin sources, and an optional **Browser Source** (standalone CEF 158 off-screen rendering with transparency, custom CSS, and audio capture).
  - Editing: Multi-scene switching, dockable multi-pane workspace, rounded card-style Settings UI, WYSIWYG viewport selection/snapping/scaling, right-click orbit camera, full undo/redo history, instant Chinese/English/Japanese UI switching, and portable plain-text JSON configs/projects (`config.json` / `.z2z`).

## Quick Start

1. Requires **Windows 10 (1903+) / Windows 11 x64** (hiding the WGC yellow capture border requires Windows 11).
2. Download the latest release zip (e.g., `ZToZ-v0.5.0-win64.zip`) from [Releases](https://github.com/YakumoZn/ZToZ/releases) and extract it (keep `z2z_render.exe` alongside `lang/`, `plugins/`, `z2z_vcam64.dll`, `z2z_vcam32.dll`, and `assets/`).
3. Double-click `z2z_render.exe` to run. Local recording, replay buffer, and screenshots work out of the box, and first launch loads the built-in demo scene.
4. For **RTMP streaming** (or switching to the FFmpeg recording backend), configure or download `ffmpeg.exe` under `Settings → Output` (or add it to `PATH` / `C:\ffmpeg\bin\`).
5. To use the **Virtual Camera**, click **Start Virtual Camera** in the Controls panel and approve the one-time admin prompt; uninstall anytime under `Settings → Virtual Camera`.
6. To use **Browser Source**, add a Browser layer in the app and click **Download & Install Browser Module** (takes effect without restarting), or manually download it from [browser-cef158](https://github.com/YakumoZn/ZToZ/releases/tag/browser-cef158) and extract to `%LOCALAPPDATA%\z2z\browser\`.
7. To use **Bilibili one-click streaming**, click `Bilibili直播` on the top menu bar to sign in via QR code (disable it in `Settings → Plugins` or delete `plugins/bilibili_live/` if not needed). Future updates can be installed automatically or downloaded manually from `Settings → General`.

### Common Controls

| Action | Description |
| :--- | :--- |
| Left-click / drag in preview | Select, move, and scale layers, Nulls, or 3D audio markers |
| Right-drag / scroll in preview | Orbit / zoom the current scene's 3D camera |
| Click / double-click on any slider | Type an exact value in place (`Enter` to confirm, `Esc` to cancel) |
| `Ctrl + Z` / `Ctrl + Y` | Undo / Redo |
| `Ctrl + D` | Duplicate selected layer |
| `Ctrl + S` | Save `.z2z` project |
| `Delete` | Delete selected layer |
| `Ctrl + Alt + R` | Default global hotkey: start / stop recording (editable or clearable in Settings) |
| `Ctrl + Alt + P` | Default global hotkey: pause / resume recording |
| `Ctrl + Alt + S` | Default global hotkey: screenshot |
| `Ctrl + Alt + L` | Default global hotkey: start / stop streaming |

## Plugin Development

ZToZ provides a zero-dependency pure C ABI SDK (single header `src/plugin_api.h`), compatible with C, C++, Rust, or any language targeting C ABI.

- **Quick Start & Samples** (Tools/Panels, Unity-style Components, OBS-style Custom Sources): see [`plugin_sdk/README.md`](plugin_sdk/README.md)
- **Full C ABI v1 Reference**: see [`docs/PLUGIN_API.md`](docs/PLUGIN_API.md)
- **Bilibili-Live**: [`YakumoZn/ZToZ-Bilibili-Live`](https://github.com/YakumoZn/ZToZ-Bilibili-Live)

## Building from Source

Requires Windows 10/11, **Windows 11 SDK (`10.0.22000.0` or newer; `10.0.22621.0` recommended)**, and MSVC (Visual Studio 2022 Developer Command Prompt).

Run the build scripts from the repository root:

```bat
:: Build main executable z2z_render.exe (/MT static linking, zero external DLL dependencies)
build_main.bat

:: Run integrity and multi-language key parity checks
build_all.bat --check
```