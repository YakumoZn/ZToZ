#include "ui_internal.h"
#include "capture.h"
#include "game_capture.h"
#include "window_capture.h"
#include "camera_source.h"
#include "image.h"
#include "plugin_manager.h"
#include <commdlg.h>
#include <unordered_set>

namespace z2z {

// 供 ui_properties.cpp 的插件源属性编辑创建/替换源使用（ui_build 先建图层面板）。
SourceRegistry* g_ui_source_registry = nullptr;
std::vector<std::shared_ptr<Z2ZSource>>* g_ui_source_list = nullptr;

struct PendingPluginSourceAdd {
    SourceId id = 0;
    float w = 640.0f;
    float h = 360.0f;
    bool audio_only = false;
    bool plugin_source = true;
};
static PendingPluginSourceAdd g_pending_plugin_source;

const char* layer_type_tag(const Layer* l) {
    if (l->is_null) return "[Null]";
    if (l->is_audio) return "[Aud]";
    if (l->is_text) return "[Txt]";
    if (l->is_browser) return "[Web]";
    if (l->is_media) return "[Med]";
    if (l->is_solid) return "[Sol]";
    if (l->is_comp) return "[Comp]";
    if (l->is_window) return "[Win]";
    if (l->is_game) return "[Game]";
    if (l->is_camera) return "[Cam]";
    if (l->is_plugin_source || (l->source && l->source->source_is_plugin())) return "[Plug]";
    return "[Img]";
}

void layer_parent_combo(Scene& scene, Layer* l, CompositionCommandQueue& queue) {
    std::string label = tr("prop.parent_none");
    if (l->parent_id != 0) {
        auto p = scene.layer(l->parent_id);
        if (p) label = std::to_string(p->id) + ": " + p->name;
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##parent", label.c_str())) {
        if (ImGui::Selectable(tr("prop.parent_none"), l->parent_id == 0)) {
            if (l->parent_id != 0) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetParent; c.layer = l->id; c.parent = 0;
                queue.push(c);
            }
        }
        for (auto& other : scene.layers()) {
            if (other->id == l->id) continue;
            if (scene.would_create_cycle(l->id, other->id)) continue;
            std::string l2 = std::to_string(other->id) + ": " + other->name;
            if (ImGui::Selectable(l2.c_str(), l->parent_id == other->id)) {
                if (l->parent_id != other->id) {
                    CompositionCommand c; c.type = CompositionCommand::Type::SetParent; c.layer = l->id; c.parent = other->id;
                    queue.push(c);
                }
            }
        }
        ImGui::EndCombo();
    }
}

void camera_parent_combo(Scene& scene, CompositionCommandQueue& queue) {
    std::string label = tr("prop.parent_none");
    if (scene.camera.parent_id != 0) {
        auto p = scene.layer(scene.camera.parent_id);
        if (p) label = std::to_string(p->id) + ": " + p->name;
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##cam_parent", label.c_str())) {
        if (ImGui::Selectable(tr("prop.parent_none"), scene.camera.parent_id == 0)) {
            if (scene.camera.parent_id != 0) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetCameraParent; c.parent = 0;
                queue.push(c);
            }
        }
        for (auto& other : scene.layers()) {
            std::string l2 = std::to_string(other->id) + ": " + other->name;
            if (ImGui::Selectable(l2.c_str(), scene.camera.parent_id == other->id)) {
                if (scene.camera.parent_id != other->id) {
                    CompositionCommand c; c.type = CompositionCommand::Type::SetCameraParent; c.parent = other->id;
                    queue.push(c);
                }
            }
        }
        ImGui::EndCombo();
    }
}

// ---- 统一新建图层弹窗 ----
// 类型编码：0=Null 1=Solid 2=Text 3=Media 4=Browser 5=Display 6=Window 7=Game 8=AudioDesktop 10=AudioProcess 11=Comp 12=Image 13=ReuseSource
static std::string auto_name(const Scene& scene, const std::string& base) {
    int max_n = 0;
    for (auto& l : scene.layers()) {
        if (l->name == base) { if (max_n < 1) max_n = 1; continue; }
        if (l->name.rfind(base + " ", 0) == 0) {
            int n = atoi(l->name.c_str() + base.size() + 1);
            if (n > max_n) max_n = n;
        }
    }
    return (max_n == 0) ? base : (base + " " + std::to_string(max_n + 1));
}

