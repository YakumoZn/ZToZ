#include "project.h"
#include "image.h"
#include "settings.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <string>
#include <unordered_map>

using nlohmann::json;

namespace z2z {

static std::string basename_utf8(const std::string& path) {
    size_t slash = path.find_last_of("\\/");
    return (slash == std::string::npos) ? path : path.substr(slash + 1);
}

// 判断是否绝对路径（盘符 / UNC / 根相对）
static bool is_absolute_path(const std::string& p) {
    if (p.size() >= 3 && ((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z'))
        && p[1] == ':' && (p[2] == '\\' || p[2] == '/')) return true;
    if (p.size() >= 2 && p[0] == '\\' && p[1] == '\\') return true;
    if (!p.empty() && (p[0] == '\\' || p[0] == '/')) return true;
    return false;
}

static std::wstring to_wide(const std::string& utf8) {
    if (utf8.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), nullptr, 0);
    std::wstring out(len, 0);
    if (len > 0) MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), &out[0], len);
    return out;
}

static XMFLOAT3 get_vec3(const json& v, const XMFLOAT3& def) {
    if (!v.is_array() || v.size() < 3) return def;
    return {v[0].get<float>(), v[1].get<float>(), v[2].get<float>()};
}

static std::shared_ptr<Z2ZSource> resolve_source(
    const std::string& file, const std::string& sname,
    SourceRegistry& registry,
    std::vector<std::shared_ptr<Z2ZSource>>& source_list,
    std::vector<ID3D11ShaderResourceView*>& textures,
    ID3D11Device* device,
    std::unordered_map<std::string, std::shared_ptr<Z2ZSource>>& file_map) {

    if (!file.empty()) {
        auto it = file_map.find(file);
        if (it != file_map.end()) return it->second;
        std::wstring wfile = to_wide(file);
        if (!is_absolute_path(file)) wfile = exe_dir() + L"\\" + wfile;   // 相对路径按 exe 目录解析
        int iw = 0, ih = 0;
        ID3D11ShaderResourceView* srv = load_image_srv(device, wfile.c_str(), &iw, &ih);
        if (srv) {
            auto s = std::make_shared<StaticSource>();
            s->texture = srv;
            s->name = basename_utf8(file);
            s->file_path = file;
            s->width = iw; s->height = ih;
            registry.add(s);
            source_list.push_back(s);
            textures.push_back(srv);
            file_map[file] = s;
            return s;
        }
        return nullptr;
    }
    for (auto& s : source_list) {
        if (s->name == sname) return s;
    }
    return source_list.empty() ? nullptr : source_list[0];
}

static void load_camera(const json& j, SceneCamera& cam) {
    if (!j.is_object()) return;
    cam.position = get_vec3(j.value("position", json::array()), cam.position);
    cam.target   = get_vec3(j.value("target", json::array()), cam.target);
    if (j.contains("fov")) cam.fov_deg = j["fov"].get<float>();
}

static void load_layer(const json& lj, Scene& scene,
                       SourceRegistry& registry,
                       std::vector<std::shared_ptr<Z2ZSource>>& source_list,
                       std::vector<ID3D11ShaderResourceView*>& textures,
                       ID3D11Device* device,
                       std::unordered_map<std::string, std::shared_ptr<Z2ZSource>>& file_map,
                       std::unordered_map<LayerId, LayerId>& id_map) {
    auto l = std::make_shared<Layer>();
    l->name = lj.value("name", "layer");
    l->visible = lj.value("visible", true);
    l->is_3d = lj.value("is_3d", false);
    l->anchor_to_world = lj.value("anchor_to_world", false);
    l->init_3d = lj.value("init_3d", false);
    l->is_null = lj.value("is_null", false);
    l->parent_id = lj.value("parent_id", 0);   // 暂存旧 id，稍后重映射
    l->is_audio = lj.value("is_audio", false);
    l->audio_kind = (AudioCaptureKind)lj.value("audio_kind", 0);
    l->audio_device_id = lj.value("audio_device_id", "");
    l->audio_volume = lj.value("audio_volume", 1.0f);
    l->audio_muted = lj.value("audio_muted", false);
    l->audio_ref_dist = lj.value("audio_ref_dist", 2.0f);
    l->audio_max_dist = lj.value("audio_max_dist", 15.0f);
    l->x = lj.value("x", 0.0f); l->y = lj.value("y", 0.0f);
    l->w = lj.value("w", 100.0f); l->h = lj.value("h", 100.0f);
    l->rot_deg = lj.value("rot", 0.0f);
    l->position = get_vec3(lj.value("position", json::array()), l->position);
    l->rotation_deg = get_vec3(lj.value("rotation", json::array()), l->rotation_deg);
    l->scale = get_vec3(lj.value("scale", json::array()), l->scale);
    l->anchor_point = get_vec3(lj.value("anchor_point", json::array()), l->anchor_point);
    l->source = resolve_source(lj.value("source_file", ""), lj.value("source_name", ""),
                               registry, source_list, textures, device, file_map);
    scene.add_layer(l);
    LayerId saved_id = lj.value("id", 0);
    if (saved_id != 0) id_map[saved_id] = l->id;
}

