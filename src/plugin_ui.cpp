// ZToZ v0.5.0 —— 插件声明式 UI 构建器、菜单入口、扩展面板与 D3D11 图像纹理管理。
#include "plugin_ui.h"
#include "plugin_manager.h"
#include "i18n.h"

#include "imgui.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace z2z {
namespace {

ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_context = nullptr;

struct UiHostCtx {
    PluginManager* manager = nullptr;
    size_t plugin_index = 0;
    std::string panel_key;
};

struct TextureEntry {
    ID3D11Texture2D* texture = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    int width = 0;
    int height = 0;
    std::string owner_panel;
};

std::unordered_map<std::string, TextureEntry> g_textures;
std::unordered_set<std::string> g_pending_release;

struct ConfirmRequest {
    size_t plugin_index = 0;
    std::string title;
    std::string message;
    std::string ok_label;
    std::string cancel_label;
    Z2zConfirmCallback cb = nullptr;
    void* user_data = nullptr;
};
std::deque<ConfirmRequest> g_confirm_queue;
bool g_confirm_wanted = false;
constexpr const char* kConfirmPopupId = "###z2z_plugin_confirm";

static void release_texture_entry(TextureEntry& entry) {
    if (entry.srv) { entry.srv->Release(); entry.srv = nullptr; }
    if (entry.texture) { entry.texture->Release(); entry.texture = nullptr; }
    entry.width = 0;
    entry.height = 0;
}

static std::string panel_key_for(size_t plugin_index, const std::string& panel_id) {
    const PluginManager& mgr = plugin_manager_instance();
    std::string key = mgr.plugin(plugin_index).id;
    key.push_back('\x1f');
    key += panel_id;
    return key;
}

static void queue_panel_texture_release(const std::string& owner_panel) {
    for (const auto& kv : g_textures) {
        if (kv.second.owner_panel == owner_panel) g_pending_release.insert(kv.first);
    }
}

static void process_pending_texture_releases() {
    if (g_pending_release.empty()) return;
    for (const auto& key : g_pending_release) {
        auto it = g_textures.find(key);
        if (it == g_textures.end()) continue;
        release_texture_entry(it->second);
        g_textures.erase(it);
    }
    g_pending_release.clear();
}

// ---- 声明式 UI 回调 ----
static void ui_text(Z2zUiCtx* /*ui*/, const char* utf8) {
    if (!utf8) return;
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(utf8);
    ImGui::PopTextWrapPos();
}

static void ui_text_colored(Z2zUiCtx* /*ui*/, uint32_t rgba, const char* utf8) {
    if (!utf8) return;
    const float inv = 1.0f / 255.0f;
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(ImVec4((float)((rgba >> 24) & 0xFFu) * inv,
                              (float)((rgba >> 16) & 0xFFu) * inv,
                              (float)((rgba >> 8) & 0xFFu) * inv,
                              (float)(rgba & 0xFFu) * inv),
                       "%s", utf8);
    ImGui::PopTextWrapPos();
}

static void ui_separator(Z2zUiCtx* /*ui*/) {
    ImGui::Separator();
}

static void ui_same_line(Z2zUiCtx* /*ui*/) {
    ImGui::SameLine();
}

static int ui_collapsing_header(Z2zUiCtx* /*ui*/, const char* id, const char* label) {
    if (!id || !label) return 0;
    ImGui::PushID(id);
    const bool open = ImGui::CollapsingHeader(label);
    ImGui::PopID();
    return open ? 1 : 0;
}

static int ui_button(Z2zUiCtx* /*ui*/, const char* id, const char* label) {
    if (!id || !label) return 0;
    ImGui::PushID(id);
    const bool clicked = ImGui::Button(label);
    ImGui::PopID();
    return clicked ? 1 : 0;
}

static int ui_checkbox(Z2zUiCtx* /*ui*/, const char* id, const char* label, int* val) {
    if (!id || !label || !val) return 0;
    ImGui::PushID(id);
    bool checked = (*val != 0);
    const bool changed = ImGui::Checkbox(label, &checked);
    if (changed) *val = checked ? 1 : 0;
    ImGui::PopID();
    return changed ? 1 : 0;
}

static int ui_input_text(Z2zUiCtx* /*ui*/, const char* id, const char* label,
                         char* buf, size_t buf_size, uint32_t flags) {
    if (!id || !label || !buf || buf_size == 0) return 0;
    ImGuiInputTextFlags imgui_flags = 0;
    if (flags & Z2Z_INPUT_TEXT_PASSWORD) imgui_flags |= ImGuiInputTextFlags_Password;
    ImGui::PushID(id);
    const bool changed = ImGui::InputText(label, buf, buf_size, imgui_flags);
    ImGui::PopID();
    return changed ? 1 : 0;
}

static int ui_slider_float(Z2zUiCtx* /*ui*/, const char* id, const char* label,
                           float* val, float min_v, float max_v, const char* fmt) {
    if (!id || !label || !val || !(max_v > min_v)) return 0;
    ImGui::PushID(id);
    const bool changed = ImGui::SliderFloat(label, val, min_v, max_v, fmt ? fmt : "%.3f");
    ImGui::PopID();
    return changed ? 1 : 0;
}

static int ui_slider_int(Z2zUiCtx* /*ui*/, const char* id, const char* label,
                         int* val, int min_v, int max_v, const char* fmt) {
    if (!id || !label || !val || max_v <= min_v) return 0;
    ImGui::PushID(id);
    const bool changed = ImGui::SliderInt(label, val, min_v, max_v, fmt ? fmt : "%d");
    ImGui::PopID();
    return changed ? 1 : 0;
}

static int ui_combo(Z2zUiCtx* /*ui*/, const char* id, const char* label,
                    int* cur_idx, const char* const* items, int item_count) {
    if (!id || !label || !cur_idx || !items || item_count <= 0) return 0;
    ImGui::PushID(id);
    const bool changed = ImGui::Combo(label, cur_idx, items, item_count);
    ImGui::PopID();
    return changed ? 1 : 0;
}

static int ui_image_rgba(Z2zUiCtx* ui, const char* image_key, const uint8_t* rgba_pixels,
                         int width, int height, float display_w, float display_h) {
    if (!ui || !ui->host || !image_key || !image_key[0] || !g_device || !g_context) return 0;
    UiHostCtx* host = static_cast<UiHostCtx*>(ui->host);
    if (!host || !host->manager) return 0;

    std::string key = host->panel_key;
    key.push_back('\x1e');
    key += image_key;

    TextureEntry* entry = nullptr;
    if (rgba_pixels) {
        if (width <= 0 || height <= 0 || width > 8192 || height > 8192) return 0;
        auto it = g_textures.find(key);
        if (it != g_textures.end() &&
            (it->second.width != width || it->second.height != height)) {
            release_texture_entry(it->second);
            g_textures.erase(it);
            it = g_textures.end();
        }
        if (it == g_textures.end()) {
            TextureEntry created;
            created.owner_panel = host->panel_key;
            created.width = width;
            created.height = height;

            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = (UINT)width;
            desc.Height = (UINT)height;
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(g_device->CreateTexture2D(&desc, nullptr, &created.texture)) ||
                !created.texture) {
                return 0;
            }
            D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc{};
            srv_desc.Format = desc.Format;
            srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srv_desc.Texture2D.MostDetailedMip = 0;
            srv_desc.Texture2D.MipLevels = 1;
            if (FAILED(g_device->CreateShaderResourceView(created.texture, &srv_desc, &created.srv)) ||
                !created.srv) {
                created.texture->Release();
                return 0;
            }
            it = g_textures.emplace(key, std::move(created)).first;
        }
        g_context->UpdateSubresource(it->second.texture, 0, nullptr, rgba_pixels,
                                     (UINT)width * 4u, 0);
        g_pending_release.erase(key);
        entry = &it->second;
    } else {
        auto it = g_textures.find(key);
        if (it == g_textures.end()) return 0;
        entry = &it->second;
    }

