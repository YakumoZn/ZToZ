# ZToZ 原生插件 C ABI（v0.5.0 / API v1）

面向外部插件开发者的公开接口文档。当前版本：**ZToZ v0.5.0 / API v1**。

## 入口

- 头文件：[`src/plugin_api.h`](../src/plugin_api.h)
- SDK 指南：[`plugin_sdk/README.md`](../plugin_sdk/README.md)
- 三个纯 C 样板：
  - [`hello_tool`](../plugin_sdk/samples/hello_tool/)：最小插件
  - [`orbit_motion`](../plugin_sdk/samples/orbit_motion/)：图层组件
  - [`custom_source`](../plugin_sdk/samples/custom_source/)：自定义源
- 官方实战插件参考：[YakumoZn/ZToZ-Bilibili-Live](https://github.com/YakumoZn/ZToZ-Bilibili-Live)

## 1. ABI 规则与线程模型

### 1.1 ABI 规则

- `Z2Z_PLUGIN_API_VERSION` 当前为 **1**；导出符号固定为 `z2z_plugin_query`、`z2z_plugin_init`、`z2z_plugin_shutdown`。
- 所有公开结构体前两个字段固定为 `uint32_t struct_size` 与 `uint32_t api_version`。
- 调用方把 `struct_size` 设为自己编译时的结构体大小；接收方按 `struct_size` 只访问已确认存在的字段。
- 追加字段保持版本号不变并依赖 `struct_size` 兼容；删除、改类型、改顺序或改语义必须提升 `Z2Z_PLUGIN_API_VERSION`。
- 纯 C 边界：禁止跨 DLL 传递 `std::string`、`std::vector` 等 C++ STL 对象，也禁止暴露 `ImGuiContext*`。插件与宿主各自使用 `/MT` 独立 CRT 堆。
- 插件应在 `z2z_plugin_init` 中完成菜单、面板、事件和热键注册；回调内不得阻塞、启动长消息循环或发起同步网络 IO。
- 插件不得直接调用宿主内部 C++ 符号。私有依赖 DLL 放在 `plugins\<插件id>\` 内，由宿主按 DLL 搜索目录隔离加载，不污染 ZToZ 根目录。

### 1.2 宿主 → 插件

- 所有插件生命周期入口、菜单回调、面板渲染回调、事件回调、`on_tick`、`on_audio` 和确认框回调，均由宿主在**主线程**发起。
- 回调内不得阻塞或发起同步网络 IO；耗时工作应放到插件后台线程，并通过锁保护队列把结果送回主线程。
- 宿主会对主线程回调做异常隔离；C++ 插件的异常安全要求见第 3 节。

### 1.3 插件 → 宿主

- 除明确标注线程安全的 `source_submit_video` / `source_submit_audio` 外，`Z2zHostApi` 与 `Z2zUiApi` 的其余接口均须在**宿主主线程**调用。
- 若插件使用后台工作线程，建议把结果写入锁保护队列，在面板渲染回调、事件回调或 `on_tick` 中回到主线程调用宿主 API。
- 后台线程不得直接调用 `log`、`start_stream`、`show_confirm_dialog`、`start_recording` 等宿主 API。

## 2. 目录与 manifest

```text
plugins\<subdir>\manifest.json
plugins\<subdir>\<entry>.dll
plugins\<subdir>\<private runtime dll / config / assets>
```

路径相对 `z2z_render.exe` 同级目录。

宿主只扫描 `plugins\` 下一层子目录；没有 `manifest.json` 的目录自动跳过，`plugins\` 不存在时静默跳过。

`manifest.json` 字段：

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `id` | string | 唯一 ID，建议反向域名；仅允许字母、数字、`.`、`_`、`-` |
| `name` | string | 顶栏菜单一级标题与设置页显示名 |
| `version` | string | 插件版本 |
| `author` | string | 作者 |
| `description` | string | 简介（设置页提示） |
| `entry` | string | 插件目录内的 `.dll` 文件名；禁止路径分隔符与 `..` |
| `api_version` | integer | 必须等于 `Z2Z_PLUGIN_API_VERSION`（当前 1） |
| `top_menu` | bool | 可选，默认 `false`；只有为 `true` 才允许注册顶栏插件菜单 |

插件 `Z2zPluginInfo.id` 必须与 manifest 的 `id` 一致。目录、manifest、DLL 通过 `LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)` 隔离加载，插件私有 DLL 可直接放在插件目录内解析。

## 3. 导出入口

```c
Z2Z_PLUGIN_EXPORT const Z2zPluginInfo* Z2Z_CALL z2z_plugin_query(void);
Z2Z_PLUGIN_EXPORT int Z2Z_CALL z2z_plugin_init(const Z2zHostApi* host);
Z2Z_PLUGIN_EXPORT void Z2Z_CALL z2z_plugin_shutdown(void);
```

- `z2z_plugin_query` 返回静态描述；`Z2zPluginInfo` 字段按声明顺序为：`struct_size`、`api_version`、`id`、`name`、`version`、`author`、`description`、`caps`。宿主读取 `struct_size`、`api_version`、`id` 等字段。
- 宿主传入 `z2z_plugin_init` 的回调表必须满足 `host->api_version == Z2Z_PLUGIN_API_VERSION` 且 `host->struct_size >= sizeof(Z2zHostApi)`；不满足时不得使用回调表。
- `z2z_plugin_shutdown` 在进程退出、D3D11 设备销毁之前逆序调用。
- 宿主对导出函数和主线程回调做 SEH 包装；硬件异常会把该插件标记为 `Faulted` 并停用其后续回调，不影响主程序与录屏。
- **C++ 插件铁律**：SEH 隔离只覆盖宿主主线程中的插件回调，**不得让 C++ 异常跨越 `/MT` DLL 边界逃逸**。自建工作线程必须在线程入口使用顶层 `try/catch` 兜底；插件必须在 `APP_CLOSING`、`z2z_plugin_shutdown` 或组件/源的 `destroy` 中可靠停止并 `join` 所有工作线程，确认线程不再引用宿主对象后才能返回。

## 4. 运行状态

`Z2zRuntimeState` 的 `struct_size` / `api_version` 由调用方填写。字段按头文件声明顺序如下：

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `struct_size` | `uint32_t` | 调用方填写结构体大小 |
| `api_version` | `uint32_t` | `Z2Z_PLUGIN_API_VERSION` |
| `app_version` | `const char*` | 宿主版本字符串，例如 `0.5.0` |
| `canvas_width` / `canvas_height` | `uint32_t` | 当前画布尺寸 |
| `canvas_fps` | `uint32_t` | 当前画布帧率 |
| `scene_count` | `uint32_t` | 场景数量 |
| `recording` | `uint32_t` | 录制状态 |
| `streaming` | `uint32_t` | 推流状态 |
| `virtual_camera` | `uint32_t` | 虚拟摄像机状态 |
| `multi_track_audio` | `uint32_t` | 多音轨录制开关 |
| `active_scene_id` | `uint32_t` | 当前场景 ID |
| `active_scene` | `char[128]` | 当前场景名（UTF-8） |

```text
recording: 0=idle, 1=recording, 2=paused
streaming: 0=idle, 1=connecting, 2=live, 3=error
virtual_camera: 0=stopped, 1=running
multi_track_audio: 0=off, 1=on
```

## 5. 宿主回调表

`Z2zHostApi` 前两个字段固定为 `struct_size` / `api_version`。下表按头文件中的**声明顺序**列出 26 个回调，最后一个是 `show_confirm_dialog`：

| # | 回调签名 | 说明 |
| --- | --- | --- |
| 1 | `void (Z2Z_CALL *log_message)(int level, const char* tag, const char* utf8_msg)` | **兼容保留**；旧日志入口，推荐使用 `log` |
| 2 | `int (Z2Z_CALL *get_runtime_state)(Z2zRuntimeState* out_state)` | 只读运行状态；按 `out_state->struct_size` 写入 |
| 3 | `int (Z2Z_CALL *register_hotkey_action)(const char* action_id, const char* display_name, Z2zActionCallback cb, void* user_data)` | 注册 `plugin.<插件id>.*` 热键动作；绑定的热键在设置「热键」页配置 |
| 4 | `int (Z2Z_CALL *set_stream_session_target)(const char* rtmp_url, const char* rtmp_key)` | **只写**本次会话推流地址与密钥 |
| 5 | `int (Z2Z_CALL *request_stream_control)(int start)` | **兼容保留**；旧推流启停接口，推荐使用 `start_stream` / `stop_stream` |
| 6 | `void* (Z2Z_CALL *get_main_hwnd)(void)` | 主窗口 `HWND`（以 `void*` 返回，原生窗口逃生舱） |
| 7 | `int (Z2Z_CALL *get_plugin_dir)(const char* plugin_id, char* out_utf8, size_t cap)` | 返回插件自身目录的 UTF-8 路径 |
| 8 | `int (Z2Z_CALL *log)(int level, const char* tag, const char* utf8_msg)` | 写入宿主诊断日志；统一脱敏、落盘与控制台输出 |
| 9 | `int (Z2Z_CALL *start_stream)(void)` | 请求启动当前推流 |
| 10 | `int (Z2Z_CALL *stop_stream)(void)` | 请求停止当前推流 |
| 11 | `int (Z2Z_CALL *start_recording)(void)` | 请求开始录制 |
| 12 | `int (Z2Z_CALL *stop_recording)(void)` | 请求停止录制 |
| 13 | `int (Z2Z_CALL *switch_scene)(const char* utf8_name)` | 按 UTF-8 场景名请求切换 |
| 14 | `int (Z2Z_CALL *register_event_listener)(uint32_t event_mask, Z2zEventCallback cb, void* user_data)` | 订阅核心事件 |
| 15 | `int (Z2Z_CALL *register_menu_item)(const Z2zMenuItemDesc* desc)` | 注册「工具」或顶栏插件菜单项/分隔线 |
| 16 | `int (Z2Z_CALL *register_panel)(const Z2zPanelDesc* desc)` | 注册可停靠扩展面板或非停靠弹窗 |
| 17 | `int (Z2Z_CALL *open_panel)(const char* panel_id)` | 打开当前插件注册的面板 |
| 18 | `int (Z2Z_CALL *close_panel)(const char* panel_id)` | 关闭当前插件注册的面板 |
| 19 | `int (Z2Z_CALL *register_component)(const Z2zComponentDesc* desc)` | 注册图层/摄像机组件的运行时变换、托管 HLSL 与音频 DSP |
| 20 | `int (Z2Z_CALL *register_source)(const Z2zSourceDesc* desc)` | 注册自定义源（VIDEO/AUDIO），提供 create/destroy/on_props_changed/on_tick |
| 21 | `int (Z2Z_CALL *source_submit_video)(void* source_handle, const uint8_t* bgra_pixels, int width, int height, int stride_bytes)` | **线程安全**；提交 BGRA8 帧，宿主校验尺寸/stride 并双缓冲上传动态纹理 |
| 22 | `int (Z2Z_CALL *source_submit_audio)(void* source_handle, const float* stereo_pcm, int frames, int sample_rate)` | **线程安全**；提交交错立体声 float32，宿主有限化、重采样到 48 kHz 并写入有界环形缓冲 |
| 23 | `int (Z2Z_CALL *update_menu_item)(const char* item_id, const char* new_label, int enabled)` | 动态更新当前插件菜单项文案/启用态；`new_label==NULL` 保持文案，`enabled<0` 保持状态 |
| 24 | `int (Z2Z_CALL *open_url)(const char* utf8_url)` | 仅接受 `http://` / `https://`，用默认浏览器打开 |
| 25 | `int (Z2Z_CALL *set_clipboard_text)(const char* utf8_text)` | UTF-8 转 UTF-16 并写入 `CF_UNICODETEXT` |
| 26 | `int (Z2Z_CALL *show_confirm_dialog)(const char* title, const char* message, const char* ok_label, const char* cancel_label, Z2zConfirmCallback cb, void* user_data)` | 请求宿主展示原生确认模态弹窗；调用立即返回，结果通过回调通知。完整签名见 13.4 |

