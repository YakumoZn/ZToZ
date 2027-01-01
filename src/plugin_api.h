#pragma once
// ZToZ v0.5.0 原生插件稳定 C ABI（API v1）。
// 规则：
//   1. 所有跨边界结构体前两个字段固定为 struct_size + api_version。
//   2. 不允许跨 DLL 传递 C++ STL 对象或 Dear ImGui 上下文指针。
//   3. API 版本 1 只做追加式扩展（追加字段仍须依赖 struct_size 兼容），
//      删除/改类型/改语义必须提升 Z2Z_PLUGIN_API_VERSION。
//   4. 所有回调均在宿主主线程调用，插件不得在回调内阻塞或长时间占用线程。
#include <stddef.h>
#include <stdint.h>

#define Z2Z_PLUGIN_API_VERSION 1
#define Z2Z_PLUGIN_EXPORT __declspec(dllexport)
#ifndef Z2Z_CALL
#define Z2Z_CALL __cdecl
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define Z2Z_PLUGIN_OK 0
#define Z2Z_PLUGIN_ERROR (-1)
#define Z2Z_PLUGIN_UNSUPPORTED (-2)

// 能力位掩码（描述性信息；实际注册入口以 manifest 与宿主能力为准）
typedef uint32_t Z2zPluginCaps;
#define Z2Z_PLUGIN_CAP_HOTKEY_ACTION        (1u << 0)  // 注册热键动作
#define Z2Z_PLUGIN_CAP_MENU_ENTRY           (1u << 1)  // 宿主菜单入口
#define Z2Z_PLUGIN_CAP_STREAM_CONTROL_COOP  (1u << 2)  // 推流控制协作
#define Z2Z_PLUGIN_CAP_STATE_LISTENER       (1u << 3)  // 状态监听
#define Z2Z_PLUGIN_CAP_CUSTOM_SOURCE        (1u << 4)  // 自定义源（后续版本预留）
#define Z2Z_PLUGIN_CAP_CUSTOM_EFFECT        (1u << 5)  // 自定义效果（后续版本预留）

// 日志等级，host->log 的 level 参数
#define Z2Z_LOG_DEBUG 0
#define Z2Z_LOG_INFO  1
#define Z2Z_LOG_WARN  2
#define Z2Z_LOG_ERROR 3

// 事件订阅掩码
#define Z2Z_EVENT_SCENE_CHANGED     (1u << 0)
#define Z2Z_EVENT_RECORDING_CHANGED (1u << 1)
#define Z2Z_EVENT_STREAMING_CHANGED (1u << 2)
#define Z2Z_EVENT_APP_CLOSING       (1u << 3)

// 菜单注册位置
#define Z2Z_MENU_TOOLS  0u   // 宿主「工具」菜单
#define Z2Z_MENU_TOP_BAR 1u  // 宿主顶栏插件一级菜单（manifest 必须声明 top_menu=true）

// 菜单项标记
#define Z2Z_MENU_ITEM_SEPARATOR (1u << 0)

// 面板标记。DOCKABLE 与 POPUP 二选一；未设置时按 DOCKABLE 处理。
#define Z2Z_PANEL_FLAG_DOCKABLE        (1u << 0)
#define Z2Z_PANEL_FLAG_POPUP           (1u << 1)
#define Z2Z_PANEL_FLAG_DEFAULT_VISIBLE (1u << 2)

// 输入框标记
#define Z2Z_INPUT_TEXT_PASSWORD (1u << 0)

// 颜色打包：0xRRGGBBAA
#define Z2Z_RGBA(r, g, b, a) \
    ((((uint32_t)(r) & 0xFFu) << 24) | (((uint32_t)(g) & 0xFFu) << 16) | \
     (((uint32_t)(b) & 0xFFu) << 8) | ((uint32_t)(a) & 0xFFu))

// 插件描述。id 建议使用反向域名格式；caps 为 Z2zPluginCaps 位组合。
typedef struct Z2zPluginInfo {
    uint32_t struct_size;
    uint32_t api_version;
    const char* id;
    const char* name;
    const char* version;
    const char* author;
    const char* description;
    Z2zPluginCaps caps;
} Z2zPluginInfo;

