#include "ui_internal.h"
#include "capture.h"
#include "game_capture.h"
#include <commdlg.h>

namespace z2z {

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

void build_layers_panel(UIState& st, Scene& scene, SceneCollection& collection,
                        CompositionCommandQueue& queue,
                        std::vector<std::shared_ptr<Z2ZSource>>& sources,
                        SourceRegistry& registry,
                        std::vector<ID3D11ShaderResourceView*>& textures) {
    ImGui::Begin(win_title("panel.layers", "PanelLayers").c_str(), &st.show_layers);

    const auto& layers = scene.layers();
    if (ImGui::BeginTable("##layers", 6,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp,
                          ImVec2(0.0f, -ImGui::GetFrameHeightWithSpacing() * 2.0f))) {
        ImGui::TableSetupColumn(tr("layer.col_name"), ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(tr("layer.col_parent"), ImGuiTableColumnFlags_WidthFixed, 110.0f);
        ImGui::TableSetupColumn(tr("layer.col_3d"), ImGuiTableColumnFlags_WidthFixed, 30.0f);
        ImGui::TableSetupColumn(tr("layer.col_vis"), ImGuiTableColumnFlags_WidthFixed, 30.0f);
        ImGui::TableSetupColumn(tr("layer.col_lock"), ImGuiTableColumnFlags_WidthFixed, 36.0f);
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
        if (ImGui::MenuItem(tr("add.display_capture"))) {
            for (auto& s : sources) {
                if (dynamic_cast<DxgiCaptureSource*>(s.get())) {
                    CompositionCommand c; c.type = CompositionCommand::Type::AddLayer; c.source = s->id;
                    queue.push(c);
                    break;
                }
            }
        }
        if (ImGui::MenuItem(tr("add.window_capture"))) {
            st.show_window_picker = true;
        }
        if (ImGui::MenuItem(tr("add.image"))) {
            st.import_image_requested = true;
        }
        if (ImGui::MenuItem(tr("add.null"))) {
            CompositionCommand c; c.type = CompositionCommand::Type::AddNull; c.name = tr("null.default_name");
            queue.push(c);
        }
        if (ImGui::MenuItem(tr("add.audio_capture"))) {
            CompositionCommand c; c.type = CompositionCommand::Type::AddAudio;
            c.audio_kind = AudioCaptureKind::DesktopLoopback; c.name = tr("add.audio_capture");
            queue.push(c);
        }
        if (ImGui::MenuItem(tr("add.solid"))) {
            CompositionCommand c; c.type = CompositionCommand::Type::AddSolid;
            c.name = tr("add.solid");
            c.solid_color[0] = 1.0f; c.solid_color[1] = 1.0f; c.solid_color[2] = 1.0f; c.solid_color[3] = 1.0f;
            queue.push(c);
        }
        if (ImGui::MenuItem(tr("add.text"))) {
            CompositionCommand c; c.type = CompositionCommand::Type::AddText;
            c.name = tr("add.text");
            queue.push(c);
        }
        if (ImGui::MenuItem(tr("add.media"))) {
            st.import_media_requested = true;
        }
        if (ImGui::MenuItem(tr("add.browser"))) {
            CompositionCommand c; c.type = CompositionCommand::Type::AddBrowser;
            c.name = tr("add.browser");
            queue.push(c);
        }
        if (ImGui::MenuItem(tr("add.game_capture"))) {
            auto g = std::make_shared<GameCaptureSource>();
            g->name = "Game";
            if (g->init(g_dev, g_ctx)) {
                registry.add(g);
                CompositionCommand c; c.type = CompositionCommand::Type::AddGameCapture;
                c.source = g->id;
                queue.push(c);
            }
        }
        // 合成（嵌套场景）二级菜单：过滤当前场景自身与会导致循环嵌套的场景
        if (ImGui::BeginMenu(tr("add.comp"))) {
            bool any = false;
            SceneId cur_id = scene.id;
            for (auto& s : collection.scenes) {
                if (s.id == cur_id) continue;
                if (collection.would_create_scene_cycle(cur_id, s.id)) continue;
                any = true;
                if (ImGui::MenuItem(s.name.c_str())) {
                    CompositionCommand c; c.type = CompositionCommand::Type::AddComp;
                    c.nested_scene = s.id; c.name = s.name;
                    queue.push(c);
                }
            }
            if (!any) ImGui::TextDisabled("%s", tr("add.comp_none"));
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::BeginMenu(tr("add.existing_sources"))) {
            for (auto& s : sources) {
                if (ImGui::MenuItem(s->name.c_str())) {
                    CompositionCommand c; c.type = CompositionCommand::Type::AddLayer; c.source = s->id;
                    queue.push(c);
                }
            }
            ImGui::EndMenu();
        }
        ImGui::EndPopup();
    }
    ImGui::End();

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
            c.name = "Media";
            queue.push(c);
        }
    }
}

} // namespace z2z