std::string serialize_collection(SceneCollection& collection) {
    json j;
    j["version"] = 2;
    j["active_scene"] = collection.active_index;

    j["scenes"] = json::array();
    for (auto& scene : collection.scenes) {
        json sj;
        sj["name"] = scene.name;
        sj["camera"]["position"] = {scene.camera.position.x, scene.camera.position.y, scene.camera.position.z};
        sj["camera"]["target"]   = {scene.camera.target.x, scene.camera.target.y, scene.camera.target.z};
        sj["camera"]["fov"]      = scene.camera.fov_deg;

        sj["layers"] = json::array();
        for (auto& l : scene.layers()) {
            json lj;
            lj["name"] = l->name;
            lj["visible"] = l->visible;
            lj["is_3d"] = l->is_3d;
            lj["anchor_to_world"] = l->anchor_to_world;
            lj["init_3d"] = l->init_3d;
            lj["x"] = l->x; lj["y"] = l->y; lj["w"] = l->w; lj["h"] = l->h; lj["rot"] = l->rot_deg;
            lj["position"] = {l->position.x, l->position.y, l->position.z};
            lj["rotation"] = {l->rotation_deg.x, l->rotation_deg.y, l->rotation_deg.z};
            lj["scale"] = {l->scale.x, l->scale.y, l->scale.z};
            lj["anchor_point"] = {l->anchor_point.x, l->anchor_point.y, l->anchor_point.z};
            lj["id"] = l->id;
            lj["is_null"] = l->is_null;
            lj["parent_id"] = l->parent_id;
            lj["is_audio"] = l->is_audio;
            lj["audio_kind"] = (int)l->audio_kind;
            lj["audio_device_id"] = l->audio_device_id;
            lj["audio_volume"] = l->audio_volume;
            lj["audio_muted"] = l->audio_muted;
            lj["audio_ref_dist"] = l->audio_ref_dist;
            lj["audio_max_dist"] = l->audio_max_dist;
            lj["source_name"] = l->source ? l->source->name : "";
            lj["source_file"] = l->source ? l->source->file_path : "";
            sj["layers"].push_back(lj);
        }
        j["scenes"].push_back(sj);
    }
    return j.dump(2);
}

bool save_project(const wchar_t* path, SceneCollection& collection) {
    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) return false;
    ofs << serialize_collection(collection);
    return true;
}

bool load_project(const wchar_t* path, SceneCollection& collection, SourceRegistry& registry,
                  std::vector<std::shared_ptr<Z2ZSource>>& source_list,
                  std::vector<ID3D11ShaderResourceView*>& textures,
                  ID3D11Device* device) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;
    json j;
    try { ifs >> j; }
    catch (...) { return false; }

    std::unordered_map<std::string, std::shared_ptr<Z2ZSource>> file_map;
    int version = j.value("version", 1);

    if (version >= 2 && j.contains("scenes") && j["scenes"].is_array()) {
        collection.scenes.clear();
        for (auto& sj : j["scenes"]) {
            Scene scene;
            scene.name = sj.value("name", "Scene");
            if (sj.contains("camera")) load_camera(sj["camera"], scene.camera);
            if (sj.contains("layers") && sj["layers"].is_array()) {
                std::unordered_map<LayerId, LayerId> id_map;
                for (auto& lj : sj["layers"]) {
                    load_layer(lj, scene, registry, source_list, textures, device, file_map, id_map);
                }
                for (auto& l : scene.layers()) {
                    if (l->parent_id != 0) {
                        auto it = id_map.find(l->parent_id);
                        l->parent_id = (it != id_map.end()) ? it->second : 0;
                    }
                }
            }
            collection.scenes.push_back(std::move(scene));
        }
        if (collection.scenes.empty()) collection.clear_to_single();
        collection.active_index = j.value("active_scene", 0);
        if (collection.active_index >= (int)collection.scenes.size()) collection.active_index = 0;
    } else {
        // version 1：单场景旧格式
        collection.clear_to_single();
        Scene& scene = collection.scenes[0];
        scene.name = j.value("name", "Scene");
        if (j.contains("camera")) load_camera(j["camera"], scene.camera);
        if (j.contains("layers") && j["layers"].is_array()) {
            std::unordered_map<LayerId, LayerId> id_map;
            for (auto& lj : j["layers"]) {
                load_layer(lj, scene, registry, source_list, textures, device, file_map, id_map);
            }
            for (auto& l : scene.layers()) {
                if (l->parent_id != 0) {
                    auto it = id_map.find(l->parent_id);
                    l->parent_id = (it != id_map.end()) ? it->second : 0;
                }
            }
        }
    }
    return true;
}

