#include "command.h"
#include "project.h"
#include "capture.h"
#include "text_source.h"
#include "media_source.h"
#include "browser_source.h"
#include "camera_source.h"
#include <memory>

namespace z2z {

// 效果实例 id 单调计数器（AddLayerEffect 分配）
static uint64_t s_effect_instance = 0;

void note_effect_instance_id(uint64_t id) {
    if (id > s_effect_instance) s_effect_instance = id;
}

// 图层复制后重新分配效果实例 id（避免与原图层冲突）
static void reinstance_effects(Layer& l) {
    for (auto& fx : l.effects) fx.instance_id = ++s_effect_instance;
}

// 离散型变更：每条命令前压入一步快照
static bool is_discrete_mutation(CompositionCommand::Type t) {
    switch (t) {
    case CompositionCommand::Type::AddLayer:
    case CompositionCommand::Type::RemoveLayer:
    case CompositionCommand::Type::MoveLayer:
    case CompositionCommand::Type::MoveLayerTo:
    case CompositionCommand::Type::SetLocked:
    case CompositionCommand::Type::SetName:
    case CompositionCommand::Type::SetIs3D:
    case CompositionCommand::Type::SetAnchor:
    case CompositionCommand::Type::SetVisible:
    case CompositionCommand::Type::SetSource:
    case CompositionCommand::Type::RenameScene:
    case CompositionCommand::Type::DeleteScene:
    case CompositionCommand::Type::NewProject:
    case CompositionCommand::Type::DuplicateLayer:
    case CompositionCommand::Type::NewScene:
    case CompositionCommand::Type::AddNull:
    case CompositionCommand::Type::SetParent:
    case CompositionCommand::Type::AddAudio:
    case CompositionCommand::Type::SetComp:
    case CompositionCommand::Type::DuplicateScene:
    case CompositionCommand::Type::FitToCanvas:
    case CompositionCommand::Type::AddSolid:
    case CompositionCommand::Type::AddComp:
    case CompositionCommand::Type::SetCompTarget:
    case CompositionCommand::Type::AddText:
    case CompositionCommand::Type::AddMedia:
    case CompositionCommand::Type::AddBrowser:
    case CompositionCommand::Type::SetCameraParent:
    case CompositionCommand::Type::AddWindowCapture:
    case CompositionCommand::Type::SetWindowCapture:
    case CompositionCommand::Type::AddGameCapture:
    case CompositionCommand::Type::SetGameCapture:
    case CompositionCommand::Type::AddLayerEffect:
    case CompositionCommand::Type::RemoveLayerEffect:
    case CompositionCommand::Type::MoveLayerEffect:
    case CompositionCommand::Type::SetLayerEffectEnabled:
        return true;
    default:
        return false;
    }
}

// 连续型变更（拖拽/输入产生）：整个手势只压一步快照
static bool is_continuous(CompositionCommand::Type t) {
    return t == CompositionCommand::Type::Set2D
        || t == CompositionCommand::Type::Set3D
        || t == CompositionCommand::Type::SetCamera
        || t == CompositionCommand::Type::SetSolidColor
        || t == CompositionCommand::Type::SetAudio
        || t == CompositionCommand::Type::SetText
        || t == CompositionCommand::Type::SetMedia
        || t == CompositionCommand::Type::SetBrowser
        || t == CompositionCommand::Type::SetOpacity
        || t == CompositionCommand::Type::UpdateLayerEffect;
}

void CompositionCommandQueue::drain_into(SceneCollection& collection, SourceRegistry& sources,
                                         float screen_w, float screen_h, History* history,
                                         bool ui_gesture_active, ID3D11Device* device) {
    const ScreenToWorldZ0 z0 = reference_z0(screen_w, screen_h);

    for (auto& c : pending_) {
        Scene* sc = collection.active();   // 每轮重新解析（场景切换后立即生效）

        if (history) {
            if (is_discrete_mutation(c.type)) {
                history->record(serialize_collection(collection));
            } else if (is_continuous(c.type)) {
                // 手势内仅首次压入 1 次变更前快照；由 UI 显式告知手势是否结束
                if (!gesture_open_) {
                    history->record(serialize_collection(collection));
                    gesture_open_ = true;
                }
            }
        }

        switch (c.type) {
        case CompositionCommand::Type::Set2D: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (l) { l->x = c.x; l->y = c.y; l->w = c.w; l->h = c.h; l->rot_deg = c.rot; }
            break;
        }
        case CompositionCommand::Type::Set3D: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (l) {
                l->position = c.pos; l->rotation_deg = c.rot3;
                l->scale = c.scl; l->anchor_point = c.anchor3;
            }
            break;
        }
        case CompositionCommand::Type::SetIs3D: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (l) {
                if (c.flag && !l->init_3d) l->init_3d_from_2d(z0);
                l->is_3d = c.flag;
                sc->mark_dirty();
            }
            break;
        }
        case CompositionCommand::Type::SetAnchor: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (l) { l->anchor_to_world = c.flag; sc->mark_dirty(); }
            break;
        }
        case CompositionCommand::Type::SetVisible: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (l) l->visible = c.flag;
            break;
        }
        case CompositionCommand::Type::SetName: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (l) l->name = c.name;
            break;
        }
        case CompositionCommand::Type::SetSource: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            auto s = sources.get(c.source);
            if (l && s) l->source = s;
            break;
        }
        case CompositionCommand::Type::MoveLayer: {
            if (sc) sc->move_layer(c.layer, c.dir);
            break;
        }
        case CompositionCommand::Type::MoveLayerTo: {
            if (sc) sc->move_layer_to(c.layer, (size_t)c.index);
            break;
        }
        case CompositionCommand::Type::SetLocked: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (l) l->locked = c.flag;
            break;
        }
        case CompositionCommand::Type::AddLayer: {
            auto s = sources.get(c.source);
            if (sc && s) {
                auto l = std::make_shared<Layer>();
                l->source = s;
                l->name = s->name;
                l->visible = c.visible;
                if (dynamic_cast<DxgiCaptureSource*>(s.get())) {
                    // 显示器采集：等比铺满当前画布并居中（cover）
                    float aspect = (s->width > 0 && s->height > 0) ? (float)s->width / (float)s->height : 1.0f;
                    float ca = screen_w / screen_h;
                    if (aspect > ca) { l->h = screen_h; l->w = screen_h * aspect; }
                    else { l->w = screen_w; l->h = screen_w / aspect; }
                    l->x = (screen_w - l->w) * 0.5f;
                    l->y = (screen_h - l->h) * 0.5f;
                } else if (s->width > 0 && s->height > 0) {
                    l->w = 300.0f;
                    l->h = 300.0f * (float)s->height / (float)s->width;
                }
                sc->add_layer(l);
            }
            break;
        }
        case CompositionCommand::Type::RemoveLayer: {
            if (sc) sc->remove_layer(c.layer, z0);
            break;
        }
        case CompositionCommand::Type::SetCamera: {
            if (sc) {
                sc->camera.position = c.cam_pos;
                sc->camera.target = c.cam_tgt;
                sc->camera.fov_deg = c.fov;
            }
            break;
        }
        case CompositionCommand::Type::SwitchScene: {
            if (c.index >= 0 && c.index < (int)collection.scenes.size())
                collection.active_index = c.index;
            break;
        }
        case CompositionCommand::Type::NewScene: {
            std::string nm = c.name.empty()
                ? ("Scene " + std::to_string(collection.scenes.size() + 1))
                : c.name;
            int idx = collection.add_scene(nm);
            Scene& ns = collection.scenes[idx];
            if (c.comp_width > 0 && c.comp_height > 0) { ns.width = c.comp_width; ns.height = c.comp_height; }
            if (c.comp_fps > 0) ns.fps = c.comp_fps;
            if (c.comp_bg[0] != 0.0f || c.comp_bg[1] != 0.0f || c.comp_bg[2] != 0.0f || c.comp_bg[3] != 0.0f)
                for (int i = 0; i < 4; ++i) ns.bg_color[i] = c.comp_bg[i];
            break;
        }
        case CompositionCommand::Type::RenameScene: {
            if (c.index >= 0 && c.index < (int)collection.scenes.size())
                collection.scenes[c.index].name = c.name;
            break;
        }
        case CompositionCommand::Type::DeleteScene: {
            collection.remove_scene(c.index);
            break;
        }
        case CompositionCommand::Type::NewProject: {
            collection.clear_to_single();
            break;
        }
        case CompositionCommand::Type::DuplicateLayer: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (l) {
                auto copy = std::make_shared<Layer>(*l);
                copy->id = 0;
                copy->name = l->name + " (copy)";
                reinstance_effects(*copy);
                if (l->is_solid) {
                    // 纯色图层各自持有独立 1×1 纹理，复制时新建源避免颜色串扰
                    auto s = std::make_shared<SolidColorSource>();
                    s->name = l->source ? l->source->name : "Solid";
                    copy->source = s;
                } else if (l->is_text) {
                    // 文本图层各自持有独立纹理，复制时新建源（懒渲染）
                    auto t = std::make_shared<TextSource>();
                    t->name = l->source ? l->source->name : "Text";
                    copy->source = t;
                } else if (l->is_media) {
                    // 媒体图层各自持有独立解码器，复制时新建源
                    auto m = std::make_shared<MediaSource>();
                    m->init(device, l->media_props);
                    m->name = l->source ? l->source->name : "Media";
                    copy->source = m;
                } else if (l->is_browser) {
                    auto b = std::make_shared<BrowserSource>();
                    b->init(device, l->browser_props);
                    b->name = l->source ? l->source->name : "Browser";
                    copy->source = b;
                } else if (l->is_camera) {
                    auto cam = std::make_shared<CameraSource>();
                    cam->init(device, l->camera_props);
                    cam->name = l->source ? l->source->name : "Camera";
                    copy->source = cam;
                }
                sc->add_layer(copy);
            }
            break;
        }
        case CompositionCommand::Type::AddNull: {
            if (sc) {
                auto l = std::make_shared<Layer>();
                l->is_null = true;
                l->name = c.name.empty() ? "Null" : c.name;
                l->visible = c.visible;
                l->w = 200.0f; l->h = 200.0f;
                sc->add_layer(l);
            }
            break;
        }
        case CompositionCommand::Type::SetParent: {
            if (sc) sc->reparent_layer(c.layer, c.parent, z0);
            break;
        }
        case CompositionCommand::Type::SetCameraParent: {
            if (sc) sc->reparent_camera(c.parent, z0);
            break;
        }
        case CompositionCommand::Type::AddAudio: {
            if (sc) {
                auto l = std::make_shared<Layer>();
                l->is_audio = true;
                l->audio_kind = c.audio_kind;
                l->audio_device_id = c.audio_device_id;
                l->name = c.name.empty() ? "Audio" : c.name;
                l->visible = c.visible;
                l->w = 200.0f; l->h = 200.0f;
                sc->add_layer(l);
            }
            break;
        }
        case CompositionCommand::Type::SetAudio: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (l) {
                l->audio_kind = c.audio_kind;
                l->audio_device_id = c.audio_device_id;
                l->audio_volume = c.audio_volume;
                l->audio_muted = c.audio_muted;
                l->audio_ref_dist = c.audio_ref_dist;
                l->audio_max_dist = c.audio_max_dist;
            }
            break;
        }
        case CompositionCommand::Type::SetComp: {
            if (c.index >= 0 && c.index < (int)collection.scenes.size()) {
                Scene& s = collection.scenes[c.index];
                if (c.comp_width > 0 && c.comp_height > 0) { s.width = c.comp_width; s.height = c.comp_height; }
                if (c.comp_fps > 0) s.fps = c.comp_fps;
                for (int i = 0; i < 4; ++i) s.bg_color[i] = c.comp_bg[i];
            }
            break;
        }
        case CompositionCommand::Type::DuplicateScene: {
            if (c.index >= 0 && c.index < (int)collection.scenes.size()) {
                const Scene& src = collection.scenes[c.index];
                Scene copy;
                copy.id = collection.allocate_id();
                copy.name = src.name + " (copy)";
                copy.camera = src.camera;
                copy.width = src.width; copy.height = src.height; copy.fps = src.fps;
                for (int i = 0; i < 4; ++i) copy.bg_color[i] = src.bg_color[i];
                std::unordered_map<LayerId, LayerId> idmap;
                for (auto& ol : src.layers()) {
                    auto nl = std::make_shared<Layer>(*ol);   // 深拷贝
                    nl->id = 0;
                    reinstance_effects(*nl);
                    if (ol->is_solid) {
                        auto s = std::make_shared<SolidColorSource>();
                        s->name = ol->source ? ol->source->name : "Solid";
                        nl->source = s;
                    } else if (ol->is_text) {
                        auto t = std::make_shared<TextSource>();
                        t->name = ol->source ? ol->source->name : "Text";
                        nl->source = t;
                    } else if (ol->is_media) {
                        auto m = std::make_shared<MediaSource>();
                        m->init(device, ol->media_props);
                        m->name = ol->source ? ol->source->name : "Media";
                        nl->source = m;
                    } else if (ol->is_browser) {
                        auto b = std::make_shared<BrowserSource>();
                        b->init(device, ol->browser_props);
                        b->name = ol->source ? ol->source->name : "Browser";
                        nl->source = b;
                    } else if (ol->is_camera) {
                        auto cam = std::make_shared<CameraSource>();
                        cam->init(device, ol->camera_props);
                        cam->name = ol->source ? ol->source->name : "Camera";
                        nl->source = cam;
                    }
                    LayerId old_id = ol->id;
                    copy.add_layer(nl);
                    idmap[old_id] = nl->id;
                }
                for (auto& ol : src.layers()) {
                    auto nl = copy.layer(idmap[ol->id]);
                    if (nl && ol->parent_id != 0) {
                        auto it = idmap.find(ol->parent_id);
                        nl->parent_id = (it != idmap.end()) ? it->second : 0;
                    }
                }
                if (copy.camera.parent_id != 0) {
                    auto it = idmap.find(copy.camera.parent_id);
                    copy.camera.parent_id = (it != idmap.end()) ? it->second : 0;
                }
                collection.scenes.push_back(std::move(copy));
                collection.active_index = (int)collection.scenes.size() - 1;
            }
            break;
        }
        case CompositionCommand::Type::FitToCanvas: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (l && sc && !l->is_3d) {
                float cw = screen_w, ch = screen_h;   // 实际画布
                float aspect = (l->source && l->source->width > 0 && l->source->height > 0)
                             ? (float)l->source->width / (float)l->source->height : 1.0f;
                float ca = cw / ch;
                if (aspect > ca) { l->w = cw; l->h = cw / aspect; }
                else { l->h = ch; l->w = ch * aspect; }
                l->x = (cw - l->w) * 0.5f;
                l->y = (ch - l->h) * 0.5f;
                l->rot_deg = 0;
            }
            break;
        }
        case CompositionCommand::Type::AddSolid: {
            if (sc) {
                auto solid = std::make_shared<SolidColorSource>();
                solid->name = c.name.empty() ? "Solid" : c.name;
                auto l = std::make_shared<Layer>();
                l->source = solid;
                l->is_solid = true;
                for (int i = 0; i < 4; ++i) l->solid_color[i] = c.solid_color[i];
                l->name = solid->name;
                l->visible = c.visible;
                // 默认尺寸按当前场景画布尺寸（或 400×400 居中）
                float dw = sc->width > 0 ? (float)sc->width : screen_w;
                float dh = sc->height > 0 ? (float)sc->height : screen_h;
                if (dw <= 0.0f) dw = 400.0f;
                if (dh <= 0.0f) dh = 400.0f;
                l->w = dw; l->h = dh;
                l->x = (screen_w - dw) * 0.5f;
                l->y = (screen_h - dh) * 0.5f;
                sc->add_layer(l);
            }
            break;
        }
        case CompositionCommand::Type::SetSolidColor: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (l) for (int i = 0; i < 4; ++i) l->solid_color[i] = c.solid_color[i];
            break;
        }
        case CompositionCommand::Type::AddComp: {
            if (sc) {
                Scene* target = collection.find_scene(c.nested_scene);
                if (!target) break;
                auto l = std::make_shared<Layer>();
                l->is_comp = true;
                l->nested_scene_id = c.nested_scene;
                l->name = c.name.empty() ? target->name : c.name;
                l->visible = c.visible;
                float dw = target->width > 0 ? (float)target->width : 400.0f;
                float dh = target->height > 0 ? (float)target->height : 400.0f;
                l->w = dw; l->h = dh;
                l->x = (screen_w - dw) * 0.5f;
                l->y = (screen_h - dh) * 0.5f;
                sc->add_layer(l);
            }
            break;
        }
        case CompositionCommand::Type::SetCompTarget: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (l && l->is_comp && !collection.would_create_scene_cycle(sc->id, c.nested_scene))
                l->nested_scene_id = c.nested_scene;
            break;
        }
        case CompositionCommand::Type::AddText: {
            if (sc) {
                auto t = std::make_shared<TextSource>();
                t->name = "Text";
                auto l = std::make_shared<Layer>();
                l->source = t;
                l->is_text = true;
                l->text_props = TextProps{};
                l->name = c.name.empty() ? "Text" : c.name;
                l->visible = c.visible;
                l->w = 400.0f; l->h = 160.0f;
                l->x = (screen_w - l->w) * 0.5f;
                l->y = (screen_h - l->h) * 0.5f;
                sc->add_layer(l);
            }
            break;
        }
        case CompositionCommand::Type::SetText: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (l && l->is_text) l->text_props = c.text_props;
            break;
        }
        case CompositionCommand::Type::AddMedia: {
            if (sc) {
                auto m = std::make_shared<MediaSource>();
                m->init(device, c.media_props);
                m->name = "Media";
                auto l = std::make_shared<Layer>();
                l->source = m;
                l->is_media = true;
                l->media_props = c.media_props;
                l->name = c.name.empty() ? "Media" : c.name;
                l->visible = c.visible;
                int vw = 0, vh = 0;
                probe_media_video_size(c.media_props.file_path, vw, vh);
                if (vw > 0 && vh > 0) {
                    float aspect = (float)vw / (float)vh;
                    float w = (float)vw, h = (float)vh;
                    if (w > screen_w || h > screen_h) {
                        float s = (screen_w / w < screen_h / h) ? (screen_w / w) : (screen_h / h);
                        w *= s; h *= s;
                    }
                    l->w = w; l->h = h;
                } else {
                    l->w = 640.0f; l->h = 360.0f;
                }
                l->x = (screen_w - l->w) * 0.5f;
                l->y = (screen_h - l->h) * 0.5f;
                sc->add_layer(l);
            }
            break;
        }
        case CompositionCommand::Type::SetMedia: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (l && l->is_media) l->media_props = c.media_props;
            break;
        }
        case CompositionCommand::Type::AddBrowser: {
            if (sc) {
                auto b = std::make_shared<BrowserSource>();
                b->init(device, c.browser_props);
                b->name = "Browser";
                auto l = std::make_shared<Layer>();
                l->source = b;
                l->is_browser = true;
                l->browser_props = c.browser_props;
                l->name = c.name.empty() ? "Browser" : c.name;
                l->visible = c.visible;
                l->w = (float)c.browser_props.width;
                l->h = (float)c.browser_props.height;
                l->x = (screen_w - l->w) * 0.5f;
                l->y = (screen_h - l->h) * 0.5f;
                sc->add_layer(l);
            }
            break;
        }
        case CompositionCommand::Type::SetBrowser: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (l && l->is_browser) {
                bool dims_changed = (l->browser_props.width != c.browser_props.width ||
                                     l->browser_props.height != c.browser_props.height);
                l->browser_props = c.browser_props;
                if (dims_changed && c.browser_props.width > 0 && c.browser_props.height > 0) {
                    if (l->is_3d) {
                        l->scale.x = l->scale.y * ((float)c.browser_props.width / (float)c.browser_props.height);
                    } else {
                        l->w = (float)c.browser_props.width;
                        l->h = (float)c.browser_props.height;
                    }
                }
            }
            break;
        }
        case CompositionCommand::Type::AddWindowCapture: {
            auto s = sources.get(c.source);
            if (sc && s) {
                auto l = std::make_shared<Layer>();
                l->source = s;
                l->name = s->name;
                l->visible = c.visible;
                l->is_window = true;
                l->window_props = c.window_props;
                l->w = 400.0f; l->h = 300.0f;
                l->x = (screen_w - l->w) * 0.5f;
                l->y = (screen_h - l->h) * 0.5f;
                sc->add_layer(l);
            }
            break;
        }
        case CompositionCommand::Type::SetWindowCapture: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (l && l->is_window) l->window_props = c.window_props;
            break;
        }
        case CompositionCommand::Type::AddGameCapture: {
            auto s = sources.get(c.source);
            if (sc && s) {
                auto l = std::make_shared<Layer>();
                l->source = s;
                l->name = s->name.empty() ? "Game" : s->name;
                l->is_game = true;
                l->visible = c.visible;
                l->game_props = c.game_props;
                l->w = 640.0f; l->h = 360.0f;
                l->x = (screen_w - l->w) * 0.5f;
                l->y = (screen_h - l->h) * 0.5f;
                sc->add_layer(l);
            }
            break;
        }
        case CompositionCommand::Type::SetGameCapture: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (l && l->is_game) l->game_props = c.game_props;
            break;
        }
        case CompositionCommand::Type::AddCamera: {
            if (sc && device) {
                auto cam = std::make_shared<CameraSource>();
                cam->init(device, c.camera_props);
                cam->name = "Camera";
                auto l = std::make_shared<Layer>();
                l->source = cam;
                l->is_camera = true;
                l->camera_props = c.camera_props;
                l->name = c.name.empty() ? "Camera" : c.name;
                l->visible = c.visible;
                float w = (float)c.camera_props.width, h = (float)c.camera_props.height;
                if (w < 16.0f) w = 640.0f; if (h < 16.0f) h = 360.0f;
                if (w > screen_w || h > screen_h) {
                    float s = (screen_w / w < screen_h / h) ? (screen_w / w) : (screen_h / h);
                    w *= s; h *= s;
                }
                l->w = w; l->h = h;
                l->x = (screen_w - l->w) * 0.5f;
                l->y = (screen_h - l->h) * 0.5f;
                sc->add_layer(l);
                std::printf("[cam] layer created: %s %dx%d@%d mirror=%d\n",
                            c.camera_props.symbolic_link.empty() ? "(no device)" : c.camera_props.symbolic_link.c_str(),
                            c.camera_props.width, c.camera_props.height, c.camera_props.fps,
                            c.camera_props.mirror_x ? 1 : 0);
            }
            break;
        }
        case CompositionCommand::Type::SetCameraSource: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (l && l->is_camera) {
                l->camera_props = c.camera_props;
                if (l->source) static_cast<CameraSource*>(l->source.get())->apply_props(c.camera_props);
            }
            break;
        }
        case CompositionCommand::Type::SetOpacity: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (l) l->opacity = c.opacity < 0.0f ? 0.0f : (c.opacity > 1.0f ? 1.0f : c.opacity);
            break;
        }
        case CompositionCommand::Type::AddLayerEffect: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (!l) break;
            // 二次准入校验：绝不允许非法组合入栈
            const IEffectHandler* h = find_effect_handler((EffectType)c.effect_type);
            if (h && !h->supports_layer(*l)) break;
            bool exists = false;
            for (auto& e : l->effects) if (e.type == (EffectType)c.effect_type) { exists = true; break; }
            if (exists) break;   // unique_per_layer 防重复
            LayerEffect e;
            e.instance_id = ++s_effect_instance;
            e.type = (EffectType)c.effect_type;
            e.enabled = c.effect_enabled;
            e.crop = c.crop_params;
            e.chroma_key = c.chroma_key_params;
            e.gain = c.gain_params;
            e.gate = c.gate_params;
            e.compressor = c.compressor_params;
            e.color_correction = c.color_correction_params;
            e.rounded_rect = c.rounded_rect_params;
            l->effects.push_back(e);
            break;
        }
        case CompositionCommand::Type::RemoveLayerEffect: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (!l) break;
            for (auto it = l->effects.begin(); it != l->effects.end(); ++it)
                if (it->instance_id == c.effect_instance) { l->effects.erase(it); break; }
            break;
        }
        case CompositionCommand::Type::MoveLayerEffect: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (!l) break;
            for (size_t i = 0; i < l->effects.size(); ++i) {
                if (l->effects[i].instance_id == c.effect_instance) {
                    int t = (int)i + c.effect_dir;
                    if (t >= 0 && t < (int)l->effects.size()) std::swap(l->effects[i], l->effects[t]);
                    break;
                }
            }
            break;
        }
        case CompositionCommand::Type::SetLayerEffectEnabled: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (!l) break;
            for (auto& e : l->effects) if (e.instance_id == c.effect_instance) { e.enabled = c.effect_enabled; break; }
            break;
        }
        case CompositionCommand::Type::UpdateLayerEffect: {
            auto l = sc ? sc->layer(c.layer) : nullptr;
            if (!l) break;
            for (auto& e : l->effects) {
                if (e.instance_id == c.effect_instance) {
                    const uint64_t id = e.instance_id;
                    const EffectType t = e.type;
                    e = c.effect_data;   // 完整快照透传（新旧效果及未来效果 100%）
                    e.instance_id = id;  // 保留实例 id 与类型
                    e.type = t;
                    break;
                }
            }
            break;
        }
        }
    }
    if (!ui_gesture_active) gesture_open_ = false;
    pending_.clear();
}

} // namespace z2z