    float w = (display_w > 0.0f) ? display_w : (float)entry->width;
    float h = (display_h > 0.0f) ? display_h : (float)entry->height;
    if (w <= 0.0f || h <= 0.0f) return 0;
    // ImTextureID 在本项目 ImGui 1.93 中为 ImU64；沿用 ui_preview.cpp 的转换方式。
    ImGui::Image((ImTextureID)entry->srv, ImVec2(w, h));
    return 1;
}

const Z2zUiApi kUiApi = {
    (uint32_t)sizeof(Z2zUiApi), Z2Z_PLUGIN_API_VERSION,
    &ui_text, &ui_text_colored, &ui_separator, &ui_same_line,
    &ui_collapsing_header, &ui_button, &ui_checkbox, &ui_input_text,
    &ui_slider_float, &ui_slider_int, &ui_combo, &ui_image_rgba
};

static bool has_top_bar_items(const PluginManager& mgr, size_t plugin_index) {
    for (const auto& menu : mgr.menus()) {
        if (menu.plugin_index == plugin_index && menu.location == Z2Z_MENU_TOP_BAR &&
            !menu.separator) {
            return true;
        }
    }
    return false;
}

} // namespace

bool plugin_ui_init(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    g_device = dev;
    g_context = ctx;
    return g_device != nullptr && g_context != nullptr;
}

