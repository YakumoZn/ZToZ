# Z2z —— 原生 D3D11 实时合成/录制骨架

纯 Windows 原生 API（Win32 + D3D11 + WASAPI + FFmpeg 管道 + WIC），单条 `cl` 命令可编译。

## 已覆盖

- 统一 `Layer` + AE 式 3D 开关（`is_3d` / `anchor_to_world`，同时保存 2D 与 3D 变换）
- 多场景 `SceneCollection` + 场景级透视摄像机 + `.z2z` 工程（version 2，向后兼容 v1）
- Single2D / Group3D 分段合成（正交/透视矩阵切换，支持穿插）
- **AE 式空对象（Null）与父子级链接（Parenting）**：递归传递矩阵、防循环、绑定/解绑保持原地
- DXGI Desktop Duplication 桌面采集 + KeyedMutex 跨设备同步；PrintWindow 窗口采集
- Dear ImGui 工作台：顶部菜单栏 + 底部三栏 + 可拖拽分割条 + Settings 弹窗 + i18n（中/英 JSON）
- **视口 WYSIWYG**：点选、拖拽、选中高亮、空对象/3D 音频标记
- **撤销/重做（Ctrl+Z / Ctrl+Y）**：JSON 快照历史栈（30 步）
- **WASAPI 2D/3D 空间音频**：桌面回环 + 麦克风采集、等功率声像 + 距离衰减、实时电平表
- **FFmpeg 音画同步录制**：视频（rawvideo RGBA）+ 音频（f32le 命名管道 → AAC）双管道并发
- 截屏（WIC PNG）、工作区自动保存（`workspace.z2z`）、首次 `once.z2z` 资产迁移

## 构建（MSVC）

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
```

CMake：`CMakeLists.txt` 已含全部源与库。

## 发版目录（需随 .exe 一起分发）

- `lang/` — `zh-CN.json` / `en-US.json`（i18n）
- `assets/` — `z2z.ico`（图标）、`once.z2z`（默认展示场景）及引用图片

## 运行与操作

```bat
z2z_render.exe
```

ESC 退出。布局：

- **Scenes**：场景列表 + 新建（模态弹窗）/重命名/删除 + Save/Load `.z2z`
- **Layers**：`[Camera]` + 图层列表（3D/可见/↑↓×）+ `+ 添加`（桌面/窗口/图像/空对象/音频）
- **Controls**：开始/停止录制、截屏、打开录像路径、设置（竖排）
- **Properties**：名称/源/3D/父级 + 2D/3D 变换；音频图层显示设备/音量/静音/电平/空间参数

快捷键：`Delete` 删图层、`Ctrl+D` 复制、`Ctrl+S` 保存、`Ctrl+Z/Y` 撤销/重做。

## 依赖

- `ffmpeg.exe`（PATH 或 `C:\ffmpeg\bin\`）用于录制
- 中文字体 `C:\Windows\Fonts\msyh.ttc`（自动回退默认字体）

## 目录

- `src/` — `scene.h` `compositor.*` `effect.*` `texture.*` `capture.*` `command.*` `ui.*` `image.*` `project.*` `output.*` `window_capture.*` `settings.*` `i18n.*` `audio.*` `history.h` `gpu_sync.h`
- `lang/` — `zh-CN.json` / `en-US.json`
- `third_party/imgui/`、`third_party/nlohmann/json.hpp`

## 范围外（后续阶段）

- 推流（RTMP/SRT）、虚拟摄像头输出
- 音频输出（监听）、一般姿态 z=0 视线求交、逐像素深度遮挡