返回值约定：`Z2Z_PLUGIN_OK`（0）成功，负值为错误；`Z2Z_PLUGIN_UNSUPPORTED` 表示当前宿主/ manifest 不允许该能力。

## 6. 安全边界

- `set_stream_session_target` 是**只写**接口：`Z2zHostApi` 不提供读取本机持久化 `rtmp_key` 的函数，也不允许插件从状态结构或配置回读。
- 会话目标只保存在宿主内存中，用于后续本次会话的推流启动；插件 API 不把它写回 `config.json`。
- 插件日志由宿主统一执行脱敏（推流码替换、RTMP URL 末段掩码）；插件不得自行拼接或打印密钥。
- 宿主不提供读取 `config.json` 中 `rtmp_key` 的 API；设置页里既有密钥仍按宿主既有规则保护。
- 私有 DLL 必须留在插件目录内，不允许修改宿主目录或依赖非系统 DLL 进入根目录。

## 7. 事件

```c
#define Z2Z_EVENT_SCENE_CHANGED     (1u << 0)
#define Z2Z_EVENT_RECORDING_CHANGED (1u << 1)
#define Z2Z_EVENT_STREAMING_CHANGED (1u << 2)
#define Z2Z_EVENT_APP_CLOSING       (1u << 3)
```

回调签名：`void (Z2Z_CALL *Z2zEventCallback)(void* user_data, uint32_t event_type)`。
场景名等详情在回调中调用 `host->get_runtime_state` 获取。`APP_CLOSING` 在退出流程最开始广播，先于插件 UI 纹理释放和 `z2z_plugin_shutdown`。