static void open_create_modal(UIState& st, Scene& scene, int type, const std::string& base) {
    st.create_layer_type = type;
    st.create_layer_visible = true;
    st.create_pre_source = 0;
    st.create_pre_nested = 0;
    st.create_pre_image_path.clear();
    std::string nm = auto_name(scene, base);
    snprintf(st.create_layer_name, sizeof(st.create_layer_name), "%s", nm.c_str());
    st.create_modal_open_pending = true;   // 延迟到 BeginPopup 作用域之外再 OpenPopup
    ImGui::CloseCurrentPopup();            // 关闭当前菜单/弹出层，避免叠加
}

static SourceId import_image_path(const wchar_t* path, std::vector<std::shared_ptr<Z2ZSource>>& sources,
                                  SourceRegistry& registry, std::vector<ID3D11ShaderResourceView*>& textures) {
    int iw = 0, ih = 0;
    ID3D11ShaderResourceView* srv = load_image_srv(g_dev, path, &iw, &ih);
    if (!srv) return 0;
    auto s = std::make_shared<StaticSource>();
    s->texture = srv; s->width = iw; s->height = ih;
    std::wstring ws(path);
    size_t slash = ws.find_last_of(L"\\/");
    std::wstring base = (slash == std::wstring::npos) ? ws : ws.substr(slash + 1);
    s->name = to_utf8(base); s->file_path = to_utf8(ws);
    registry.add(s); sources.push_back(s); textures.push_back(srv);
    return s->id;
}