// 宿主运行状态快照。
// recording: 0=idle, 1=recording, 2=paused
// streaming: 0=idle, 1=connecting, 2=live, 3=error
// virtual_camera: 0=stopped, 1=running
// multi_track_audio: 0=off, 1=on
// active_scene_id / active_scene 为 API v1 新增字段，位于结构体尾部。
typedef struct Z2zRuntimeState {
    uint32_t struct_size;
    uint32_t api_version;
    const char* app_version;
    uint32_t canvas_width;
    uint32_t canvas_height;
    uint32_t canvas_fps;
    uint32_t scene_count;
    uint32_t recording;
    uint32_t streaming;
    uint32_t virtual_camera;
    uint32_t multi_track_audio;
    uint32_t active_scene_id;
    char active_scene[128];
} Z2zRuntimeState;

// 插件热键动作回调。action_id 为注册时的完整 ID；user_data 原样回传。
typedef void (Z2Z_CALL *Z2zActionCallback)(void* user_data, const char* action_id);

// 事件回调。event_type 为 Z2Z_EVENT_*；需要详情时调用 host->get_runtime_state。
typedef void (Z2Z_CALL *Z2zEventCallback)(void* user_data, uint32_t event_type);

// 菜单回调。item_id 为注册时的菜单项 id；user_data 原样回传。
typedef void (Z2Z_CALL *Z2zMenuCallback)(void* user_data, const char* item_id);

typedef struct Z2zUiCtx Z2zUiCtx;
typedef struct Z2zUiApi Z2zUiApi;

// 面板渲染回调。ui 为宿主构建的声明式 UI 句柄；user_data 原样回传。
typedef void (Z2Z_CALL *Z2zPanelRenderCallback)(Z2zUiCtx* ui, void* user_data);

// 菜单项描述。id 用于稳定 ImGui ID 与回调识别；SEPARATOR 项可省略 label/callback。
typedef struct Z2zMenuItemDesc {
    uint32_t struct_size;
    uint32_t api_version;
    const char* id;
    const char* label;
    uint32_t location;       // Z2Z_MENU_TOOLS / Z2Z_MENU_TOP_BAR
    uint32_t flags;          // Z2Z_MENU_ITEM_SEPARATOR
    Z2zMenuCallback callback;
    void* user_data;
} Z2zMenuItemDesc;

// 面板描述。DOCKABLE 面板进入「视图 -> 扩展面板」；POPUP 为独立浮动窗口。
typedef struct Z2zPanelDesc {
    uint32_t struct_size;
    uint32_t api_version;
    const char* id;
    const char* title;
    uint32_t flags;          // Z2Z_PANEL_FLAG_*
    float width;
    float height;
    Z2zPanelRenderCallback on_render_ui;
    void* user_data;
} Z2zPanelDesc;

// ---- v0.5.0 (5.0-B) 图层组件 ----
#define Z2Z_PROP_FLOAT   0u
#define Z2Z_PROP_INT     1u
#define Z2Z_PROP_BOOL    2u
#define Z2Z_PROP_COLOR4  3u
#define Z2Z_PROP_STRING  4u
#define Z2Z_PROP_ENUM    5u

#define Z2Z_COMPONENT_CATEGORY_BEHAVIOR (1u << 0)
#define Z2Z_COMPONENT_CATEGORY_VISUAL   (1u << 1)
#define Z2Z_COMPONENT_CATEGORY_AUDIO    (1u << 2)

// 声明式属性描述。id/label 为 UTF-8；default_int 同时用于 BOOL 与 ENUM。
// FLOAT 使用 min_value/max_value/default_float；INT 使用 min_int/max_int/default_int；
// COLOR4 使用 default_color[4]；STRING 使用 default_string；ENUM 使用 enum_items/enum_count/default_int。
typedef struct Z2zPropDesc {
    uint32_t struct_size;
    uint32_t api_version;
    const char* id;
    const char* label;
    uint32_t type;
    float min_value;
    float max_value;
    float default_float;
    int32_t min_int;
    int32_t max_int;
    int32_t default_int;
    float default_color[4];
    const char* default_string;
    const char* fmt;
    const char* const* enum_items;
    int32_t enum_count;
} Z2zPropDesc;