## 8. 菜单

`Z2zMenuItemDesc` 字段：`struct_size`、`api_version`、`id`、`label`、`location`、`flags`、`callback`、`user_data`。

- `location`：`Z2Z_MENU_TOOLS`（宿主「工具」菜单，位于「视图」与「帮助」之间）或 `Z2Z_MENU_TOP_BAR`。
- `Z2Z_MENU_TOP_BAR` 要求 manifest `"top_menu": true`；宿主按加载顺序在「帮助」右侧为每个插件渲染一个以 manifest `name` 为标题的一级菜单。
- 同一插件可注册多个顶栏子项及分隔线；分隔线使用 `Z2Z_MENU_ITEM_SEPARATOR`，此时 `label`/`callback` 可为空。
- 菜单点击回调签名：`void (Z2Z_CALL *Z2zMenuCallback)(void* user_data, const char* item_id)`。回调内可直接调用 `open_panel` 唤起面板或调用 `log`。

## 9. 面板

`Z2zPanelDesc` 字段：`struct_size`、`api_version`、`id`、`title`、`flags`、`width`、`height`、`on_render_ui`、`user_data`。

- `Z2Z_PANEL_FLAG_DOCKABLE`：标准可停靠 ImGui 窗口，进入「视图 → 扩展面板」列表；`DOCKABLE`/`POPUP` 未设置时按可停靠处理。
- `Z2Z_PANEL_FLAG_POPUP`：非停靠浮动弹窗，默认居中打开，带标准关闭按钮。
- `Z2Z_PANEL_FLAG_DEFAULT_VISIBLE`：首次打开时可见；不设置则默认隐藏，可由菜单 `open_panel` 打开。
- 可停靠窗口 ID 为 `##plugin_panel_<plugin_id>_<panel_id>`；位置与停靠关系由 `z2z_layout.ini` 记忆。
- 面板渲染回调：`void (Z2Z_CALL *Z2zPanelRenderCallback)(Z2zUiCtx* ui, void* user_data)`。
- 面板隐藏/销毁、插件 Faulted 或卸载时，宿主自动释放该面板通过 `image_rgba` 创建的 D3D11 纹理；释放延迟到下一帧，避免上一帧 draw list 仍引用 SRV。
- 从 v0.5.0 起，面板中的 `text` / `text_colored` 自动换行；非停靠浮窗会自动钳位到所在显示器的工作区，防止标题栏或窗口主体飘出屏幕外。确认弹窗同样会钳位。

