# ZToZ 插件 SDK

本目录是 ZToZ v0.5.0 的原生 C 插件 SDK。插件是独立 DLL，通过纯 C ABI（`Z2Z_PLUGIN_API_VERSION = 1`）接入宿主；不跨 DLL 传递 C++ STL 或 `ImGuiContext*`。

## 1. 插件目录结构

宿主只扫描 `<exe_dir>\plugins\` 下的一层子目录：

```text
plugins\
  <plugin_id>\
    manifest.json
    <entry>.dll
```

- 目录名必须与 `manifest.json` 的 `id` 一致，建议使用反向域名（例如 `com.z2z.custom_source`）。
- 宿主用 `LoadLibraryExW` 的 `DLL_LOAD_DIR | DEFAULT_DIRS` 方式加载，插件私有 DLL 留在自身目录内。
- 加载失败、初始化返回负值或回调触发硬件异常时，宿主只隔离该插件并记录诊断日志。

## 2. manifest.json

```json
{
  "id": "com.example.plugin",
  "name": "Example Plugin",
  "version": "1.0.0",
  "author": "ZToZ",
  "description": "Short description",
  "entry": "example.dll",
  "api_version": 1,
  "top_menu": false
}
```

- 必填：`id`、`name`、`version`、`entry`、`api_version`；建议同时填写 `author` 与 `description`。
- `entry` 指向同目录 DLL 文件名。
- `api_version` 必须为 `1`。
- `top_menu` 为 `true` 时才允许注册顶栏插件一级菜单下的子项；工具菜单项不受该限制。 
- `id` 需唯一；禁用插件通过 `config.json` 的 `disabled_plugins` 控制。

## 3. 单头文件接入

插件源码只需引入 SDK 的单一头文件：

```c
#include "../../../src/plugin_api.h"
```

导出入口固定为：

```c
const Z2zPluginInfo* Z2Z_CALL z2z_plugin_query(void);
int Z2Z_CALL z2z_plugin_init(const Z2zHostApi* host);
void Z2Z_CALL z2z_plugin_shutdown(void);
```

`z2z_plugin_init` 必须核对 `host->api_version == Z2Z_PLUGIN_API_VERSION` 与 `host->struct_size >= sizeof(Z2zHostApi)`。宿主结构体保持尾部追加式扩展；`hello_tool`、`orbit_motion`、`custom_source` 三个样板无需修改即可继续编译和加载。

完整接口字段、对象生命周期与示例见 [docs/PLUGIN_API.md](../docs/PLUGIN_API.md)。

## 4. 三个样板

| 样板 | 目录 | 作用 | 主要接口 |
| --- | --- | --- | --- |
| `hello_tool` | `samples/hello_tool/` | 最小插件：工具菜单、顶栏菜单、面板、弹窗、128×128 图像 | `register_menu_item` / `register_panel` / `UiApi` |
| `orbit_motion` | `samples/orbit_motion/` | 图层组件：3D 运行时运动 + 托管 HLSL 扫描线 | `register_component` / `on_tick` / `hlsl_pixel_body` / `on_prepare_shader` |
| `custom_source` | `samples/custom_source/` | 自定义源：640×360 动态滚动彩条 + 工具菜单动态更新/确认弹窗 | `register_source` / `source_submit_video` / `update_menu_item` / `show_confirm_dialog` |

三个样板全部是纯 C、零第三方依赖，使用相同的 MSVC 参数：

```text
cl /nologo /TC /W4 /utf-8 /MT /LD /I "..\..\..\src" <sample>.c /Fe:<sample>.dll
```

各目录自带 `build_sample.bat`。构建完成后，将生成的 DLL 和同目录 `manifest.json` 复制到：

```text
plugins\<manifest.id>\
```

重启 ZToZ 即可在对应入口看到插件（`custom_source` 位于「+ 添加」的“插件源”分组和「工具」菜单）。

## 5. 运行与隔离约定

- 宿主所有插件回调都在主线程发起；插件不得阻塞主线程或长时间占用渲染线程。
- 除 `source_submit_video` / `source_submit_audio` 外，其余宿主 API 须在主线程调用；后台线程建议把结果写入锁保护队列，回到主线程后再调用宿主 API。
- C++ 插件的异常不得跨越 `/MT` DLL 边界；自建工作线程必须在线程入口用顶层 `try/catch` 兜底，并在 `APP_CLOSING` / `z2z_plugin_shutdown` / `destroy` 中停止并 `join`。
- 组件实例与自定义源实例由宿主按图层/工程生命周期创建与销毁；插件后台线程必须在 `destroy` 中停止并回收。
- `source_submit_video` 可从插件工作线程或 `on_tick` 调用；宿主校验尺寸/stride、双缓冲暂存，并在主渲染线程上传 BGRA8 动态纹理。
- `source_submit_audio` 同样线程安全；宿主做有限化清洗、必要时线性重采样到 48 kHz，并使用有界环形缓冲。
- 所有宿主提交接口在销毁后使用旧 `source_handle` 会被安全拒绝。
- `open_url` 仅接受 `http://` / `https://`；其他协议与本地路径会被拒绝。
- 确认弹窗通过 `show_confirm_dialog` 非阻塞排队，用户确定/取消/关闭后在主线程回调插件。

## 6. 官方实战插件参考

真实项目示例见 [YakumoZn/ZToZ-Bilibili-Live](https://github.com/YakumoZn/ZToZ-Bilibili-Live)（B 站直播插件，展示认证缓存、推流参数提交、面板/确认弹窗与宿主事件集成）。
