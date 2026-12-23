# ZToZ (Z2z)

[![LINUX DO](https://img.shields.io/badge/LINUX%20DO-linux.do-blue)](https://linux.do)

简体中文 | [English](README_en.md)

一个轻量的 Windows 实时 2D/3D 合成、录屏与推流工具。

用纯 Win32 + D3D11 + Dear ImGui 编写，主程序本体零外部 DLL 依赖（约 2.1 MB），不内置 Qt、CEF 等重型框架；浏览器源作为独立子进程按需安装。采用 OBS 式工作流，同时支持 After Effects 风格的 **3D 图层、空对象与摄像机父子级**、**可扩展效果栈** 与 **3D 空间音频**。

![ZToZ Preview](https://i.ibb.co/W414Nzrq/cc6c5f0d25717098e853b8067377001f.png)

## 主要功能

- **2D / 3D 自由穿插**  
  每个图层都可以开关 3D 属性，支持 2D 屏幕层与 3D 透视层前后穿插叠加，每个场景自带独立的 3D 透视摄像机。
- **AE 式空对象与父子级链接（支持主摄像机）**  
  支持添加空对象（Null）并建立图层与主摄像机的父子关系，绑定/解绑时保持原地不动；主摄像机父级同时联动 3D 渲染视角、视口拾取与 3D 空间音频听众朝向。
- **多种采集源（WGC、零注入游戏采集、区域采集与摄像头）**  
  - **窗口采集**：默认采用 Windows 原生 `Windows.Graphics.Capture` GPU 采集（60 / 144fps+、仅客户区裁剪、光标热切换、Win11 隐藏黄色边框、按进程/窗口类/标题自动重连），保留 GDI `PrintWindow` 作为兼容回退。
  - **游戏采集**：零 DLL 注入，支持全屏自动吸附、指定窗口与快捷键（`F9`~`F12` / `Ctrl+Shift+G`）抓前台三种模式；老式独占全屏自动回退至对应显示器的 DXGI 桌面采集。
  - **区域采集**：通过 `图层 → + 添加 → 框选区域` 打开新建弹窗并框选虚拟桌面任意区域，支持多显示器坐标换算，底层复用桌面采集与像素裁剪效果。
  - **摄像头**：基于 Windows Media Foundation（`IMFSourceReader`），按设备 `symbolic_link` 持久化重连，自动去重分辨率/帧率选项，支持水平镜像，新建时默认避开 Z2z 自身虚拟摄像机。
- **组件式可扩展效果栈（GPU 滤镜）**  
  类似 Unity 的可搜索「+ 添加效果」工作流，按图层类型自动隔离，支持折叠、开关旁路与排序，底层按独立效果模块解耦（`src/effects/`）。内置**像素级原地裁剪（px）**、**YCbCr 色度键抠像（含绿/蓝/品红预设与跨窗口全局屏幕吸管）**、**平滑模糊（支持锁边不渗黑）**、**形状遮罩（矩形 / 椭圆 / 圆角矩形 / 菱形，支持羽化与反选）**、**投影 / 外发光**，以及统一预乘 Alpha 的图层不透明度。
- **2D / 3D 空间音频**  
  基于原生 WASAPI 采集桌面音频与麦克风，带实时 L/R 电平表。开启音频图层的 3D 开关后，主摄像机作为听众，声音根据声源相对摄像机的距离和左右方位实时衰减、平移（挂在 3D 空对象上即可做环绕音效）。
- **原生录屏、虚拟摄像机与 RTMP 推流**  
  - **本地录屏**：离屏净画面输出（不含 UI 面板），默认保存至系统「视频」目录。默认使用 Windows 原生 Media Foundation 编码（H.264 硬件编码优先、失败回退软编）与 192 kbps AAC 音频，输出分片 MP4（fMP4），异常退出时通常可保留已录片段；支持独立视频码率（2000–50000 kbps）、暂停/继续与无损 PNG 截屏。`设置 → 输出` 中另保留 FFmpeg 录屏后端（支持 NVENC / AMF / QSV）。
  - **虚拟摄像机**：自带 x64 / x86 双位宽 DirectShow 驱动（`z2z_vcam64.dll` / `z2z_vcam32.dll`），最高 60 FPS，可直接输出给 OBS、哔哩哔哩直播姬、浏览器、微信、腾讯会议等，停止或退出后自动切回待机画面；首次使用完成一次管理员授权即可全局注册，设置页可随时卸载。
  - **原生 RTMP 推流**：无需中转 OBS，支持哔哩哔哩、Twitch、YouTube 与自定义 RTMP 地址，支持硬件编码与恒定码率 / 2s 关键帧，可与录屏、虚拟摄像机三路并行；推流码默认掩码显示并仅存于本机 `config.json`（不会写入 `.z2z` 工程）。
- **全局热键、系统托盘与点击高亮**  
  - **全局热键**：基于命名空间注册表（`core.*`），支持按名称筛选、应用内与系统级冲突检测、单项恢复默认与清除，键位保存于 `config.json` 并保留未注册 ID 供后续扩展复用。
  - **系统托盘**：托盘悬停显示当前状态，右键提供显示主窗口、开始/停止录制、开始/停止推流与退出菜单；支持 `explorer.exe` 重启后重建图标，以及可选的关闭时最小化到托盘（默认关闭）。
  - **鼠标点击高亮**：轮询采集（无全局鼠标钩子），可在设置中开关，左/右/中键点击时在画面对应位置绘制淡出扩散圆环，适配桌面采集与区域采集 2D 图层。
- **OBS 风格工作流**  
  - 图层源：桌面采集（DXGI Desktop Duplication）、WGC 窗口采集、游戏采集、区域采集、摄像头、本地图片、纯色图层、文本、媒体/视频源、场景嵌套合成，以及可选的**浏览器源**（独立 CEF 158 离屏渲染，支持透明底、自定义 CSS 与音频捕获）。
  - 编辑：多场景切换、自由停靠（Docking）多面板工作区、圆角卡片式设置界面、所见即所得的视口点选与拖拽、右键轨道旋转摄像机、完整操作历史撤销/重做、中 / 英 / 日三语即时切换与内置更新检测。
  - 工程：配置与工程均为纯文本 JSON（`config.json` / `.z2z`），绿色便携，向下兼容旧版工程，退出自动保存当前工作区。

## 快速上手

1. 运行环境要求 **Windows 10 (1903+) / Windows 11 x64**（隐藏 WGC 黄色采集边框需 Windows 11）。
2. 前往 [Releases](https://github.com/YakumoZn/ZToZ/releases) 下载最新版本压缩包并解压（确保可执行文件与 `z2z_vcam64.dll`、`z2z_vcam32.dll`、`lang/`、`assets/` 在同一目录下）。
3. 双击 `z2z_render.exe` 运行，本地录屏与截屏可直接开用；首次启动会自动载入内置默认展示场景。
4. 如需使用 **RTMP 推流**（或在设置中切回 FFmpeg 录屏后端），请在 `设置 → 输出` 中配置或下载 `ffmpeg.exe`（也可加入系统 `PATH` 或放在 `C:\ffmpeg\bin\`）。
5. 如需使用**虚拟摄像机**，点击控制面板「启动虚拟摄像机」，首次按提示完成一次管理员授权即可；卸载入口位于 `设置 → 虚拟摄像机`。
6. 如需使用**浏览器源**，在软件内添加浏览器图层后点击「下载并安装浏览器模块」即可（免重启生效）；也可手动从 [browser-cef158](https://github.com/YakumoZn/ZToZ/releases/tag/browser-cef158) 下载解压至 `%LOCALAPPDATA%\z2z\browser\`。

### 常用操作

| 操作 | 说明 |
| :--- | :--- |
| 预览区左键点击 / 拖动 | 选中并移动图层、空对象或 3D 音频标记 |
| 预览区右键拖动 / 滚轮 | 旋转 / 缩放当前场景的 3D 摄像机 |
| `Ctrl + Z` / `Ctrl + Y` | 撤销 / 重做 |
| `Ctrl + D` | 复制当前选中图层 |
| `Ctrl + S` | 保存 `.z2z` 工程 |
| `Delete` | 删除当前选中图层 |
| `Ctrl + Alt + R` | 默认全局热键：开始 / 停止录制（可在设置中修改或清空） |
| `Ctrl + Alt + P` | 默认全局热键：暂停 / 继续录制 |
| `Ctrl + Alt + S` | 默认全局热键：截屏 |
| `Ctrl + Alt + L` | 默认全局热键：开始 / 停止推流 |

## 从源码构建

需要 Windows 10/11、**Windows 11 SDK (`10.0.22000.0` 及以上，推荐 `10.0.22621.0`)** 与 MSVC（Visual Studio 2022 开发者命令行）。

直接运行仓库根目录下的 `build_main.bat` 构建主程序，或使用下面命令手动编译：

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

如需重新编译双位宽虚拟摄像机驱动，分别运行 `vcam\build_vcam64.bat` 与 `vcam\build_vcam32.bat`，并将生成的 `z2z_vcam64.dll`、`z2z_vcam32.dll` 放到 `z2z_render.exe` 同级目录。