// 只读属性读取器：由宿主在组件回调期间构造，回调结束后失效。
typedef struct Z2zPropReader Z2zPropReader;
typedef int (Z2Z_CALL *Z2zPropGetFloatFn)(const Z2zPropReader* reader, const char* id, float* out);
typedef int (Z2Z_CALL *Z2zPropGetIntFn)(const Z2zPropReader* reader, const char* id, int32_t* out);
typedef int (Z2Z_CALL *Z2zPropGetBoolFn)(const Z2zPropReader* reader, const char* id, int* out);
typedef int (Z2Z_CALL *Z2zPropGetColor4Fn)(const Z2zPropReader* reader, const char* id, float out_rgba[4]);
typedef int (Z2Z_CALL *Z2zPropGetStringFn)(const Z2zPropReader* reader, const char* id,
                                           char* out_utf8, size_t cap);

struct Z2zPropReader {
    uint32_t struct_size;
    uint32_t api_version;
    Z2zPropGetFloatFn get_float;
    Z2zPropGetIntFn get_int;
    Z2zPropGetBoolFn get_bool;
    Z2zPropGetColor4Fn get_color4;
    Z2zPropGetStringFn get_string;
    void* host;
};

// 图层/摄像机组件的运行时变换。输入字段由宿主填充，输出字段初始化为图层基础值；
// 组件只在本次渲染的运行时结构上叠加，不得写回 Layer 或 .z2z。
typedef struct Z2zLayerRuntimeTransform {
    uint32_t struct_size;
    uint32_t api_version;
    double time_sec;
    float dt_sec;
    float audio_level;
    int32_t is_3d;
    float base_w;
    float base_h;
    float pos_2d[2];       // 2D 左上角像素坐标
    float size_2d[2];      // 2D 像素尺寸
    float rot_2d_deg;      // 2D Z 旋转
    float pos_3d[3];       // 3D 世界位置
    float rot_3d_deg[3];   // 3D 欧拉角（度）
    float scale_3d[3];     // 3D 缩放
    float opacity;         // 0..1
    int32_t visible;       // 0/1
} Z2zLayerRuntimeTransform;

typedef void* (Z2Z_CALL *Z2zComponentCreateFn)(uint64_t layer_id, uint64_t instance_id,
                                               void* user_data);
typedef void (Z2Z_CALL *Z2zComponentDestroyFn)(void* comp_inst);
typedef void (Z2Z_CALL *Z2zComponentEnableFn)(void* comp_inst, int enabled);
typedef void (Z2Z_CALL *Z2zComponentTickFn)(void* comp_inst, const Z2zPropReader* props,
                                            Z2zLayerRuntimeTransform* rt);
typedef void (Z2Z_CALL *Z2zComponentAudioFn)(void* comp_inst, const Z2zPropReader* props,
                                             float* stereo_pcm, int frames, int sample_rate);
typedef void (Z2Z_CALL *Z2zComponentPrepareShaderFn)(void* comp_inst, const Z2zPropReader* props,
                                                     const Z2zLayerRuntimeTransform* rt,
                                                     float out_params[16]);

// 图层组件描述。hlsl_pixel_body 是可选的纯 HLSL 像素函数体；
// 宿主统一拼装 cbuffer/纹理/采样器与 PSMain，并用 D3DCompiler 编译为像素着色器。
typedef struct Z2zComponentDesc {
    uint32_t struct_size;
    uint32_t api_version;
    const char* component_id;
    const char* display_name;
    uint32_t category;             // Z2Z_COMPONENT_CATEGORY_* 位组合
    const Z2zPropDesc* props;
    uint32_t prop_count;
    Z2zComponentCreateFn create;
    Z2zComponentDestroyFn destroy;
    Z2zComponentEnableFn on_enable;
    Z2zComponentTickFn on_tick;
    Z2zComponentAudioFn on_audio;
    const char* hlsl_pixel_body;
    Z2zComponentPrepareShaderFn on_prepare_shader;
    void* user_data;
} Z2zComponentDesc;

// ---- v0.5.0 (5.0-C1) 自定义源 ----
#define Z2Z_SOURCE_CAP_VIDEO (1u << 0)
#define Z2Z_SOURCE_CAP_AUDIO (1u << 1)

