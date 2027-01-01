#pragma once
// ZToZ v0.5.0 —— 插件声明式 UI、菜单入口、扩展面板与 D3D11 图像纹理管理。
#include <d3d11.h>
#include "plugin_api.h"

namespace z2z {

bool plugin_ui_init(ID3D11Device* dev, ID3D11DeviceContext* ctx);
void plugin_ui_shutdown();

// 释放所有插件图像纹理（进程退出、插件卸载前调用；调用时 D3D11 设备仍须有效）。
void plugin_ui_release_all_textures();

// 帧首处理上一帧遗留的纹理释放请求（当前帧不释放上一帧仍被引用的 SRV）。
void plugin_ui_new_frame();

// 以下函数在 Dear ImGui 菜单栏/主工作区上下文内调用。
void plugin_ui_build_tools_menu();
void plugin_ui_build_top_menus();
void plugin_ui_build_view_extensions_menu();
void plugin_ui_render_panels();

// 5.0-C1：非阻塞确认弹窗队列与渲染（由 ui.cpp 每帧在安全位置调用）。
int plugin_ui_enqueue_confirm(size_t plugin_index, const char* title, const char* message,
                              const char* ok_label, const char* cancel_label,
                              Z2zConfirmCallback cb, void* user_data);
void plugin_ui_render_confirm_dialogs();

// 多视口防飘屏：模态弹窗先绑定主视口并居中；任何非停靠窗口 Begin 后可调用钳位。
void z2z_prepare_modal_center();
void z2z_clamp_floating_window();

} // namespace z2z