void plugin_ui_shutdown() {
    plugin_ui_release_all_textures();
    g_confirm_queue.clear();
    g_confirm_wanted = false;
    g_device = nullptr;
    g_context = nullptr;
}

void plugin_ui_release_all_textures() {
    for (auto& kv : g_textures) release_texture_entry(kv.second);
    g_textures.clear();
    g_pending_release.clear();
}

void plugin_ui_new_frame() {
    process_pending_texture_releases();
}

int plugin_ui_enqueue_confirm(size_t plugin_index, const char* title, const char* message,
                              const char* ok_label, const char* cancel_label,
                              Z2zConfirmCallback cb, void* user_data) {
    if (!title || !message || !cb) return Z2Z_PLUGIN_ERROR;
    ConfirmRequest r;
    r.plugin_index = plugin_index;
    r.title = title;
    r.message = message;
    r.ok_label = (ok_label && ok_label[0]) ? ok_label : tr("btn.ok");
    r.cancel_label = (cancel_label && cancel_label[0]) ? cancel_label : tr("btn.cancel");
    r.cb = cb;
    r.user_data = user_data;
    g_confirm_queue.push_back(std::move(r));
    return Z2Z_PLUGIN_OK;
}

void plugin_ui_render_confirm_dialogs() {
    ImGuiViewport* main_vp = ImGui::GetMainViewport();
    if (!main_vp) return;

    // 队列已空但旧弹窗仍在：必须显式 CloseCurrentPopup，否则 ImGui 的模态遮罩会永久保留。
    if (g_confirm_queue.empty()) {
        if (ImGui::IsPopupOpen(kConfirmPopupId)) {
            bool open = true;
            ImGui::SetNextWindowViewport(main_vp->ID);
            ImGui::SetNextWindowPos(main_vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
            ImGui::SetNextWindowSizeConstraints(ImVec2(360.0f, 0.0f), ImVec2(560.0f, 400.0f));
            if (ImGui::BeginPopupModal(kConfirmPopupId, &open,
                                       ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
                ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
        }
        g_confirm_wanted = false;
        return;
    }

    const ConfirmRequest& req = g_confirm_queue.front();
    std::string popup_id = req.title + kConfirmPopupId;
    bool open = true;
    bool handled = false;
    int result = 0;

    // 每个请求只 OpenPopup 一次；连续队列在下一次渲染重新打开。
    if (!g_confirm_wanted) {
        ImGui::OpenPopup(kConfirmPopupId);
        g_confirm_wanted = true;
    }

    // 强制绑定主视口并居中，避免 ViewportsEnable 下弹窗掉到浮动插件视口/屏幕外。
    z2z_prepare_modal_center();
    ImGui::SetNextWindowSizeConstraints(ImVec2(420.0f, 0.0f), ImVec2(580.0f, 460.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f, 14.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10.0f, 10.0f));
    if (ImGui::BeginPopupModal(popup_id.c_str(), &open,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        z2z_clamp_floating_window();
        ImGui::TextWrapped("%s", req.message.c_str());
        ImGui::Spacing();
        ImGui::Separator();
        if (ImGui::Button(req.ok_label.c_str())) {
            result = 1;
            handled = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(req.cancel_label.c_str())) {
            result = 0;
            handled = true;
            ImGui::CloseCurrentPopup();
        }
        if (!handled && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            result = 0;
            handled = true;
            ImGui::CloseCurrentPopup();
        }
        if (!open) {
            if (!handled) result = 0;
            handled = true;
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);

    if (handled) {
        ConfirmRequest done = std::move(g_confirm_queue.front());
        g_confirm_queue.pop_front();
        // 下一次渲染必须重新 OpenPopup 才能弹出队列中的下一项。
        g_confirm_wanted = false;
        plugin_manager_instance().invoke_confirm_callback(done.plugin_index, done.cb,
                                                          done.user_data, result);
    }
}

void plugin_ui_build_tools_menu() {
    PluginManager& mgr = plugin_manager_instance();
    if (!ImGui::BeginMenu(tr("menu.tools"))) return;

    bool any = false;
    bool pending_separator = false;
    const size_t menu_count = mgr.menus().size();
    for (size_t i = 0; i < menu_count && i < mgr.menus().size(); ++i) {
        const PluginManager::MenuRecord menu = mgr.menus()[i];
        if (menu.location != Z2Z_MENU_TOOLS) continue;
        if (!mgr.plugin_loaded(menu.plugin_index)) continue;
        if (menu.separator) {
            if (any) pending_separator = true;
            continue;
        }
        if (pending_separator) {
            ImGui::Separator();
            pending_separator = false;
        }
        std::string label = menu.label;
        label += "##";
        label += menu.id;
        if (ImGui::MenuItem(label.c_str(), nullptr, false, menu.enabled)) {
            mgr.invoke_menu(i);
        }
        any = true;
    }
    if (!any) {
        ImGui::MenuItem(tr("plugins.no_tools"), nullptr, false, false);
    }
    ImGui::EndMenu();
}

void plugin_ui_build_top_menus() {
    PluginManager& mgr = plugin_manager_instance();
    const size_t plugin_count = mgr.plugins_count();
    const size_t menu_count = mgr.menus().size();
    for (size_t pi = 0; pi < plugin_count; ++pi) {
        if (!mgr.plugin_top_menu(pi) || !mgr.plugin_loaded(pi)) continue;
        if (!has_top_bar_items(mgr, pi)) continue;

        const PluginManager::PluginRecord& rec = mgr.plugin(pi);
        std::string title = rec.name;
        title += "##plugin_top_";
        title += rec.id;
        if (!ImGui::BeginMenu(title.c_str())) continue;

        bool any = false;
        bool pending_separator = false;
        for (size_t mi = 0; mi < menu_count && mi < mgr.menus().size(); ++mi) {
            const PluginManager::MenuRecord menu = mgr.menus()[mi];
            if (menu.plugin_index != pi || menu.location != Z2Z_MENU_TOP_BAR) continue;
            if (!mgr.plugin_loaded(pi)) break;
            if (menu.separator) {
                if (any) pending_separator = true;
                continue;
            }
            if (pending_separator) {
                ImGui::Separator();
                pending_separator = false;
            }
            std::string label = menu.label;
            label += "##";
            label += menu.id;
            if (ImGui::MenuItem(label.c_str(), nullptr, false, menu.enabled)) {
                mgr.invoke_menu(mi);
            }
            any = true;
        }
        ImGui::EndMenu();
    }
}

void plugin_ui_build_view_extensions_menu() {
    PluginManager& mgr = plugin_manager_instance();
    if (!ImGui::BeginMenu(tr("menu.extensions"))) return;

    bool any = false;
    const size_t panel_count = mgr.panels().size();
    for (size_t i = 0; i < panel_count && i < mgr.panels().size(); ++i) {
        const PluginManager::PanelRecord panel = mgr.panels()[i];
        if (panel.popup) continue;
        if (!mgr.plugin_loaded(panel.plugin_index)) continue;
        bool visible = panel.visible;
        std::string label = panel.title;
        label += "##plugin_panel_toggle_";
        label += mgr.plugin(panel.plugin_index).id;
        label.push_back('_');
        label += panel.id;
        if (ImGui::MenuItem(label.c_str(), nullptr, &visible)) {
            mgr.set_panel_visible(i, visible);
        }
        any = true;
    }
    if (!any) {
        ImGui::MenuItem(tr("plugins.no_panels"), nullptr, false, false);
    }
    ImGui::EndMenu();
}

void plugin_ui_render_panels() {
    PluginManager& mgr = plugin_manager_instance();
    const size_t panel_count = mgr.panels().size();
    for (size_t i = 0; i < panel_count && i < mgr.panels().size(); ++i) {
        const PluginManager::PanelRecord panel = mgr.panels()[i];
        if (panel.plugin_index >= mgr.plugins_count()) continue;
        const std::string panel_key = panel_key_for(panel.plugin_index, panel.id);

        if (!mgr.plugin_loaded(panel.plugin_index)) {
            if (panel.visible) mgr.set_panel_visible(i, false);
            queue_panel_texture_release(panel_key);
            continue;
        }
        if (!panel.visible) {
            queue_panel_texture_release(panel_key);
            continue;
        }

        UiHostCtx host;
        host.manager = &mgr;
        host.plugin_index = panel.plugin_index;
        host.panel_key = panel_key;

        Z2zUiCtx ui_ctx{};
        ui_ctx.struct_size = (uint32_t)sizeof(Z2zUiCtx);
        ui_ctx.api_version = Z2Z_PLUGIN_API_VERSION;
        ui_ctx.api = &kUiApi;
        ui_ctx.host = &host;

        std::string title = panel.title;
        title += "##plugin_panel_";
        title += mgr.plugin(panel.plugin_index).id;
        title.push_back('_');
        title += panel.id;

        bool open = true;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 6.0f));
        if (panel.popup) {
            ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(),
                                    ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
            ImGui::SetNextWindowSize(ImVec2(panel.width, panel.height), ImGuiCond_FirstUseEver);
            if (ImGui::Begin(title.c_str(), &open,
                             ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse)) {
                z2z_clamp_floating_window();
                mgr.invoke_panel_render(i, &ui_ctx);
            }
            ImGui::End();
        } else {
            ImGui::SetNextWindowSize(ImVec2(panel.width, panel.height), ImGuiCond_FirstUseEver);
            if (ImGui::Begin(title.c_str(), &open)) {
                z2z_clamp_floating_window();
                mgr.invoke_panel_render(i, &ui_ctx);
            }
            ImGui::End();
        }
        ImGui::PopStyleVar(2);

        const bool still_loaded = mgr.plugin_loaded(panel.plugin_index);
        const bool manager_visible = (i < mgr.panels().size()) ? mgr.panels()[i].visible : false;
        if (!open || !manager_visible || !still_loaded) {
            if (i < mgr.panels().size() && mgr.panels()[i].visible) {
                mgr.set_panel_visible(i, false);
            }
            queue_panel_texture_release(panel_key);
        }
    }
}

} // namespace z2z