typedef void* (Z2Z_CALL *Z2zSourceCreateFn)(void* source_handle, void* user_data);
typedef void (Z2Z_CALL *Z2zSourceDestroyFn)(void* source_inst);
typedef void (Z2Z_CALL *Z2zSourcePropsChangedFn)(void* source_inst, const Z2zPropReader* props);
typedef void (Z2Z_CALL *Z2zSourceTickFn)(void* source_inst, const Z2zPropReader* props,
                                         double time_sec, float dt_sec);
typedef void (Z2Z_CALL *Z2zConfirmCallback)(int confirmed, void* user_data);

// 自定义源描述符。source_handle 是宿主在 create 时下发的不可解引用不透明令牌，
// 插件可保存并原样用于 source_submit_video/audio；destroy 后令牌失效。
typedef struct Z2zSourceDesc {
    uint32_t struct_size;
    uint32_t api_version;
    const char* source_id;
    const char* display_name;
    uint32_t caps;                  // Z2Z_SOURCE_CAP_* 位组合
    int default_width;
    int default_height;
    const Z2zPropDesc* props;
    uint32_t prop_count;
    Z2zSourceCreateFn create;
    Z2zSourceDestroyFn destroy;
    Z2zSourcePropsChangedFn on_props_changed;
    Z2zSourceTickFn on_tick;
    void* user_data;
} Z2zSourceDesc;

// 宿主提供给插件的 C 回调表。
// 安全铁律：宿主只提供 set_stream_session_target 单向写入本次会话参数，
// 严禁提供读取本机持久化 rtmp_key 的接口；rtmp_key 不落盘、不回显、不写日志。
// v0.4.4 已预留的 5 个回调保持在结构体前部；v0.5.0 的 5.0-A 能力追加在尾部。
typedef struct Z2zHostApi {
    uint32_t struct_size;
    uint32_t api_version;

    // 写入宿主诊断日志（旧名，保留兼容）；宿主统一脱敏、落盘/控制台输出。
    void (Z2Z_CALL *log_message)(int level, const char* tag, const char* utf8_msg);

    // 读取当前运行状态。调用方须填写 out->struct_size / out->api_version。
    // 返回值 Z2Z_PLUGIN_OK 或负错误码。
    int (Z2Z_CALL *get_runtime_state)(Z2zRuntimeState* out_state);

    // 注册热键动作。action_id 固定命名空间 plugin.<插件id>.*；
    // 返回 Z2Z_PLUGIN_OK 或负错误码。
    int (Z2Z_CALL *register_hotkey_action)(const char* action_id, const char* display_name,
                                           Z2zActionCallback cb, void* user_data);

    // 仅写入本次会话推流地址与密钥（用于 B 站开播等插件提交开播参数）。
    // 单向接口：不提供读取本机持久化密钥的 getter。
    int (Z2Z_CALL *set_stream_session_target)(const char* rtmp_url, const char* rtmp_key);

    // 请求启停当前推流（start 非 0=启动，0=停止；旧名，保留兼容）。
    int (Z2Z_CALL *request_stream_control)(int start);

    // ---- v0.5.0 (5.0-A) 追加 ----
    // 主窗口 HWND（作为 void* 返回；高级原生窗口逃生舱，插件须自行保证线程安全）。
    void* (Z2Z_CALL *get_main_hwnd)(void);

    // 插件自身目录 <exe_dir>\plugins\<plugin_id> 的 UTF-8 路径。
    int (Z2Z_CALL *get_plugin_dir)(const char* plugin_id, char* out_utf8, size_t cap);

    // 写入宿主诊断日志；宿主统一脱敏，插件不得自行拼接敏感信息。
    int (Z2Z_CALL *log)(int level, const char* tag, const char* utf8_msg);

    int (Z2Z_CALL *start_stream)(void);
    int (Z2Z_CALL *stop_stream)(void);
    int (Z2Z_CALL *start_recording)(void);
    int (Z2Z_CALL *stop_recording)(void);
    int (Z2Z_CALL *switch_scene)(const char* utf8_name);

    // 订阅核心事件。event_mask 为 Z2Z_EVENT_* 位组合；回调在宿主主线程触发。
    int (Z2Z_CALL *register_event_listener)(uint32_t event_mask, Z2zEventCallback cb, void* user_data);

    // 注册菜单项（工具菜单或顶栏插件一级菜单下的子项/分隔线）。
    int (Z2Z_CALL *register_menu_item)(const Z2zMenuItemDesc* desc);

    // 注册可停靠扩展面板或非停靠浮动弹窗。
    int (Z2Z_CALL *register_panel)(const Z2zPanelDesc* desc);

    // 打开/关闭本插件注册的面板（panel_id 为插件内局部 id）。
    int (Z2Z_CALL *open_panel)(const char* panel_id);
    int (Z2Z_CALL *close_panel)(const char* panel_id);

    // 注册图层/摄像机组件（5.0-B；位于宿主结构体最尾部，保持 5.0-A 布局兼容）。
    int (Z2Z_CALL *register_component)(const Z2zComponentDesc* desc);

    // ---- v0.5.0 (5.0-C1) 追加；保持 5.0-A/5.0-B 布局兼容 ----
    int (Z2Z_CALL *register_source)(const Z2zSourceDesc* desc);
    int (Z2Z_CALL *source_submit_video)(void* source_handle, const uint8_t* bgra_pixels,
                                        int width, int height, int stride_bytes);
    int (Z2Z_CALL *source_submit_audio)(void* source_handle, const float* stereo_pcm,
                                        int frames, int sample_rate);
    int (Z2Z_CALL *update_menu_item)(const char* item_id, const char* new_label, int enabled);
    int (Z2Z_CALL *open_url)(const char* utf8_url);
    int (Z2Z_CALL *set_clipboard_text)(const char* utf8_text);
    int (Z2Z_CALL *show_confirm_dialog)(const char* title, const char* message,
                                        const char* ok_label, const char* cancel_label,
                                        Z2zConfirmCallback cb, void* user_data);
} Z2zHostApi;

