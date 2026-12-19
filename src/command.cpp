#include "command.h"
#include "project.h"
#include "capture.h"
#include "text_source.h"
#include "media_source.h"
#include "browser_source.h"
#include <memory>

namespace z2z {

// 离散型变更：每条命令前压入一步快照
static bool is_discrete_mutation(CompositionCommand::Type t) {
    switch (t) {
    case CompositionCommand::Type::AddLayer:
    case CompositionCommand::Type::RemoveLayer:
    case CompositionCommand::Type::MoveLayer:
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
        || t == CompositionCommand::Type::SetBrowser;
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
        case CompositionCommand::Type::AddLayer: {
            auto s = sources.get(c.source);
            if (sc && s) {
                auto l = std::make_shared<Layer>();
                l->source = s;
                l->name = s->name;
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
                l->w = 200.0f; l->h = 200.0f;
                sc->add_layer(l);
            }
            break;
        }
        case CompositionCommand::Type::SetParent: {
            if (sc) sc->reparent_layer(c.layer, c.parent, z0);
            break;
        }
        case CompositionCommand::Type::AddAudio: {
            if (sc) {
                auto l = std::make_shared<Layer>();
                l->is_audio = true;
                l->audio_kind = c.audio_kind;
                l->name = c.name.empty() ? "Audio" : c.name;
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
                        // 3D：保持 scale.y 不变，按新宽高比更新 scale.x
                        l->scale.x = l->scale.y * ((float)c.browser_props.width / (float)c.browser_props.height);
                    } else {
                        // 2D：同步显示尺寸，保证黄框与渲染比例 1:1
                        l->w = (float)c.browser_props.width;
                        l->h = (float)c.browser_props.height;
                    }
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