## 10. 声明式 UI

`Z2zUiCtx` 是纯 C 句柄，内部指向 `Z2zUiApi` 函数表；插件不得直接解引用或保存 `ImGuiContext*`。字段按声明顺序为：`struct_size`、`api_version`、`api`、`host`。`Z2zUiApi` 字段按声明顺序为：`struct_size`、`api_version`、`text`、`text_colored`、`separator`、`same_line`、`collapsing_header`、`button`、`checkbox`、`input_text`、`slider_float`、`slider_int`、`combo`、`image_rgba`。头文件同时提供短名（`text(...)`）与 `z2z_ui_*` 前缀包装；若短名与插件自身符号冲突，可定义 `Z2Z_NO_SHORT_UI_APIS`。

```text
text(ui, utf8)
text_colored(ui, rgba, utf8)            // rgba = 0xRRGGBBAA
separator(ui)
same_line(ui)
collapsing_header(ui, id, label)        // 返回是否展开
button(ui, id, label)                   // 返回是否点击
checkbox(ui, id, label, int* val)       // 返回是否变化
input_text(ui, id, label, buf, cap, flags) // 返回是否变化；flags 可用 Z2Z_INPUT_TEXT_PASSWORD
slider_float(ui, id, label, val, min, max, fmt)
slider_int(ui, id, label, val, min, max, fmt)
combo(ui, id, label, cur_idx, items, item_count)
image_rgba(ui, image_key, rgba_pixels, width, height, display_w, display_h)
```

- `image_rgba` 以 `image_key` 在宿主内部维护/更新 `DXGI_FORMAT_R8G8B8A8_UNORM` 纹理与 SRV，并立即拷贝 `rgba_pixels`。
- 同一 `image_key` 尺寸变化时重建纹理；隐藏/销毁/卸载时自动释放。`rgba_pixels` 为 `NULL` 时可重用已存在纹理。
- 宿主通过 `PushID` 隔离各控件的 ID；插件应保证 `id` 在同一面板内稳定且唯一。
- 从 v0.5.0 起，`text` / `text_colored` 自动按面板宽度换行，长说明不会在右侧被截断；非停靠浮窗和确认弹窗会自动钳位到所在显示器工作区内，避免多显示器/多视口场景下飘出屏幕。

## 11. 构建与安全模式

- 宿主与插件均使用 `/MT`；插件只应依赖 Windows 系统库。
- 三个纯 C 样板的构建脚本：

```bat
plugin_sdk\samples\hello_tool\build_sample.bat
plugin_sdk\samples\orbit_motion\build_sample.bat
plugin_sdk\samples\custom_source\build_sample.bat
```

脚本使用 `/TC /W4 /utf-8 /MT /LD` 生成各自目录内的 `<sample>.dll`，并确认 0 error / 0 warning。更多 SDK 说明见 [`plugin_sdk/README.md`](../plugin_sdk/README.md)。