// 声明式 UI 构建回调表。宿主保证回调在合法 UI 上下文内执行。
typedef void (Z2Z_CALL *Z2zUiTextFn)(Z2zUiCtx* ui, const char* utf8);
typedef void (Z2Z_CALL *Z2zUiTextColoredFn)(Z2zUiCtx* ui, uint32_t rgba, const char* utf8);
typedef void (Z2Z_CALL *Z2zUiSeparatorFn)(Z2zUiCtx* ui);
typedef void (Z2Z_CALL *Z2zUiSameLineFn)(Z2zUiCtx* ui);
typedef int (Z2Z_CALL *Z2zUiCollapsingHeaderFn)(Z2zUiCtx* ui, const char* id, const char* label);
typedef int (Z2Z_CALL *Z2zUiButtonFn)(Z2zUiCtx* ui, const char* id, const char* label);
typedef int (Z2Z_CALL *Z2zUiCheckboxFn)(Z2zUiCtx* ui, const char* id, const char* label, int* val);
typedef int (Z2Z_CALL *Z2zUiInputTextFn)(Z2zUiCtx* ui, const char* id, const char* label,
                                        char* buf, size_t buf_size, uint32_t flags);
typedef int (Z2Z_CALL *Z2zUiSliderFloatFn)(Z2zUiCtx* ui, const char* id, const char* label,
                                          float* val, float min_v, float max_v, const char* fmt);
typedef int (Z2Z_CALL *Z2zUiSliderIntFn)(Z2zUiCtx* ui, const char* id, const char* label,
                                        int* val, int min_v, int max_v, const char* fmt);
typedef int (Z2Z_CALL *Z2zUiComboFn)(Z2zUiCtx* ui, const char* id, const char* label,
                                     int* cur_idx, const char* const* items, int item_count);
typedef int (Z2Z_CALL *Z2zUiImageRgbaFn)(Z2zUiCtx* ui, const char* image_key,
                                        const uint8_t* rgba_pixels, int width, int height,
                                        float display_w, float display_h);

typedef struct Z2zUiApi {
    uint32_t struct_size;
    uint32_t api_version;
    Z2zUiTextFn text;
    Z2zUiTextColoredFn text_colored;
    Z2zUiSeparatorFn separator;
    Z2zUiSameLineFn same_line;
    Z2zUiCollapsingHeaderFn collapsing_header;
    Z2zUiButtonFn button;
    Z2zUiCheckboxFn checkbox;
    Z2zUiInputTextFn input_text;
    Z2zUiSliderFloatFn slider_float;
    Z2zUiSliderIntFn slider_int;
    Z2zUiComboFn combo;
    Z2zUiImageRgbaFn image_rgba;
} Z2zUiApi;

