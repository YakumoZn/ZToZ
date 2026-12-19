# ZToZ (Z2z)

一个主打轻量化的 Windows 实时 2D/3D 合成与录屏工具。

用纯 Win32 + D3D11 + Dear ImGui 写成，不带 Qt、CEF 这类重型框架。核心想法很简单：在像 OBS 一样轻量录屏的同时，直接把 After Effects 那套 **3D 图层、空对象父子级** 和 **3D 空间音频** 搬进实时合成里。

![ZToZ Preview](https://i.ibb.co/xq6Ddpdv/Z2zpp.png)

## 主要功能

- **2D / 3D 自由穿插**  
  每个图层都可以随时开关 3D 属性，支持 2D 屏幕层与 3D 透视层前后穿插叠加，每个场景自带独立的 3D 透视摄像机。
- **AE 式空对象与父子级链接**  
  支持添加空对象（Null）并建立图层父子关系，绑定/解绑时图层保持原地不动，方便把多个画面或音频绑在一起联动旋转。
- **2D / 3D 空间音频**  
  基于原生 WASAPI 采集桌面音频与麦克风，带实时 L/R 电平表。开启音频图层的 3D 开关后，主摄像机就是听众——声音会根据声源相对摄像机的距离和左右方位实时衰减、平移（挂在 3D 空对象上就能直接做环绕音效）。
- **OBS 风格工作流**  
  - 采集：桌面采集（DXGI Desktop Duplication）、单窗口采集、本地图片导入。
  - 录制：离屏净画面输出（不带任何 UI 面板），支持录制暂停/继续、硬件编码（NVENC / AMF / QSV）与无损 PNG 截屏。
  - 编辑：多场景切换、所见即所得的视口点选与拖拽、右键轨道旋转摄像机、可自由拉伸的面板布局、30 步撤销/重做、中英文即时切换。
  - 工程：全部配置与工程均为纯文本 JSON（`config.json` / `.z2z`），绿色便携，退出自动保存当前工作区。

## 快速上手

1. 前往 [Releases](https://github.com/YakumoZn/ZToZ/releases) 下载最新版本压缩包并解压（确保可执行文件与 `lang/`、`assets/` 在同一目录下）。
2. 如需录屏，请确保本机已安装 `ffmpeg.exe`（加入系统 `PATH` 或放在 `C:\ffmpeg\bin\`）。
3. 双击运行即可，首次启动会自动载入内置的默认展示场景。

### 常用操作

| 操作 | 说明 |
| :--- | :--- |
| 预览区左键点击 / 拖动 | 选中并移动图层、空对象或 3D 音频标记 |
| 预览区右键拖动 / 滚轮 | 旋转 / 缩放当前场景的 3D 摄像机 |
| `Ctrl + Z` / `Ctrl + Y` | 撤销 / 重做 |
| `Ctrl + D` | 复制当前选中图层 |
| `Ctrl + S` | 保存 `.z2z` 工程 |
| `Delete` | 删除当前选中图层 |

## 从源码构建

需要 Windows 10/11 与 MSVC（Visual Studio 2022 开发者命令行），一条命令即可完成编译：

```bat
rc /nologo /fo src\z2z.res src\z2z.rc
cl /nologo /utf-8 /D_CRT_SECURE_NO_WARNINGS /EHsc /std:c++20 ^
   /I src /I third_party /I third_party\imgui /Fe:z2z_render.exe ^
   src\main.cpp src\compositor.cpp src\effect.cpp src\texture.cpp ^
   src\capture.cpp src\command.cpp src\ui.cpp src\image.cpp src\project.cpp ^
   src\output.cpp src\window_capture.cpp src\settings.cpp src\i18n.cpp src\audio.cpp ^
   src\updater.cpp src\z2z.res ^
   third_party\imgui\imgui.cpp third_party\imgui\imgui_draw.cpp ^
   third_party\imgui\imgui_tables.cpp third_party\imgui\imgui_widgets.cpp ^
   third_party\imgui\imgui_impl_win32.cpp third_party\imgui\imgui_impl_dx11.cpp ^
   /link d3d11.lib dxgi.lib d3dcompiler.lib dxguid.lib user32.lib ^
   windowscodecs.lib ole32.lib comdlg32.lib shell32.lib gdi32.lib winhttp.lib