- `z2z_render.exe --safe-mode`：仍扫描 manifest 供设置「插件」页查看（状态显示安全模式），但不加载任何插件；进程退出同样走完整的 UI 纹理释放与卸载流程。
- 被用户禁用的插件 ID 保存在 `config.json` 的 `"disabled_plugins": []`；设置页勾选变更后需重启 ZToZ 生效。
- 设置「插件」页可打开插件目录；若 `plugins\` 不存在则自动创建。

## 12. 图层组件

组件通过 `register_component` 注册；该回调在 `Z2zHostApi` 中的位置见第 5 节的字段顺序表。

### 12.1 组件描述

`Z2zComponentDesc` 字段：

| 字段 | 说明 |
| --- | --- |
| `struct_size` | 结构体大小 |
| `api_version` | `Z2Z_PLUGIN_API_VERSION` |
| `component_id` | 插件内唯一组件 ID（字母/数字/`.`/`_`/`-`） |
| `display_name` | Inspector 效果卡片与添加入口显示名 |
| `category` | `Z2Z_COMPONENT_CATEGORY_BEHAVIOR` / `VISUAL` / `AUDIO` 位组合 |
| `props` / `prop_count` | 声明式属性数组；宿主自动生成 Inspector 控件并写入 `.z2z` |
| `create` | 可选；实例创建，返回组件私有 `comp_inst`（可为空） |
| `destroy` | 可选；实例销毁 |
| `on_enable` | 可选；启用/禁用状态变化 |
| `on_tick` | 可选；每帧运行时变换叠加 |
| `on_audio` | 可选；立体声 float PCM 音频 DSP |
| `hlsl_pixel_body` | 可选；托管 HLSL 像素函数体 |
| `on_prepare_shader` | 可选；每帧生成最多 16 个 float 的着色器参数 |
| `user_data` | 原样传给 `create` |

组件由宿主按 `(layer_id, instance_id)` 管理生命周期；移除效果、删除图层、切换/重载工程、撤销/重做与卸载插件时自动调用 `destroy`（宿主异常隔离边界内）。

### 12.2 声明式属性

`Z2zPropDesc` 字段按声明顺序如下：

| 字段 | 说明 |
| --- | --- |
| `struct_size` / `api_version` | 结构体大小与 API 版本 |
| `id` / `label` | 属性 ID 与显示名（UTF-8） |
| `type` | `Z2Z_PROP_FLOAT` / `INT` / `BOOL` / `COLOR4` / `STRING` / `ENUM` |
| `min_value` / `max_value` / `default_float` | FLOAT 范围与默认值 |
| `min_int` / `max_int` / `default_int` | INT / BOOL / ENUM 范围与默认值 |
| `default_color[4]` | COLOR4 默认值（RGBA，0..1） |
| `default_string` | STRING 默认值（UTF-8） |
| `fmt` | FLOAT 显示格式 |
| `enum_items` / `enum_count` | ENUM 项与数量 |

- FLOAT：使用 `min_value` / `max_value` / `default_float` / `fmt`。
- INT / ENUM / BOOL：使用 `min_int` / `max_int` / `default_int`；ENUM 另用 `enum_items` / `enum_count`。
- COLOR4：使用 `default_color[4]`。
- STRING：使用 `default_string`。

回调期间通过宿主构造的只读 `Z2zPropReader` 读取。`Z2zPropReader` 字段：`struct_size`、`api_version`、`get_float`、`get_int`、`get_bool`、`get_color4`、`get_string`、`host`。函数签名如下：

```c
int get_float(const Z2zPropReader*, const char* id, float* out);
int get_int(const Z2zPropReader*, const char* id, int32_t* out);
int get_bool(const Z2zPropReader*, const char* id, int* out);
int get_color4(const Z2zPropReader*, const char* id, float rgba[4]);
int get_string(const Z2zPropReader*, const char* id, char* out, size_t cap);
```

读取器及 `props` 指针仅在当次回调期间有效。参数键值持久化在 `.z2z` 的 `params` JSON 对象中；宿主保证缺键时使用描述符默认值。

### 12.3 运行时变换

`Z2zLayerRuntimeTransform` 字段按声明顺序如下：

| 字段 | 说明 |
| --- | --- |
| `struct_size` / `api_version` | 结构体大小与 API 版本 |
| `time_sec` / `dt_sec` | 本次渲染时间与帧间隔 |
| `audio_level` | 当前音频电平；无音频输入时为 0 |
| `is_3d` | 是否 3D 图层 |
| `base_w` / `base_h` | 图层基础尺寸 |
| `pos_2d[2]` / `size_2d[2]` / `rot_2d_deg` | 2D 位置、尺寸、Z 旋转 |
| `pos_3d[3]` / `rot_3d_deg[3]` / `scale_3d[3]` | 3D 位置、欧拉角、缩放 |
| `opacity` | 不透明度（0..1） |
| `visible` | 是否可见（0/1） |

- 宿主每个可见图层只把运行时结构交给 `on_tick`，渲染使用临时变换，**绝不改写图层基础字段或 `.z2z`**。
- 组件可按效果栈顺序叠加；宿主对 NaN/Inf 做有限化并对位置、尺寸、缩放、不透明度做范围钳位。
- 组件实例挂载在 2D/3D 图层（含相机图层）；音频图层可用于 `AUDIO` 组件。

### 12.4 托管 HLSL 视觉滤镜

`hlsl_pixel_body` 只需提供以下纯函数体，由宿主拼装 `PostCB` cbuffer、纹理、采样器与 `PSMain` 后用 `D3DCOMPILER_47.dll` 的 `D3DCompile` 编译并缓存：

```hlsl
float4 z2z_plugin_ps(float2 uv, float4 src, float2 tex_size, float time_sec,
                     float4 p0, float4 p1, float4 p2, float4 p3)