// UI 上下文句柄。api/host 由宿主填充，插件只应通过内联函数访问。
typedef struct Z2zUiCtx {
    uint32_t struct_size;
    uint32_t api_version;
    const Z2zUiApi* api;
    void* host;
} Z2zUiCtx;

// ---- 插件标准导出入口 ----
// 查询返回的 Z2zPluginInfo 生命周期须覆盖插件加载期。
Z2Z_PLUGIN_EXPORT const Z2zPluginInfo* Z2Z_CALL z2z_plugin_query(void);
Z2Z_PLUGIN_EXPORT int Z2Z_CALL z2z_plugin_init(const Z2zHostApi* host);
Z2Z_PLUGIN_EXPORT void Z2Z_CALL z2z_plugin_shutdown(void);

// ---- 声明式 UI 内联包装（避免插件直接解引用函数表）----
static __inline int z2z_ui_ready(const Z2zUiCtx* ui) {
    return ui != 0 && ui->struct_size >= sizeof(Z2zUiCtx) &&
           ui->api_version == Z2Z_PLUGIN_API_VERSION && ui->api != 0 &&
           ui->api->struct_size >= sizeof(Z2zUiApi) &&
           ui->api->api_version == Z2Z_PLUGIN_API_VERSION;
}

static __inline void z2z_ui_text(Z2zUiCtx* ui, const char* utf8) {
    if (z2z_ui_ready(ui) && ui->api->text) ui->api->text(ui, utf8);
}
static __inline void z2z_ui_text_colored(Z2zUiCtx* ui, uint32_t rgba, const char* utf8) {
    if (z2z_ui_ready(ui) && ui->api->text_colored) ui->api->text_colored(ui, rgba, utf8);
}
static __inline void z2z_ui_separator(Z2zUiCtx* ui) {
    if (z2z_ui_ready(ui) && ui->api->separator) ui->api->separator(ui);
}
static __inline void z2z_ui_same_line(Z2zUiCtx* ui) {
    if (z2z_ui_ready(ui) && ui->api->same_line) ui->api->same_line(ui);
}
static __inline int z2z_ui_collapsing_header(Z2zUiCtx* ui, const char* id, const char* label) {
    return (z2z_ui_ready(ui) && ui->api->collapsing_header)
               ? ui->api->collapsing_header(ui, id, label) : 0;
}
static __inline int z2z_ui_button(Z2zUiCtx* ui, const char* id, const char* label) {
    return (z2z_ui_ready(ui) && ui->api->button) ? ui->api->button(ui, id, label) : 0;
}
static __inline int z2z_ui_checkbox(Z2zUiCtx* ui, const char* id, const char* label, int* val) {
    return (z2z_ui_ready(ui) && ui->api->checkbox)
               ? ui->api->checkbox(ui, id, label, val) : 0;
}
static __inline int z2z_ui_input_text(Z2zUiCtx* ui, const char* id, const char* label,
                                      char* buf, size_t buf_size, uint32_t flags) {
    return (z2z_ui_ready(ui) && ui->api->input_text)
               ? ui->api->input_text(ui, id, label, buf, buf_size, flags) : 0;
}
static __inline int z2z_ui_slider_float(Z2zUiCtx* ui, const char* id, const char* label,
                                        float* val, float min_v, float max_v, const char* fmt) {
    return (z2z_ui_ready(ui) && ui->api->slider_float)
               ? ui->api->slider_float(ui, id, label, val, min_v, max_v, fmt) : 0;
}
static __inline int z2z_ui_slider_int(Z2zUiCtx* ui, const char* id, const char* label,
                                      int* val, int min_v, int max_v, const char* fmt) {
    return (z2z_ui_ready(ui) && ui->api->slider_int)
               ? ui->api->slider_int(ui, id, label, val, min_v, max_v, fmt) : 0;
}
static __inline int z2z_ui_combo(Z2zUiCtx* ui, const char* id, const char* label,
                                 int* cur_idx, const char* const* items, int item_count) {
    return (z2z_ui_ready(ui) && ui->api->combo)
               ? ui->api->combo(ui, id, label, cur_idx, items, item_count) : 0;
}
static __inline int z2z_ui_image_rgba(Z2zUiCtx* ui, const char* image_key,
                                      const uint8_t* rgba_pixels, int width, int height,
                                      float display_w, float display_h) {
    return (z2z_ui_ready(ui) && ui->api->image_rgba)
               ? ui->api->image_rgba(ui, image_key, rgba_pixels, width, height,
                                     display_w, display_h) : 0;
}

