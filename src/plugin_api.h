#pragma once
// ZToZ v0.5.0 插件/扩展稳定 C ABI（冻结版本 1）。
// 规则：
//   1. 所有跨边界结构体首字段必须是 struct_size + api_version。
//   2. 破坏性变更必须提升 Z2Z_PLUGIN_API_VERSION；仅追加字段时用 struct_size 兼容。
//   3. 宿主日志与推流参数由宿主统一处理，插件不得绕过安全边界。
#include <stdint.h>

#define Z2Z_PLUGIN_API_VERSION 1
#define Z2Z_PLUGIN_EXPORT __declspec(dllexport)

#ifdef __cplusplus
extern "C" {
#endif

#define Z2Z_PLUGIN_OK 0
#define Z2Z_PLUGIN_ERROR (-1)
#define Z2Z_PLUGIN_UNSUPPORTED (-2)

// 能力位掩码
typedef uint32_t Z2zPluginCaps;
#define Z2Z_PLUGIN_CAP_HOTKEY_ACTION        (1u << 0)  // 注册热键动作
#define Z2Z_PLUGIN_CAP_MENU_ENTRY           (1u << 1)  // 宿主菜单入口
#define Z2Z_PLUGIN_CAP_STREAM_CONTROL_COOP  (1u << 2)  // 推流控制协作
#define Z2Z_PLUGIN_CAP_STATE_LISTENER       (1u << 3)  // 状态监听
#define Z2Z_PLUGIN_CAP_CUSTOM_SOURCE        (1u << 4)  // 自定义源（v0.5.0 预留）
#define Z2Z_PLUGIN_CAP_CUSTOM_EFFECT        (1u << 5)  // 自定义效果（v0.5.0 预留）

// 日志等级，host->log_message 的 level 参数
#define Z2Z_LOG_DEBUG 0
#define Z2Z_LOG_INFO  1
#define Z2Z_LOG_WARN  2
#define Z2Z_LOG_ERROR 3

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
} Z2zRuntimeState;

// 插件热键动作回调。action_id 为注册时的完整 ID；user_data 原样回传。
typedef void (*Z2zActionCallback)(void* user_data, const char* action_id);

// 宿主提供给插件的 C 回调表。
// 安全铁律：宿主只提供 set_stream_session_target 单向写入本次会话参数，
// 严禁提供读取本机持久化 rtmp_key 的接口；rtmp_key 不落盘、不回显、不写日志。
typedef struct Z2zHostApi {
    uint32_t struct_size;
    uint32_t api_version;

    // 写入宿主诊断日志；宿主负责脱敏与落盘/控制台输出。
    void (*log_message)(int level, const char* tag, const char* msg);

    // 读取当前运行状态。返回 Z2Z_PLUGIN_OK 或负错误码。
    int (*get_runtime_state)(Z2zRuntimeState* out_state);

    // 注册热键动作。action_id 固定命名空间 plugin.<插件id>.*；
    // 返回 Z2Z_PLUGIN_OK 或负错误码。
    int (*register_hotkey_action)(const char* action_id, const char* display_name,
                                  Z2zActionCallback cb, void* user_data);

    // 仅写入本次会话推流地址与密钥（用于 B 站开播等插件提交开播参数）。
    // 单向接口：不提供读取本机持久化密钥的 getter。
    int (*set_stream_session_target)(const char* rtmp_url, const char* rtmp_key);

    // 请求启停当前推流（start 非 0=启动，0=停止）。
    int (*request_stream_control)(int start);
} Z2zHostApi;

// 插件标准导出入口。查询返回的 Z2zPluginInfo 生命周期须覆盖插件加载期。
Z2Z_PLUGIN_EXPORT const Z2zPluginInfo* z2z_plugin_query(void);
Z2Z_PLUGIN_EXPORT int z2z_plugin_init(const Z2zHostApi* host);
Z2Z_PLUGIN_EXPORT void z2z_plugin_shutdown(void);

#ifdef __cplusplus
}
#endif