```

- 宿主在 `on_prepare_shader` 后把 `out_params[0..15]` 依次映射到 `p0..p3`。
- 编译失败只记录诊断日志并跳过该组件的着色器链，绝不崩溃。
- 视觉组件按效果栈顺序在每图层的离屏 post-pass 链上执行；宿主显式解绑 SRV/RTV 并恢复单趟渲染管线。
- 组件不接触 `ID3D11Device` / `ID3D11DeviceContext*`。

### 12.5 音频 DSP

`on_audio(comp_inst, props, stereo_pcm, frames, sample_rate)` 在宿主主线程音频 tick 中按效果栈顺序调用，输入为交错立体声 float32；宿主在回调后清洗 NaN/Inf。回调应避免阻塞与长时间分配。

### 12.6 `.z2z` 持久化与缺插件容错

插件组件效果序列化为：

```json
{
  "id": 101,
  "type": "plugin_component",
  "enabled": true,
  "plugin_id": "com.example.plugin",
  "component_id": "scanline_tint",
  "params": { "intensity": 0.35 }
}
```

如果加载工程时插件未加载（`--safe-mode`、换机未安装或插件禁用），宿主不会丢弃效果：保留该组件条目、原样保留 `params` JSON，并置运行时 `plugin_missing = true`。Inspector 灰显显示“缺失插件组件：<plugin_id> / <component_id>”，只保留删除/排序按钮；再次保存 `.z2z` 时写回原始 ID 与全部参数，装回插件后重新打开即恢复。

## 13. 自定义源

### 13.1 `Z2zSourceDesc`

| 字段 | 说明 |
| --- | --- |
| `struct_size` / `api_version` | 结构体大小与 API 版本 |
| `source_id` | 插件内唯一源 ID（字母/数字/`.`/`_`/`-`） |
| `display_name` | 「+ 添加」菜单与源设置显示名 |
| `caps` | `Z2Z_SOURCE_CAP_VIDEO` / `Z2Z_SOURCE_CAP_AUDIO` 位组合 |
| `default_width` / `default_height` | 默认画面尺寸（1..4096） |
| `props` / `prop_count` | 复用 `Z2zPropDesc` 声明式属性 |
| `create(source_handle, user_data)` | 可选；创建插件源实例并返回 `source_inst` |
| `destroy(source_inst)` | 销毁实例；必须在此停止并回收后台线程 |
| `on_props_changed(source_inst, props)` | 可选；属性变化通知 |
| `on_tick(source_inst, props, time_sec, dt_sec)` | 可选；每帧宿主主线程调用，轻量源可在此直接提交帧 |
| `user_data` | 原样传给 create |

`source_handle` 是宿主的不可解引用不透明令牌，只在 create 到 destroy 之间有效。插件可把它保存在实例里，并原样传给 `source_submit_video/audio`。宿主在删除图层、切换/重载工程、撤销/重做、插件禁用/异常或卸载时先断开句柄、再在宿主异常隔离边界内调用 `destroy`。

### 13.2 视频与音频提交

- `source_submit_video`：BGRA8 非预乘像素；`1 <= width,height <= 4096`，`stride >= width*4` 且存在上限校验。宿主双缓冲暂存；主渲染线程在下一帧上传 `D3D11_USAGE_DYNAMIC` 的 `B8G8R8A8_UNORM` 纹理，无新帧时复用上一帧，从未提交帧时安全返回失败。
- `source_submit_audio`：交错立体声 float32；宿主做 NaN/Inf 清洗、必要时线性重采样到 48 kHz，写入 2 秒有界环形缓冲，溢出时丢弃最旧帧。混音器把该源接入现有音量/静音/空间音频与图层效果栈。
- 两个提交接口都可从插件工作线程或 `on_tick` 调用；销毁后的旧 token 会被安全拒绝。

### 13.3 图层、属性与 `.z2z`

- 「+ 添加」菜单在内置源下方列出已加载插件的自定义源，点击按默认尺寸/属性创建图层。
- 选中插件源图层后，「源设置」按 `Z2zPropDesc` 自动生成浮点/整数等属性控件；浮点与整数属性支持滑条拖动与点击直输，修改会自动接入宿主撤销/重做。
- 属性变化通过 `on_props_changed` 通知插件，并在后续 `on_tick` 中通过 `props` 提供最新值；插件无需操作宿主内部源对象。
- 其他类型（BOOL / COLOR4 / STRING / ENUM）按 `Z2zPropDesc` 的类型、默认值与取值范围展示。
- `.z2z` 保存 `is_plugin_source`、`plugin_id`、`source_id`、`params`。`--safe-mode` 或未安装插件时保留图层与完整 `params`（`plugin_missing=true`），UI 灰显“缺失插件源：<plugin_id> / <source_id>”，再次保存原样写回。

### 13.4 前端辅助接口

- `update_menu_item`：可更新工具菜单与顶栏子项的文案/启用态；被禁用的菜单项不会触发回调。
- `show_confirm_dialog`：调用立即返回，宿主会在界面中展示原生确认模态弹窗；`title`、`message`、`ok_label`、`cancel_label` 均为 UTF-8。用户点击确定时回调 `confirmed=1`；取消、关闭窗口或按 Esc 时回调 `confirmed=0`。回调在宿主主线程、插件上下文内执行。
- `show_confirm_dialog` 的完整 C 签名：

```c
typedef void (Z2Z_CALL *Z2zConfirmCallback)(int confirmed, void* user_data);

