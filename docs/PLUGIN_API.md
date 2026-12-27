# ZToZ 插件 C ABI（v0.5.0 / API v1 冻结）

头文件：[`src/plugin_api.h`](../src/plugin_api.h)

## ABI 版本规则

- `Z2Z_PLUGIN_API_VERSION` 当前为 **1**，对应当前冻结的 `Z2zPluginInfo`、`Z2zRuntimeState`、`Z2zHostApi` 布局。
- 所有跨边界结构体前两个字段固定为 `uint32_t struct_size` 与 `uint32_t api_version`。
- 调用方必须将 `struct_size` 设为自身编译时的结构体大小；接收方按 `struct_size` 校验并只访问已确认存在的字段。
- 仅追加字段时可保持 API 版本号不变，但必须依赖 `struct_size` 做向后兼容；删除、改类型、改顺序或改语义必须提升 `Z2Z_PLUGIN_API_VERSION`。
- 插件加载时校验 `host->api_version == Z2Z_PLUGIN_API_VERSION` 与 `host->struct_size >= sizeof(Z2zHostApi)`；不匹配时返回错误，不得继续使用宿主回调表。

## 导出符号

```c
Z2Z_PLUGIN_EXPORT const Z2zPluginInfo* z2z_plugin_query(void);
Z2Z_PLUGIN_EXPORT int z2z_plugin_init(const Z2zHostApi* host);
Z2Z_PLUGIN_EXPORT void z2z_plugin_shutdown(void);
```

- `z2z_plugin_query` 返回插件静态描述；其中 `api_version` 必须为 `Z2Z_PLUGIN_API_VERSION`。
- `z2z_plugin_init` 在宿主主线程调用；返回 `Z2Z_PLUGIN_OK` 表示初始化成功。
- `z2z_plugin_shutdown` 负责释放插件资源并注销自身注册的动作。

## 宿主能力

`Z2zHostApi` 仅提供以下 C 函数指针：

| 回调 | 说明 |
| --- | --- |
| `log_message` | 写入宿主诊断日志，宿主统一脱敏、限频、控制台输出 |
| `get_runtime_state` | 读取版本、画布尺寸/FPS、场景数、录屏/推流/虚拟摄像机状态、多音轨开关 |
| `register_hotkey_action` | 注册 `plugin.<插件id>.*` 命名空间的热键动作 |
| `set_stream_session_target` | 单向写入本次会话的 `rtmp_url` / `rtmp_key` |
| `request_stream_control` | 请求启动或停止当前推流 |

返回值约定：`Z2Z_PLUGIN_OK`（0）成功，负值为错误；`Z2Z_PLUGIN_UNSUPPORTED` 表示当前宿主未实现该能力。

## 安全边界

- `set_stream_session_target` 是**只写**接口。`Z2zHostApi` 不提供读取本机持久化 `rtmp_key` 的任何函数，也不允许插件从日志、状态结构或配置回读。
- `rtmp_key` 仅在内存中交给本次会话推流器；宿主不将其写入日志、诊断报告或持久化文件。
- `log_message` 由宿主统一执行脱敏（推流码替换、URL 末段掩码），插件不得自行拼接敏感信息。
- 插件不得携带 Qt/CEF/Electron 等重型 UI 框架进入宿主主线程；需要界面时使用宿主后续提供的菜单/设置扩展点。
- 插件回调应尽量短小，禁止在回调内阻塞等待、创建长时间消息循环或直接操作宿主 D3D/ImGui 对象。

## 最小 C 插件骨架

```c
#include "plugin_api.h"

static const Z2zPluginInfo k_info = {
    sizeof(Z2zPluginInfo), Z2Z_PLUGIN_API_VERSION,
    "com.example.demo", "Demo Plugin", "1.0.0", "Example",
    "Minimal z2z plugin", Z2Z_PLUGIN_CAP_HOTKEY_ACTION
};

static const Z2zHostApi* g_host = 0;

static void on_action(void* user_data, const char* action_id) {
    (void)user_data;
    (void)action_id;
    if (g_host && g_host->log_message)
        g_host->log_message(Z2Z_LOG_INFO, "demo", "hotkey action triggered");
}

Z2Z_PLUGIN_EXPORT const Z2zPluginInfo* z2z_plugin_query(void) {
    return &k_info;
}

Z2Z_PLUGIN_EXPORT int z2z_plugin_init(const Z2zHostApi* host) {
    if (!host || host->struct_size < sizeof(Z2zHostApi) ||
        host->api_version != Z2Z_PLUGIN_API_VERSION)
        return Z2Z_PLUGIN_ERROR;
    g_host = host;
    return host->register_hotkey_action("plugin.com.example.demo.ping",
                                        "Demo Ping", on_action, 0);
}

Z2Z_PLUGIN_EXPORT void z2z_plugin_shutdown(void) {
    g_host = 0;
}
```

## 构建约定

- 插件与宿主均使用 MSVC C/C++ `/MT` 运行时；禁止引入非 Windows 系统 DLL 依赖。
- 插件应独立编译为 DLL，不链接宿主内部 C++ 符号；跨边界只使用本头文件中的 C 类型与函数指针。