// ---- 撤销/重做：按 file_path/name 匹配已有源（不重新导入，避免重复纹理） ----
static std::shared_ptr<Z2ZSource> match_source(
    const std::string& file, const std::string& name,
    const std::vector<std::shared_ptr<Z2ZSource>>& source_list) {
    if (!file.empty()) {
        for (auto& s : source_list) if (s->file_path == file) return s;
    }
    for (auto& s : source_list) if (s->name == name) return s;
    return source_list.empty() ? nullptr : source_list[0];
}

static void load_layer_match(const json& lj, Scene& scene,
                             const std::vector<std::shared_ptr<Z2ZSource>>& source_list,
                             std::unordered_map<LayerId, LayerId>& id_map) {
    auto l = std::make_shared<Layer>();
    l->name = lj.value("name", "layer");
    l->visible = lj.value("visible", true);
    l->is_3d = lj.value("is_3d", false);
    l->anchor_to_world = lj.value("anchor_to_world", false);
    l->init_3d = lj.value("init_3d", false);
    l->is_null = lj.value("is_null", false);
    l->parent_id = lj.value("parent_id", 0);
    l->is_audio = lj.value("is_audio", false);
    l->audio_kind = (AudioCaptureKind)lj.value("audio_kind", 0);
    l->audio_device_id = lj.value("audio_device_id", "");
    l->audio_volume = lj.value("audio_volume", 1.0f);
    l->audio_muted = lj.value("audio_muted", false);
    l->audio_ref_dist = lj.value("audio_ref_dist", 2.0f);
    l->audio_max_dist = lj.value("audio_max_dist", 15.0f);
    l->x = lj.value("x", 0.0f); l->y = lj.value("y", 0.0f);
    l->w = lj.value("w", 100.0f); l->h = lj.value("h", 100.0f);
    l->rot_deg = lj.value("rot", 0.0f);
    l->position = get_vec3(lj.value("position", json::array()), l->position);
    l->rotation_deg = get_vec3(lj.value("rotation", json::array()), l->rotation_deg);
    l->scale = get_vec3(lj.value("scale", json::array()), l->scale);
    l->anchor_point = get_vec3(lj.value("anchor_point", json::array()), l->anchor_point);
    l->source = match_source(lj.value("source_file", ""), lj.value("source_name", ""), source_list);
    scene.add_layer(l);
    LayerId saved_id = lj.value("id", 0);
    if (saved_id != 0) id_map[saved_id] = l->id;
}

bool deserialize_collection(const std::string& text, SceneCollection& collection,
                            const std::vector<std::shared_ptr<Z2ZSource>>& source_list) {
    json j;
    try { j = json::parse(text); }
    catch (...) { return false; }

    int version = j.value("version", 1);
    if (version >= 2 && j.contains("scenes") && j["scenes"].is_array()) {
        collection.scenes.clear();
        for (auto& sj : j["scenes"]) {
            Scene scene;
            scene.name = sj.value("name", "Scene");
            if (sj.contains("camera")) load_camera(sj["camera"], scene.camera);
            if (sj.contains("layers") && sj["layers"].is_array()) {
                std::unordered_map<LayerId, LayerId> id_map;
                for (auto& lj : sj["layers"]) load_layer_match(lj, scene, source_list, id_map);
                for (auto& l : scene.layers()) {
                    if (l->parent_id != 0) {
                        auto it = id_map.find(l->parent_id);
                        l->parent_id = (it != id_map.end()) ? it->second : 0;
                    }
                }
            }
            collection.scenes.push_back(std::move(scene));
        }
        if (collection.scenes.empty()) collection.clear_to_single();
        collection.active_index = j.value("active_scene", 0);
        if (collection.active_index >= (int)collection.scenes.size()) collection.active_index = 0;
    } else {
        collection.clear_to_single();
        Scene& scene = collection.scenes[0];
        scene.name = j.value("name", "Scene");
        if (j.contains("camera")) load_camera(j["camera"], scene.camera);
        if (j.contains("layers") && j["layers"].is_array()) {
            std::unordered_map<LayerId, LayerId> id_map;
            for (auto& lj : j["layers"]) load_layer_match(lj, scene, source_list, id_map);
            for (auto& l : scene.layers()) {
                if (l->parent_id != 0) {
                    auto it = id_map.find(l->parent_id);
                    l->parent_id = (it != id_map.end()) ? it->second : 0;
                }
            }
        }
    }
    return true;
}

} // namespace z2z