int (Z2Z_CALL *show_confirm_dialog)(const char* title, const char* message,
                                    const char* ok_label, const char* cancel_label,
                                    Z2zConfirmCallback cb, void* user_data);
```

- `open_url` 仅接受 `http://` 或 `https://` 前缀；`set_clipboard_text` 使用 `CF_UNICODETEXT`。
- 示例见 [`plugin_sdk/samples/custom_source/custom_source.c`](../plugin_sdk/samples/custom_source/custom_source.c)。

## 14. 最小纯 C 示例

完整可运行示例见 [`plugin_sdk/samples/hello_tool/hello_tool.c`](../plugin_sdk/samples/hello_tool/hello_tool.c)。核心结构：

```c
static const Z2zPluginInfo k_info = {
    (uint32_t)sizeof(Z2zPluginInfo), Z2Z_PLUGIN_API_VERSION,
    "com.example.demo", "Demo", "1.0.0", "Author", "Description",
    Z2Z_PLUGIN_CAP_MENU_ENTRY
};

Z2Z_PLUGIN_EXPORT const Z2zPluginInfo* Z2Z_CALL z2z_plugin_query(void) { return &k_info; }

Z2Z_PLUGIN_EXPORT int Z2Z_CALL z2z_plugin_init(const Z2zHostApi* host) {
    if (!host || host->struct_size < sizeof(Z2zHostApi) ||
        host->api_version != Z2Z_PLUGIN_API_VERSION)
        return Z2Z_PLUGIN_ERROR;
    /* register_menu_item / register_panel / register_event_listener ... */
    host->log(Z2Z_LOG_INFO, "demo", "initialized");
    return Z2Z_PLUGIN_OK;
}

Z2Z_PLUGIN_EXPORT void Z2Z_CALL z2z_plugin_shutdown(void) {}
```

## 附录 A：结构体字段与宏常量速查

以下字段顺序均与当前 `src/plugin_api.h` 一致；若文档与头文件出现差异，以头文件为唯一权威。

### A.1 结构体字段（按声明顺序）

