#include "command.h"
#include "project.h"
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
    case CompositionCommand::Type::SetAudio:
        return true;
    default:
        return false;
    }
}

// 连续型变更（拖拽/输入产生）：整个手势只压一步快照
static bool is_continuous(CompositionCommand::Type t) {
    return t == CompositionCommand::Type::Set2D
        || t == CompositionCommand::Type::Set3D
        || t == CompositionCommand::Type::SetCamera;
}

static bool g_gesture_active = false;

void CompositionCommandQueue::drain_into(SceneCollection& collection, SourceRegistry& sources,
                                         float screen_w, float screen_h, History* history) {
    const ScreenToWorldZ0 z0 = reference_z0(screen_w, screen_h);

    bool any_continuous = false;
    for (auto& c : pending_) {
        Scene* sc = collection.active();   // 每轮重新解析（场景切换后立即生效）

        if (history) {
            if (is_discrete_mutation(c.type)) {
                history->record(serialize_collection(collection));
            } else if (is_continuous(c.type)) {
                if (!g_gesture_active) {
                    history->record(serialize_collection(collection));
                    g_gesture_active = true;
                }
                any_continuous = true;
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
                if (s->width > 0 && s->height > 0) {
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
            collection.add_scene(nm);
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
        }
    }
    if (!any_continuous) g_gesture_active = false;
    pending_.clear();
}

} // namespace z2z