static void build_create_layer_modal(UIState& st, Scene& scene, CompositionCommandQueue& queue,
                                     SourceRegistry& registry,
                                     std::vector<std::shared_ptr<Z2ZSource>>& sources,
                                     std::vector<ID3D11ShaderResourceView*>& textures) {
    if (st.create_layer_type < 0) return;
    std::string modal_id = std::string(tr("layer.create_title")) + "###CreateLayerModal";
    // 延迟 OpenPopup：在 BeginPopup 作用域之外统一触发，规避 ID 栈错位
    if (st.create_modal_open_pending) {
        ImGui::OpenPopup(modal_id.c_str());
        st.create_modal_open_pending = false;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(420, 0), ImVec2(560, 600));
    bool open = true;
    bool close_now = false;
    if (ImGui::BeginPopupModal(modal_id.c_str(), &open, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(-FLT_MIN);
        bool enter = ImGui::InputText("##name", st.create_layer_name, sizeof(st.create_layer_name),
                                      ImGuiInputTextFlags_AutoSelectAll | ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::Checkbox(tr("layer.create_visible"), &st.create_layer_visible);

        bool can_ok = (st.create_layer_name[0] != 0);
        if (st.create_layer_type == 12) {   // 图片：新建本地 + 浏览
            if (ImGui::Button(tr("layer.create_browse"))) {
                wchar_t buf[MAX_PATH] = {};
                OPENFILENAMEW ofn{}; ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = g_hwnd;
                ofn.lpstrFile = buf; ofn.nMaxFile = MAX_PATH;
                ofn.lpstrFilter = L"Images\0*.png;*.jpg;*.jpeg;*.bmp;*.webp;*.gif\0All\0*.*\0";
                ofn.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
                if (GetOpenFileNameW(&ofn)) st.create_pre_image_path = utf8_from_wide(buf);
            }
            ImGui::SameLine();
            if (st.create_pre_image_path.empty()) {
                ImGui::TextUnformatted(tr("layer.create_no_image"));
            } else {
                std::wstring wp = wide_from_utf8(st.create_pre_image_path);
                size_t s = wp.find_last_of(L"\\/");
                std::wstring base = (s == std::wstring::npos) ? wp : wp.substr(s + 1);
                ImGui::TextWrapped("%s", to_utf8(base).c_str());
            }
            can_ok = can_ok && !st.create_pre_image_path.empty();   // 叠加，不覆盖名称校验
        }
        if (st.create_layer_type == 15) {   // 框选区域：选择区域 + 状态摘要
            if (ImGui::Button(tr("region.select"))) {
                st.region_pending = true;   // 主循环框选后自动重开本弹窗（保留草稿）
                ImGui::CloseCurrentPopup();
                st.create_layer_type = -1;
                // 必须先结束当前 BeginPopupModal 的 ID 栈；提前 return 会残留 popup 栈，
                // 框选返回重开弹窗时触发 ImGui 栈错位并崩溃。
                ImGui::EndPopup();
                return;
            }
            ImGui::SameLine();
            if (st.region_draft_valid) {
                ImGui::Text("%s %d · %d × %d", tr("region.monitor_label"), st.region_draft.monitor_index + 1,
                            st.region_draft.right - st.region_draft.left, st.region_draft.bottom - st.region_draft.top);
            } else {
                ImGui::TextDisabled("%s", tr("region.none"));
            }
            can_ok = can_ok && st.region_draft_valid;   // 未选区禁用确定
        }

        ImGui::Separator();
        ImGui::BeginDisabled(!can_ok);
        bool ok_clicked = ImGui::Button(tr("btn.ok"), ImVec2(120, 0));
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(tr("btn.cancel"), ImVec2(120, 0))) close_now = true;
        bool esc = ImGui::IsKeyPressed(ImGuiKey_Escape);
        bool confirm = (enter && can_ok) || (ok_clicked && can_ok);

        if (confirm) {
            CompositionCommand c;
            c.name = st.create_layer_name;
            c.visible = st.create_layer_visible;
            bool deferred = false;
            switch (st.create_layer_type) {
            case 0: c.type = CompositionCommand::Type::AddNull; break;
            case 1: c.type = CompositionCommand::Type::AddSolid; c.solid_color[0]=c.solid_color[1]=c.solid_color[2]=c.solid_color[3]=1.0f; break;
            case 2: c.type = CompositionCommand::Type::AddText; break;
            case 3: st.pending_create_name = st.create_layer_name; st.pending_create_visible = st.create_layer_visible; st.import_media_requested = true; deferred = true; break;
            case 4: c.type = CompositionCommand::Type::AddBrowser; break;
            case 5: for (auto& s : sources) if (dynamic_cast<DxgiCaptureSource*>(s.get())) { c.source = s->id; break; } c.type = CompositionCommand::Type::AddLayer; break;
            case 6: st.pending_create_name = st.create_layer_name; st.pending_create_visible = st.create_layer_visible; st.show_window_picker = true; deferred = true; break;
            case 7: {
                auto g = std::make_shared<GameCaptureSource>(); g->name = c.name;
                if (g->init(g_dev, g_ctx)) { registry.add(g); c.source = g->id; c.type = CompositionCommand::Type::AddGameCapture; }
                else deferred = true;
                break;
            }
            case 8: c.type = CompositionCommand::Type::AddAudio; c.audio_kind = AudioCaptureKind::DesktopLoopback; break;
            case 10: c.type = CompositionCommand::Type::AddAudio; c.audio_kind = AudioCaptureKind::ProcessLoopback; c.audio_device_id = st.create_pre_audio_dev; break;
            case 11: c.type = CompositionCommand::Type::AddComp; c.nested_scene = st.create_pre_nested; break;
            case 12: {
                std::wstring wp = wide_from_utf8(st.create_pre_image_path);
                SourceId sid = import_image_path(wp.c_str(), sources, registry, textures);
                if (sid) { c.type = CompositionCommand::Type::AddLayer; c.source = sid; }
                else deferred = true;
                break;
            }
            case 13: c.type = CompositionCommand::Type::AddLayer; c.source = st.create_pre_source; break;
            case 14: {
                // 摄像头：无设备也必须创建图层；默认优先选首个名称不含 Z2z 的设备（防套娃）
                auto devs = CameraSource::enumerate_devices();
                std::string symlink, fname;
                for (auto& d : devs)
                    if (d.friendly_name.find("Z2z") == std::string::npos) { symlink = d.symbolic_link; fname = d.friendly_name; break; }
                if (symlink.empty() && !devs.empty()) { symlink = devs[0].symbolic_link; fname = devs[0].friendly_name; }
                std::printf("[cam] enumerated %zu devices", devs.size());
                for (auto& d : devs) std::printf("  [%s]", d.friendly_name.c_str());
                std::printf("\n");
                int mw = 1280, mh = 720, mfps = 30;
                if (!symlink.empty()) {
                    auto modes = CameraSource::enumerate_modes(symlink);
                    for (auto& m : modes)
                        if (m.height <= 1080 && m.fps >= 30) { mw = m.width; mh = m.height; mfps = m.fps; break; }
                }
                c.type = CompositionCommand::Type::AddCamera;
                c.camera_props.symbolic_link = symlink;
                c.camera_props.friendly_name = fname;
                c.camera_props.width = mw; c.camera_props.height = mh; c.camera_props.fps = mfps;
                c.camera_props.mirror_x = true;
                if (symlink.empty()) {
                    snprintf(st.status_msg, sizeof(st.status_msg), "%s", tr("camera.no_device"));
                    st.status_msg_until = ImGui::GetTime() + 4.0;
                }
                break;
            }
            case 15: {   // 框选区域：主循环 region_confirm 创建（始终新建图层，不覆盖已有桌面层）
                if (st.region_draft_valid) st.region_confirm = true;
                deferred = true;   // 不向队列推默认 Set2D 空命令
                break;
            }
            default: deferred = true; break;
            }
            if (!deferred) queue.push(c);
            close_now = true;
        }

        if (close_now || esc || !open) {
            ImGui::CloseCurrentPopup();
            st.create_layer_type = -1;
        }
        ImGui::EndPopup();
    }
    if (!open) { ImGui::CloseCurrentPopup(); st.create_layer_type = -1; }
}

void build_layers_panel(UIState& st, Scene& scene, SceneCollection& collection,
                        CompositionCommandQueue& queue,
                        std::vector<std::shared_ptr<Z2ZSource>>& sources,
                        SourceRegistry& registry,
                        std::vector<ID3D11ShaderResourceView*>& textures) {
    ImGui::Begin(win_title("panel.layers", "PanelLayers").c_str(), &st.show_layers);
    g_ui_source_registry = &registry;
    g_ui_source_list = &sources;
    ui_process_chroma_eyedropper(st, scene, queue, ImGui::GetCurrentContext()->HoveredWindow == nullptr);

    // AddLayer 命令按通用 300px 布局建层；插件源在下一帧按 descriptor 默认尺寸与居中修正一次。
    if (g_pending_plugin_source.id != 0) {
        for (auto& l : scene.layers()) {
            if (!l->source || l->source->id != g_pending_plugin_source.id) continue;
            l->w = g_pending_plugin_source.w > 1.0f ? g_pending_plugin_source.w : 640.0f;
            l->h = g_pending_plugin_source.h > 1.0f ? g_pending_plugin_source.h : 360.0f;
            l->x = ((float)scene.width - l->w) * 0.5f;
            l->y = ((float)scene.height - l->h) * 0.5f;
            l->is_plugin_source = g_pending_plugin_source.plugin_source;
            if (g_pending_plugin_source.audio_only) l->is_audio = true;
            if (auto* ps = dynamic_cast<PluginSource*>(l->source.get())) {
                l->plugin_source_plugin_id = ps->plugin_id();
                l->plugin_source_id = ps->source_id();
                l->plugin_source_params = ps->params();
            }
            g_pending_plugin_source.id = 0;
            break;
        }
    }

    const auto& layers = scene.layers();
    if (ImGui::BeginTable("##layers", 6,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp,
                          ImVec2(0.0f, -ImGui::GetFrameHeightWithSpacing() * 2.0f))) {
        // 锁列按当前语言表头实际宽度留足内边距；多出的宽度从父级列让出，保持名称列宽度不被压缩。
        const float lock_col_w = ImGui::CalcTextSize(tr("layer.col_lock")).x + 16.0f;
        const float lock_extra = lock_col_w > 36.0f ? lock_col_w - 36.0f : 0.0f;
        const float lock_w = 36.0f + lock_extra;
        const float parent_col_w = 110.0f - lock_extra;
        ImGui::TableSetupColumn(tr("layer.col_name"), ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(tr("layer.col_parent"), ImGuiTableColumnFlags_WidthFixed, parent_col_w);
        ImGui::TableSetupColumn(tr("layer.col_3d"), ImGuiTableColumnFlags_WidthFixed, 30.0f);
        ImGui::TableSetupColumn(tr("layer.col_vis"), ImGuiTableColumnFlags_WidthFixed, 30.0f);
        ImGui::TableSetupColumn(tr("layer.col_lock"), ImGuiTableColumnFlags_WidthFixed, lock_w);
        ImGui::TableSetupColumn("##ops", ImGuiTableColumnFlags_WidthFixed, 26.0f);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();

        // ---- 第 1 行：主摄像机（天然 3D、强制可见、不可锁定/删除、禁用拖拽）----
        ImGui::TableNextRow();
        ImGui::PushID(-1);   // 摄像机专用 ID 作用域，与图层 id 区分
        ImGui::TableNextColumn();
        bool cam_sel = st.camera_selected;
        if (ImGui::Selectable(tr("camera.main"), cam_sel,
                              ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap)) {
            st.camera_selected = true; st.selected = 0;
        }
        ImGui::TableNextColumn();
        camera_parent_combo(scene, queue);   // 父级下拉：与普通图层一致
        ImGui::PopID();

        for (size_t i = 0; i < layers.size(); ++i) {
            auto& l = layers[i];
            ImGui::TableNextRow();
            ImGui::PushID((int)l->id);

            // 列 1：类型 + 名称（可选中 + 拖拽排序；AllowOverlap 让同行后续控件可点击）
            ImGui::TableNextColumn();
            bool selected = (l->id == st.selected && !st.camera_selected);
            std::string label = std::string(layer_type_tag(l.get())) + " " + l->name;
            if (ImGui::Selectable(label.c_str(), selected,
                                  ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap)) {
                st.selected = l->id; st.camera_selected = false;
            }
            if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoDisableHover)) {
                ImGui::SetDragDropPayload("LAYER", &l->id, sizeof(LayerId));
                ImGui::Text("%s", label.c_str());
                ImGui::EndDragDropSource();
            }
            if (ImGui::BeginDragDropTarget()) {
                const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("LAYER");
                if (pl && pl->DataSize == sizeof(LayerId)) {
                    LayerId src = *(const LayerId*)pl->Data;
                    if (src != l->id) {
                        CompositionCommand c; c.type = CompositionCommand::Type::MoveLayerTo; c.layer = src; c.index = (int)i;
                        queue.push(c);
                    }
                }
                ImGui::EndDragDropTarget();
            }

            // 列 2：父级（AE 式列表内下拉）
            ImGui::TableNextColumn();
            layer_parent_combo(scene, l.get(), queue);

            // 列 3：3D
            ImGui::TableNextColumn();
            bool is3d = l->is_3d;
            if (ImGui::Checkbox("##3d", &is3d)) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetIs3D; c.layer = l->id; c.flag = is3d;
                queue.push(c);
            }

            // 列 4：Vis
            ImGui::TableNextColumn();
            bool vis = l->visible;
            if (ImGui::Checkbox("##vis", &vis)) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetVisible; c.layer = l->id; c.flag = vis;
                queue.push(c);
            }
            ImGui::SetItemTooltip("%s", tr("layer.vis.tip"));

            // 列 5：Lock
            ImGui::TableNextColumn();
            bool lk = l->locked;
            if (ImGui::Checkbox("##lock", &lk)) {
                CompositionCommand c; c.type = CompositionCommand::Type::SetLocked; c.layer = l->id; c.flag = lk;
                queue.push(c);
            }
            ImGui::SetItemTooltip("%s", tr("layer.lock.tip"));

            // 列 6：删除
            ImGui::TableNextColumn();
            float btn_sz = ImGui::GetFrameHeight();
            if (ImGui::Button(tr("layer.delete"), ImVec2(btn_sz, 0))) {
                CompositionCommand c; c.type = CompositionCommand::Type::RemoveLayer; c.layer = l->id;
                queue.push(c);
                if (st.selected == l->id) st.selected = 0;
            }
            ImGui::SetItemTooltip("%s", tr("layer.delete.tip"));

            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    ImGui::Separator();
    if (ImGui::Button(tr("btn.add"), ImVec2(-1.0f, 0.0f))) {
        ImGui::OpenPopup("AddLayerPopup");
    }
    if (ImGui::BeginPopup("AddLayerPopup")) {
        if (ImGui::MenuItem(tr("add.display_capture"))) open_create_modal(st, scene, 5, tr("add.display_capture"));
        if (ImGui::MenuItem(tr("add.window_capture"))) open_create_modal(st, scene, 6, tr("add.window_capture"));
        if (ImGui::MenuItem(tr("add.image"))) open_create_modal(st, scene, 12, tr("add.image"));
        if (ImGui::MenuItem(tr("add.null"))) open_create_modal(st, scene, 0, tr("null.default_name"));
        if (ImGui::MenuItem(tr("add.audio_capture"))) open_create_modal(st, scene, 8, tr("add.audio_capture"));
        if (ImGui::MenuItem(tr("add.process_audio"))) { st.process_audio_popup_pending = true; ImGui::CloseCurrentPopup(); }
        if (ImGui::MenuItem(tr("add.solid"))) open_create_modal(st, scene, 1, tr("add.solid"));
        if (ImGui::MenuItem(tr("add.text"))) open_create_modal(st, scene, 2, tr("add.text"));
        if (ImGui::MenuItem(tr("add.media"))) open_create_modal(st, scene, 3, tr("add.media"));
        if (ImGui::MenuItem(tr("add.browser"))) open_create_modal(st, scene, 4, tr("add.browser"));
        if (ImGui::MenuItem(tr("add.game_capture"))) open_create_modal(st, scene, 7, tr("add.game_capture"));
        if (ImGui::MenuItem(tr("add.camera"))) open_create_modal(st, scene, 14, tr("add.camera"));
        if (ImGui::MenuItem(tr("add.region"))) open_create_modal(st, scene, 15, tr("region.capture_name"));
        if (ImGui::BeginMenu(tr("add.comp"))) {
            bool any = false;
            SceneId cur_id = scene.id;
            for (auto& s : collection.scenes) {
                if (s.id == cur_id) continue;
                if (collection.would_create_scene_cycle(cur_id, s.id)) continue;
                any = true;
                if (ImGui::MenuItem(s.name.c_str())) {
                    open_create_modal(st, scene, 11, s.name);
                    st.create_pre_nested = s.id;
                }
            }
            if (!any) ImGui::TextDisabled("%s", tr("add.comp_none"));
            ImGui::EndMenu();
        }
        {
            bool section = false;
            PluginManager& pm = plugin_manager_instance();
            for (const SourceRecord& src : pm.sources()) {
                if (!pm.plugin_loaded(src.plugin_index)) continue;
                if (!section) {
                    ImGui::Separator();
                    ImGui::TextDisabled("%s", tr("source.plugin_sources"));
                    section = true;
                }
                std::string label = src.display_name;
                label += "  [";
                label += pm.plugin(src.plugin_index).name;
                label += "]";
                label += "##plugin_source_add_";
                label += src.plugin_id;
                label += "_";
                label += src.source_id;
                if (ImGui::MenuItem(label.c_str())) {
                    auto ps = pm.create_plugin_source_defaults(src.plugin_id, src.source_id, g_dev);
                    if (ps) {
                        SourceId sid = registry.add(ps);
                        sources.push_back(ps);
                        CompositionCommand c;
                        c.type = CompositionCommand::Type::AddLayer;
                        c.source = sid;
                        c.name = ps->name;
                        c.visible = true;
                        queue.push(c);
                        g_pending_plugin_source.id = sid;
                        g_pending_plugin_source.w = (float)src.default_width;
                        g_pending_plugin_source.h = (float)src.default_height;
                        g_pending_plugin_source.audio_only =
                            (src.caps & Z2Z_SOURCE_CAP_AUDIO) != 0 &&
                            (src.caps & Z2Z_SOURCE_CAP_VIDEO) == 0;
                        g_pending_plugin_source.plugin_source = true;
                    }
                    ImGui::CloseCurrentPopup();
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s / %s", src.plugin_id.c_str(), src.source_id.c_str());
                }
            }
        }
        ImGui::Separator();
        if (ImGui::BeginMenu(tr("add.existing_sources"))) {
            for (auto& s : sources) {
                if (ImGui::MenuItem(s->name.c_str())) {
                    open_create_modal(st, scene, 13, s->name);
                    st.create_pre_source = s->id;
                }
            }
            ImGui::EndMenu();
        }
        ImGui::EndPopup();
    }
    ImGui::End();

    build_create_layer_modal(st, scene, queue, registry, sources, textures);

    // 应用程序音频捕获（按进程）弹窗
    if (st.process_audio_popup_pending) {
        ImGui::OpenPopup("ProcessAudioPopup");
        st.process_audio_popup_pending = false;
    }
    if (ImGui::BeginPopup("ProcessAudioPopup")) {
        static std::vector<std::pair<DWORD, std::string>> procs;
        procs.clear();
        auto wins = enum_visible_windows(nullptr);
        std::unordered_set<DWORD> seen;
        for (auto& w : wins) {
            DWORD pid = 0;
            GetWindowThreadProcessId(w.hwnd, &pid);
            if (!pid || seen.count(pid)) continue;
            seen.insert(pid);
            std::string t = to_utf8(w.title);
            if (t.empty()) t = "PID " + std::to_string(pid);
            procs.push_back({pid, t});
        }
        if (procs.empty()) ImGui::TextDisabled("%s", tr("add.process_audio_none"));
        for (auto& p : procs) {
            if (ImGui::MenuItem(p.second.c_str())) {
                open_create_modal(st, scene, 10, p.second);
                st.create_pre_audio_dev = std::to_string(p.first);
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }

    // 图像导入延后到弹窗关闭后执行（避免在 Popup 菜单内打开原生文件框）
    if (st.import_image_requested) {
        st.import_image_requested = false;
        SourceId id = import_image(sources, registry, textures);
        if (id != 0) {
            CompositionCommand c; c.type = CompositionCommand::Type::AddLayer; c.source = id;
            queue.push(c);
        }
    }

    // 媒体源选择延后到弹窗关闭后执行
    if (st.import_media_requested) {
        st.import_media_requested = false;
        wchar_t path[MAX_PATH] = {};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = g_hwnd;
        ofn.lpstrFile = path;
        ofn.nMaxFile = MAX_PATH;
        ofn.lpstrFilter = L"Media\0*.mp4;*.mkv;*.mov;*.avi;*.wmv;*.webm;*.mp3;*.wav;*.m4a;*.flac\0All Files\0*.*\0";
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) {
            MediaProps mp;
            mp.file_path = to_utf8(path);
            CompositionCommand c; c.type = CompositionCommand::Type::AddMedia;
            c.media_props = mp;
            c.name = st.pending_create_name.empty() ? "Media" : st.pending_create_name;
            c.visible = st.pending_create_visible;
            queue.push(c);
        }
    }
}

} // namespace z2z