// ---- 组件属性只读读取包装 ----
static __inline int z2z_prop_get_float(const Z2zPropReader* r, const char* id, float* out) {
    return (r && r->get_float) ? r->get_float(r, id, out) : Z2Z_PLUGIN_ERROR;
}
static __inline int z2z_prop_get_int(const Z2zPropReader* r, const char* id, int32_t* out) {
    return (r && r->get_int) ? r->get_int(r, id, out) : Z2Z_PLUGIN_ERROR;
}
static __inline int z2z_prop_get_bool(const Z2zPropReader* r, const char* id, int* out) {
    return (r && r->get_bool) ? r->get_bool(r, id, out) : Z2Z_PLUGIN_ERROR;
}
static __inline int z2z_prop_get_color4(const Z2zPropReader* r, const char* id,
                                        float out_rgba[4]) {
    return (r && r->get_color4) ? r->get_color4(r, id, out_rgba) : Z2Z_PLUGIN_ERROR;
}
static __inline int z2z_prop_get_string(const Z2zPropReader* r, const char* id,
                                        char* out_utf8, size_t cap) {
    return (r && r->get_string) ? r->get_string(r, id, out_utf8, cap) : Z2Z_PLUGIN_ERROR;
}

// 短名称别名：与宿主文档中的 text(ui, utf8) / button(ui, id, label) 一致。
// 如与插件自身符号冲突，可定义 Z2Z_NO_SHORT_UI_APIS 后使用 z2z_ui_* 名称。
#ifndef Z2Z_NO_SHORT_UI_APIS
static __inline void text(Z2zUiCtx* ui, const char* utf8) { z2z_ui_text(ui, utf8); }
static __inline void text_colored(Z2zUiCtx* ui, uint32_t rgba, const char* utf8) {
    z2z_ui_text_colored(ui, rgba, utf8);
}
static __inline void separator(Z2zUiCtx* ui) { z2z_ui_separator(ui); }
static __inline void same_line(Z2zUiCtx* ui) { z2z_ui_same_line(ui); }
static __inline int collapsing_header(Z2zUiCtx* ui, const char* id, const char* label) {
    return z2z_ui_collapsing_header(ui, id, label);
}
static __inline int button(Z2zUiCtx* ui, const char* id, const char* label) {
    return z2z_ui_button(ui, id, label);
}
static __inline int checkbox(Z2zUiCtx* ui, const char* id, const char* label, int* val) {
    return z2z_ui_checkbox(ui, id, label, val);
}
static __inline int input_text(Z2zUiCtx* ui, const char* id, const char* label,
                               char* buf, size_t buf_size, uint32_t flags) {
    return z2z_ui_input_text(ui, id, label, buf, buf_size, flags);
}
static __inline int slider_float(Z2zUiCtx* ui, const char* id, const char* label,
                                 float* val, float min_v, float max_v, const char* fmt) {
    return z2z_ui_slider_float(ui, id, label, val, min_v, max_v, fmt);
}
static __inline int slider_int(Z2zUiCtx* ui, const char* id, const char* label,
                               int* val, int min_v, int max_v, const char* fmt) {
    return z2z_ui_slider_int(ui, id, label, val, min_v, max_v, fmt);
}
static __inline int combo(Z2zUiCtx* ui, const char* id, const char* label,
                          int* cur_idx, const char* const* items, int item_count) {
    return z2z_ui_combo(ui, id, label, cur_idx, items, item_count);
}
static __inline int image_rgba(Z2zUiCtx* ui, const char* image_key,
                               const uint8_t* rgba_pixels, int width, int height,
                               float display_w, float display_h) {
    return z2z_ui_image_rgba(ui, image_key, rgba_pixels, width, height, display_w, display_h);
}
#endif

#ifdef __cplusplus
}
#endif