| 结构体 | 字段 |
| --- | --- |
| `Z2zPluginInfo` | `struct_size`, `api_version`, `id`, `name`, `version`, `author`, `description`, `caps` |
| `Z2zRuntimeState` | `struct_size`, `api_version`, `app_version`, `canvas_width`, `canvas_height`, `canvas_fps`, `scene_count`, `recording`, `streaming`, `virtual_camera`, `multi_track_audio`, `active_scene_id`, `active_scene[128]` |
| `Z2zMenuItemDesc` | `struct_size`, `api_version`, `id`, `label`, `location`, `flags`, `callback`, `user_data` |
| `Z2zPanelDesc` | `struct_size`, `api_version`, `id`, `title`, `flags`, `width`, `height`, `on_render_ui`, `user_data` |
| `Z2zPropDesc` | `struct_size`, `api_version`, `id`, `label`, `type`, `min_value`, `max_value`, `default_float`, `min_int`, `max_int`, `default_int`, `default_color[4]`, `default_string`, `fmt`, `enum_items`, `enum_count` |
| `Z2zPropReader` | `struct_size`, `api_version`, `get_float`, `get_int`, `get_bool`, `get_color4`, `get_string`, `host` |
| `Z2zLayerRuntimeTransform` | `struct_size`, `api_version`, `time_sec`, `dt_sec`, `audio_level`, `is_3d`, `base_w`, `base_h`, `pos_2d[2]`, `size_2d[2]`, `rot_2d_deg`, `pos_3d[3]`, `rot_3d_deg[3]`, `scale_3d[3]`, `opacity`, `visible` |
| `Z2zComponentDesc` | `struct_size`, `api_version`, `component_id`, `display_name`, `category`, `props`, `prop_count`, `create`, `destroy`, `on_enable`, `on_tick`, `on_audio`, `hlsl_pixel_body`, `on_prepare_shader`, `user_data` |
| `Z2zSourceDesc` | `struct_size`, `api_version`, `source_id`, `display_name`, `caps`, `default_width`, `default_height`, `props`, `prop_count`, `create`, `destroy`, `on_props_changed`, `on_tick`, `user_data` |
| `Z2zHostApi` | `struct_size`, `api_version`，以及第 5 节按顺序列出的 26 个回调（末尾为 `show_confirm_dialog`） |
| `Z2zUiApi` | `struct_size`, `api_version`, `text`, `text_colored`, `separator`, `same_line`, `collapsing_header`, `button`, `checkbox`, `input_text`, `slider_float`, `slider_int`, `combo`, `image_rgba` |
| `Z2zUiCtx` | `struct_size`, `api_version`, `api`, `host` |

### A.2 宏常量

```c
#define Z2Z_PLUGIN_API_VERSION 1
#define Z2Z_PLUGIN_EXPORT __declspec(dllexport)
#define Z2Z_CALL __cdecl

#define Z2Z_PLUGIN_OK 0
#define Z2Z_PLUGIN_ERROR (-1)
#define Z2Z_PLUGIN_UNSUPPORTED (-2)

#define Z2Z_PLUGIN_CAP_HOTKEY_ACTION        (1u << 0)
#define Z2Z_PLUGIN_CAP_MENU_ENTRY           (1u << 1)
#define Z2Z_PLUGIN_CAP_STREAM_CONTROL_COOP  (1u << 2)
#define Z2Z_PLUGIN_CAP_STATE_LISTENER       (1u << 3)
#define Z2Z_PLUGIN_CAP_CUSTOM_SOURCE        (1u << 4)
#define Z2Z_PLUGIN_CAP_CUSTOM_EFFECT        (1u << 5)

#define Z2Z_LOG_DEBUG 0
#define Z2Z_LOG_INFO  1
#define Z2Z_LOG_WARN  2
#define Z2Z_LOG_ERROR 3

#define Z2Z_EVENT_SCENE_CHANGED     (1u << 0)
#define Z2Z_EVENT_RECORDING_CHANGED (1u << 1)
#define Z2Z_EVENT_STREAMING_CHANGED (1u << 2)
#define Z2Z_EVENT_APP_CLOSING       (1u << 3)

#define Z2Z_MENU_TOOLS  0u
#define Z2Z_MENU_TOP_BAR 1u
#define Z2Z_MENU_ITEM_SEPARATOR (1u << 0)

#define Z2Z_PANEL_FLAG_DOCKABLE        (1u << 0)
#define Z2Z_PANEL_FLAG_POPUP           (1u << 1)
#define Z2Z_PANEL_FLAG_DEFAULT_VISIBLE (1u << 2)

#define Z2Z_INPUT_TEXT_PASSWORD (1u << 0)

#define Z2Z_PROP_FLOAT   0u
#define Z2Z_PROP_INT     1u
#define Z2Z_PROP_BOOL    2u
#define Z2Z_PROP_COLOR4  3u
#define Z2Z_PROP_STRING  4u
#define Z2Z_PROP_ENUM    5u

#define Z2Z_COMPONENT_CATEGORY_BEHAVIOR (1u << 0)
#define Z2Z_COMPONENT_CATEGORY_VISUAL   (1u << 1)
#define Z2Z_COMPONENT_CATEGORY_AUDIO    (1u << 2)

#define Z2Z_SOURCE_CAP_VIDEO (1u << 0)
#define Z2Z_SOURCE_CAP_AUDIO (1u << 1)

#define Z2Z_RGBA(r, g, b, a) \
    ((((uint32_t)(r) & 0xFFu) << 24) | (((uint32_t)(g) & 0xFFu) << 16) | \
     (((uint32_t)(b) & 0xFFu) << 8) | ((uint32_t)(a) & 0xFFu))
```
