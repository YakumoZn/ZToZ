#include "project.h"
#include "image.h"
#include "settings.h"
#include "text_source.h"
#include "media_source.h"
#include "browser_source.h"
#include "window_capture.h"
#include "game_capture.h"
#include "camera_source.h"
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
    cam.parent_id = j.value("parent_id", (LayerId)0);   // 暂存旧 id，稍后经 id_map 重映射
}

static json window_props_to_json(const WindowCaptureProps& p) {
    json j;
    j["exe_name"] = p.exe_name; j["window_class"] = p.window_class; j["title"] = p.title;
    j["method"] = p.method;
    j["client_area"] = p.client_area; j["capture_cursor"] = p.capture_cursor;
    j["hide_border"] = p.hide_border; j["allow_transparency"] = p.allow_transparency;
    j["capture_audio"] = p.capture_audio;
    return j;
}
static WindowCaptureProps window_props_from_json(const json& j) {
    WindowCaptureProps p;
    p.exe_name = j.value("exe_name", ""); p.window_class = j.value("window_class", ""); p.title = j.value("title", "");
    p.method = j.value("method", 0);
    p.client_area = j.value("client_area", true); p.capture_cursor = j.value("capture_cursor", true);
    p.hide_border = j.value("hide_border", true); p.allow_transparency = j.value("allow_transparency", false);
    p.capture_audio = j.value("capture_audio", false);
    return p;
}
static json game_props_to_json(const GameCaptureProps& p) {
    json j;
    j["mode"] = p.mode; j["target_exe"] = p.target_exe; j["target_class"] = p.target_class; j["target_title"] = p.target_title;
    j["hotkey"] = p.hotkey;
    j["capture_cursor"] = p.capture_cursor; j["client_area"] = p.client_area;
    j["hide_border"] = p.hide_border; j["allow_transparency"] = p.allow_transparency; j["dxgi_fallback"] = p.dxgi_fallback;
    j["capture_audio"] = p.capture_audio;
    return j;
}
static GameCaptureProps game_props_from_json(const json& j) {
    GameCaptureProps p;
    p.mode = j.value("mode", 0); p.target_exe = j.value("target_exe", ""); p.target_class = j.value("target_class", ""); p.target_title = j.value("target_title", "");
    p.hotkey = j.value("hotkey", 0);
    p.capture_cursor = j.value("capture_cursor", true); p.client_area = j.value("client_area", true);
    p.hide_border = j.value("hide_border", true); p.allow_transparency = j.value("allow_transparency", false); p.dxgi_fallback = j.value("dxgi_fallback", true);
    p.capture_audio = j.value("capture_audio", false);
    return p;
}
static json effect_to_json(const LayerEffect& e) {
    json j;
    j["id"] = e.instance_id;
    const IEffectHandler* h = find_effect_handler(e.type);
    j["type"] = h ? h->descriptor().id_str : "crop";
    j["enabled"] = e.enabled;
    if (h) h->serialize_params(e, j);
    return j;
}
static LayerEffect effect_from_json(const json& j) {
    LayerEffect e;
    e.instance_id = j.value("id", (uint64_t)0);
    std::string t = j.value("type", "crop");
    const IEffectHandler* h = find_effect_handler_by_id(t);
    e.type = h ? h->descriptor().type : EffectType::Crop;
    e.enabled = j.value("enabled", true);
    if (h) h->deserialize_params(e, j);
    return e;
}

static void load_scene_comp(const json& sj, Scene& scene) {
    scene.width = sj.value("width", 1920);
    scene.height = sj.value("height", 1080);
    scene.fps = sj.value("fps", 60);
    if (sj.contains("bg_color") && sj["bg_color"].is_array() && sj["bg_color"].size() >= 4) {
        for (int i = 0; i < 4; ++i) scene.bg_color[i] = sj["bg_color"][i].get<float>();
    }
}

static json text_to_json(const TextProps& t) {
    json j;
    j["text"] = t.text;
    j["font"] = t.font_name;
    j["size"] = t.font_size;
    j["bold"] = t.bold;
    j["italic"] = t.italic;
    j["color"] = {t.color[0], t.color[1], t.color[2], t.color[3]};
    j["antialias"] = t.antialias;
    j["align"] = t.align;
    j["outline"] = t.outline;
    j["outline_size"] = t.outline_size;
    j["outline_color"] = {t.outline_color[0], t.outline_color[1], t.outline_color[2], t.outline_color[3]};
    j["bg_color"] = {t.bg_color[0], t.bg_color[1], t.bg_color[2], t.bg_color[3]};
    j["read_file"] = t.read_from_file;
    j["file"] = t.file_path;
    j["custom_extents"] = t.custom_extents;
    j["extents_w"] = t.extents_w;
    j["extents_h"] = t.extents_h;
    j["word_wrap"] = t.word_wrap;
    return j;
}

static TextProps text_from_json(const json& j) {
    TextProps t;
    t.text = j.value("text", "Hello Z2z");
    t.font_name = j.value("font", "Microsoft YaHei");
    t.font_size = j.value("size", 48);
    t.bold = j.value("bold", false);
    t.italic = j.value("italic", false);
    if (j.contains("color") && j["color"].is_array() && j["color"].size() >= 4)
        for (int i = 0; i < 4; ++i) t.color[i] = j["color"][i].get<float>();
    t.antialias = j.value("antialias", true);
    t.align = j.value("align", 0);
    t.outline = j.value("outline", false);
    t.outline_size = j.value("outline_size", 2);
    if (j.contains("outline_color") && j["outline_color"].is_array() && j["outline_color"].size() >= 4)
        for (int i = 0; i < 4; ++i) t.outline_color[i] = j["outline_color"][i].get<float>();
    if (j.contains("bg_color") && j["bg_color"].is_array() && j["bg_color"].size() >= 4)
        for (int i = 0; i < 4; ++i) t.bg_color[i] = j["bg_color"][i].get<float>();
    t.read_from_file = j.value("read_file", false);
    t.file_path = j.value("file", "");
    t.custom_extents = j.value("custom_extents", false);
    t.extents_w = j.value("extents_w", 600);
    t.extents_h = j.value("extents_h", 200);
    t.word_wrap = j.value("word_wrap", true);
    return t;
}

static json media_to_json(const MediaProps& m) {
    json j;
    j["file"] = m.file_path;
    j["loop"] = m.loop;
    j["restart"] = m.restart_on_activate;
    j["hw"] = m.hardware_decode;
    j["speed"] = m.speed;
    j["volume"] = m.volume;
    j["muted"] = m.muted;
    j["clear_on_end"] = m.clear_on_end;
    j["close_when_inactive"] = m.close_when_inactive;
    return j;
}

static MediaProps media_from_json(const json& j) {
    MediaProps m;
    m.file_path = j.value("file", "");
    m.loop = j.value("loop", true);
    m.restart_on_activate = j.value("restart", true);
    m.hardware_decode = j.value("hw", false);
    m.speed = j.value("speed", 1.0f);
    m.volume = j.value("volume", 1.0f);
    m.muted = j.value("muted", false);
    m.clear_on_end = j.value("clear_on_end", true);
    m.close_when_inactive = j.value("close_when_inactive", true);
    return m;
}

static json browser_to_json(const BrowserProps& b) {
    json j;
    j["local_file"] = b.local_file;
    j["url"] = b.url;
    j["width"] = b.width;
    j["height"] = b.height;
    j["control_audio"] = b.control_audio;
    j["volume"] = b.volume;
    j["muted"] = b.muted;
    j["use_custom_fps"] = b.use_custom_fps;
    j["fps"] = b.fps;
    j["custom_css"] = b.custom_css;
    j["shutdown_when_inactive"] = b.shutdown_when_inactive;
    j["refresh_on_activate"] = b.refresh_on_activate;
    return j;
}

static BrowserProps browser_from_json(const json& j) {
    BrowserProps b;
    b.local_file = j.value("local_file", false);
    b.url = j.value("url", "https://obsproject.com/browser-source");
    b.width = j.value("width", 800);
    b.height = j.value("height", 600);
    b.control_audio = j.value("control_audio", false);
    b.volume = j.value("volume", 1.0f);
    b.muted = j.value("muted", false);
    b.use_custom_fps = j.value("use_custom_fps", false);
    b.fps = j.value("fps", 30);
    b.custom_css = j.value("custom_css", "body { background-color: rgba(0, 0, 0, 0); margin: 0px auto; overflow: hidden; }");
    b.shutdown_when_inactive = j.value("shutdown_when_inactive", false);
    b.refresh_on_activate = j.value("refresh_on_activate", false);
    return b;
}

static json camera_to_json(const CameraProps& c) {
    json j;
    j["symbolic_link"] = c.symbolic_link;
    j["friendly_name"] = c.friendly_name;
    j["width"] = c.width;
    j["height"] = c.height;
    j["fps"] = c.fps;
    j["mirror_x"] = c.mirror_x;
    return j;
}

static CameraProps camera_from_json(const json& j) {
    CameraProps c;
    c.symbolic_link = j.value("symbolic_link", "");
    c.friendly_name = j.value("friendly_name", "");
    c.width = j.value("width", 1280);
    c.height = j.value("height", 720);
    c.fps = j.value("fps", 30);
    c.mirror_x = j.value("mirror_x", true);
    return c;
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
    l->locked = lj.value("locked", false);
    l->is_3d = lj.value("is_3d", false);
    l->anchor_to_world = lj.value("anchor_to_world", false);
    l->init_3d = lj.value("init_3d", false);
    l->is_null = lj.value("is_null", false);
    l->parent_id = lj.value("parent_id", 0);   // 暂存旧 id，稍后重映射
    l->is_solid = lj.value("is_solid", false);
    if (lj.contains("solid_color") && lj["solid_color"].is_array() && lj["solid_color"].size() >= 4)
        for (int i = 0; i < 4; ++i) l->solid_color[i] = lj["solid_color"][i].get<float>();
    l->is_comp = lj.value("is_comp", false);
    l->nested_scene_id = lj.value("nested_scene_id", 0);   // 暂存旧 id，稍后重映射
    l->is_text = lj.value("is_text", false);
    if (l->is_text && lj.contains("text") && lj["text"].is_object())
        l->text_props = text_from_json(lj["text"]);
    l->is_media = lj.value("is_media", false);
    if (l->is_media && lj.contains("media") && lj["media"].is_object())
        l->media_props = media_from_json(lj["media"]);
    l->is_browser = lj.value("is_browser", false);
    if (l->is_browser && lj.contains("browser") && lj["browser"].is_object())
        l->browser_props = browser_from_json(lj["browser"]);
    l->is_window = lj.value("is_window", false);
    if (l->is_window && lj.contains("window_props") && lj["window_props"].is_object())
        l->window_props = window_props_from_json(lj["window_props"]);
    l->is_game = lj.value("is_game", false);
    if (l->is_game && lj.contains("game_props") && lj["game_props"].is_object())
        l->game_props = game_props_from_json(lj["game_props"]);
    l->is_camera = lj.value("is_camera", false);
    if (l->is_camera && lj.contains("camera") && lj["camera"].is_object())
        l->camera_props = camera_from_json(lj["camera"]);
    l->opacity = lj.value("opacity", 1.0f);
    // 效果栈反序列化 + 旧工程迁移（100% 兼容旧 .z2z）
    if (lj.contains("effects") && lj["effects"].is_array()) {
        for (auto& ej : lj["effects"]) l->effects.push_back(effect_from_json(ej));
    } else {
        float cl = lj.value("crop_left", 0.0f), cr = lj.value("crop_right", 0.0f);
        float ct = lj.value("crop_top", 0.0f), cb = lj.value("crop_bottom", 0.0f);
        if (cl > 0.0f || cr > 0.0f || ct > 0.0f || cb > 0.0f) {
            int W = (int)(l->w > 0 ? l->w : 1), H = (int)(l->h > 0 ? l->h : 1);
            CropEffectParams cp;
            cp.left = (int)(cl * W + 0.5f); cp.right = (int)(cr * W + 0.5f);
            cp.top = (int)(ct * H + 0.5f); cp.bottom = (int)(cb * H + 0.5f);
            LayerEffect e; e.type = EffectType::Crop; e.enabled = true; e.crop = cp;
            l->effects.push_back(e);
        }
        if (lj.contains("chroma_key") && lj["chroma_key"].is_object()) {
            const json& ck = lj["chroma_key"];
            if (ck.value("enabled", false)) {
                LayerEffect e; e.type = EffectType::ChromaKey; e.enabled = true;
                if (ck.contains("key_color") && ck["key_color"].is_array() && ck["key_color"].size() >= 3)
                    for (int i = 0; i < 3; ++i) e.chroma_key.key_color[i] = ck["key_color"][i].get<float>();
                e.chroma_key.similarity = ck.value("similarity", 0.40f);
                e.chroma_key.smoothness = ck.value("smoothness", 0.08f);
                e.chroma_key.spill = ck.value("spill", 0.10f);
                l->effects.push_back(e);
            }
        }
    }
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
    if (l->is_solid) {
        auto solid = std::make_shared<SolidColorSource>();
        solid->name = lj.value("source_name", "Solid");
        l->source = solid;
    } else if (l->is_text) {
        auto t = std::make_shared<TextSource>();
        t->name = lj.value("source_name", "Text");
        l->source = t;
    } else if (l->is_media) {
        auto m = std::make_shared<MediaSource>();
        m->init(device, l->media_props);
        m->name = lj.value("source_name", "Media");
        l->source = m;
    } else if (l->is_browser) {
        auto b = std::make_shared<BrowserSource>();
        b->init(device, l->browser_props);
        b->name = lj.value("source_name", "Browser");
        l->source = b;
    } else if (l->is_window) {
        auto w = std::make_shared<WindowCaptureSource>();
        w->init(device, nullptr, nullptr);
        l->source = w;
    } else if (l->is_game) {
        auto g = std::make_shared<GameCaptureSource>();
        g->init(device, nullptr);
        l->source = g;
    } else if (l->is_camera) {
        auto cam = std::make_shared<CameraSource>();
        cam->init(device, l->camera_props);
        cam->name = lj.value("source_name", "Camera");
        l->source = cam;
    } else if (!l->is_comp) {
        l->source = resolve_source(lj.value("source_file", ""), lj.value("source_name", ""),
                                   registry, source_list, textures, device, file_map);
    }
    scene.add_layer(l);
    LayerId saved_id = lj.value("id", 0);
    if (saved_id != 0) id_map[saved_id] = l->id;
}

// 场景 id 重映射：加载/反序列化后，把图层的 nested_scene_id 由旧 id 映射到新分配的 id
static void remap_nested_scene_ids(SceneCollection& collection,
                                   const std::unordered_map<SceneId, SceneId>& scene_id_map) {
    for (auto& scene : collection.scenes) {
        for (auto& l : scene.layers()) {
            if (l->is_comp && l->nested_scene_id != 0) {
                auto it = scene_id_map.find(l->nested_scene_id);
                l->nested_scene_id = (it != scene_id_map.end()) ? it->second : 0;
            }
        }
    }
}

std::string serialize_collection(SceneCollection& collection) {
    json j;
    j["version"] = 2;
    j["active_scene"] = collection.active_index;

    j["scenes"] = json::array();
    for (auto& scene : collection.scenes) {
        json sj;
        sj["id"] = scene.id;
        sj["name"] = scene.name;
        sj["width"] = scene.width;
        sj["height"] = scene.height;
        sj["fps"] = scene.fps;
        sj["bg_color"] = {scene.bg_color[0], scene.bg_color[1], scene.bg_color[2], scene.bg_color[3]};
        sj["camera"]["position"] = {scene.camera.position.x, scene.camera.position.y, scene.camera.position.z};
        sj["camera"]["target"]   = {scene.camera.target.x, scene.camera.target.y, scene.camera.target.z};
        sj["camera"]["fov"]      = scene.camera.fov_deg;
        sj["camera"]["parent_id"] = scene.camera.parent_id;

        sj["layers"] = json::array();
        for (auto& l : scene.layers()) {
            json lj;
            lj["name"] = l->name;
            lj["visible"] = l->visible;
            lj["locked"] = l->locked;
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
            lj["is_solid"] = l->is_solid;
            lj["solid_color"] = {l->solid_color[0], l->solid_color[1], l->solid_color[2], l->solid_color[3]};
            lj["is_comp"] = l->is_comp;
            lj["nested_scene_id"] = l->nested_scene_id;
            lj["is_text"] = l->is_text;
            if (l->is_text) lj["text"] = text_to_json(l->text_props);
            lj["is_media"] = l->is_media;
            if (l->is_media) lj["media"] = media_to_json(l->media_props);
            lj["is_browser"] = l->is_browser;
            if (l->is_browser) lj["browser"] = browser_to_json(l->browser_props);
            lj["is_window"] = l->is_window;
            if (l->is_window) lj["window_props"] = window_props_to_json(l->window_props);
            lj["is_game"] = l->is_game;
            if (l->is_game) lj["game_props"] = game_props_to_json(l->game_props);
            lj["is_camera"] = l->is_camera;
            if (l->is_camera) lj["camera"] = camera_to_json(l->camera_props);
            lj["opacity"] = l->opacity;
            lj["effects"] = json::array();
            for (auto& e : l->effects) lj["effects"].push_back(effect_to_json(e));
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
    if (!path) return false;
    std::wstring tmp = std::wstring(path) + L".tmp";
    std::wstring bak = std::wstring(path) + L".bak";

    // 1) 写临时文件 + flush + 校验
    {
        std::ofstream ofs(tmp, std::ios::binary);
        if (!ofs) return false;
        ofs << serialize_collection(collection);
        ofs.flush();
        if (!ofs.good()) { ofs.close(); DeleteFileW(tmp.c_str()); return false; }
        ofs.close();
    }

    // 2) 已有主文件 → 轮转为 .bak（失败容错，不丢新档）
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) {
        MoveFileExW(path, bak.c_str(), MOVEFILE_REPLACE_EXISTING);
    }

    // 3) 原子移动 tmp → path
    if (!MoveFileExW(tmp.c_str(), path, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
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
        collection.reset_id_counter();
        std::unordered_map<SceneId, SceneId> scene_id_map;
        for (auto& sj : j["scenes"]) {
            Scene scene;
            SceneId old_id = sj.value("id", (SceneId)0);
            scene.id = collection.allocate_id();
            scene_id_map[old_id] = scene.id;
            scene.name = sj.value("name", "Scene");
            load_scene_comp(sj, scene);
            if (sj.contains("camera")) load_camera(sj["camera"], scene.camera);
            if (sj.contains("layers") && sj["layers"].is_array()) {
                std::unordered_map<LayerId, LayerId> id_map;
                for (auto it = sj["layers"].rbegin(); it != sj["layers"].rend(); ++it)
                    load_layer(*it, scene, registry, source_list, textures, device, file_map, id_map);
                for (auto& l : scene.layers()) {
                    if (l->parent_id != 0) {
                        auto it = id_map.find(l->parent_id);
                        l->parent_id = (it != id_map.end()) ? it->second : 0;
                    }
                }
                if (scene.camera.parent_id != 0) {
                    auto it = id_map.find(scene.camera.parent_id);
                    scene.camera.parent_id = (it != id_map.end()) ? it->second : 0;
                }
            }
            collection.scenes.push_back(std::move(scene));
        }
        remap_nested_scene_ids(collection, scene_id_map);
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
            if (scene.camera.parent_id != 0) {
                auto it = id_map.find(scene.camera.parent_id);
                scene.camera.parent_id = (it != id_map.end()) ? it->second : 0;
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
                             std::unordered_map<LayerId, LayerId>& id_map,
                             ID3D11Device* device) {
    auto l = std::make_shared<Layer>();
    l->name = lj.value("name", "layer");
    l->visible = lj.value("visible", true);
    l->locked = lj.value("locked", false);
    l->is_3d = lj.value("is_3d", false);
    l->anchor_to_world = lj.value("anchor_to_world", false);
    l->init_3d = lj.value("init_3d", false);
    l->is_null = lj.value("is_null", false);
    l->parent_id = lj.value("parent_id", 0);
    l->is_solid = lj.value("is_solid", false);
    if (lj.contains("solid_color") && lj["solid_color"].is_array() && lj["solid_color"].size() >= 4)
        for (int i = 0; i < 4; ++i) l->solid_color[i] = lj["solid_color"][i].get<float>();
    l->is_comp = lj.value("is_comp", false);
    l->nested_scene_id = lj.value("nested_scene_id", 0);   // 暂存旧 id，稍后重映射
    l->is_text = lj.value("is_text", false);
    if (l->is_text && lj.contains("text") && lj["text"].is_object())
        l->text_props = text_from_json(lj["text"]);
    l->is_media = lj.value("is_media", false);
    if (l->is_media && lj.contains("media") && lj["media"].is_object())
        l->media_props = media_from_json(lj["media"]);
    l->is_browser = lj.value("is_browser", false);
    if (l->is_browser && lj.contains("browser") && lj["browser"].is_object())
        l->browser_props = browser_from_json(lj["browser"]);
    l->is_window = lj.value("is_window", false);
    if (l->is_window && lj.contains("window_props") && lj["window_props"].is_object())
        l->window_props = window_props_from_json(lj["window_props"]);
    l->is_game = lj.value("is_game", false);
    if (l->is_game && lj.contains("game_props") && lj["game_props"].is_object())
        l->game_props = game_props_from_json(lj["game_props"]);
    l->is_camera = lj.value("is_camera", false);
    if (l->is_camera && lj.contains("camera") && lj["camera"].is_object())
        l->camera_props = camera_from_json(lj["camera"]);
    l->opacity = lj.value("opacity", 1.0f);
    // 效果栈反序列化 + 旧工程迁移（100% 兼容旧 .z2z）
    if (lj.contains("effects") && lj["effects"].is_array()) {
        for (auto& ej : lj["effects"]) l->effects.push_back(effect_from_json(ej));
    } else {
        float cl = lj.value("crop_left", 0.0f), cr = lj.value("crop_right", 0.0f);
        float ct = lj.value("crop_top", 0.0f), cb = lj.value("crop_bottom", 0.0f);
        if (cl > 0.0f || cr > 0.0f || ct > 0.0f || cb > 0.0f) {
            int W = (int)(l->w > 0 ? l->w : 1), H = (int)(l->h > 0 ? l->h : 1);
            CropEffectParams cp;
            cp.left = (int)(cl * W + 0.5f); cp.right = (int)(cr * W + 0.5f);
            cp.top = (int)(ct * H + 0.5f); cp.bottom = (int)(cb * H + 0.5f);
            LayerEffect e; e.type = EffectType::Crop; e.enabled = true; e.crop = cp;
            l->effects.push_back(e);
        }
        if (lj.contains("chroma_key") && lj["chroma_key"].is_object()) {
            const json& ck = lj["chroma_key"];
            if (ck.value("enabled", false)) {
                LayerEffect e; e.type = EffectType::ChromaKey; e.enabled = true;
                if (ck.contains("key_color") && ck["key_color"].is_array() && ck["key_color"].size() >= 3)
                    for (int i = 0; i < 3; ++i) e.chroma_key.key_color[i] = ck["key_color"][i].get<float>();
                e.chroma_key.similarity = ck.value("similarity", 0.40f);
                e.chroma_key.smoothness = ck.value("smoothness", 0.08f);
                e.chroma_key.spill = ck.value("spill", 0.10f);
                l->effects.push_back(e);
            }
        }
    }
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
    if (l->is_solid) {
        auto solid = std::make_shared<SolidColorSource>();
        solid->name = lj.value("source_name", "Solid");
        l->source = solid;
    } else if (l->is_text) {
        auto t = std::make_shared<TextSource>();
        t->name = lj.value("source_name", "Text");
        l->source = t;
    } else if (l->is_media) {
        auto m = std::make_shared<MediaSource>();
        m->init(device, l->media_props);
        m->name = lj.value("source_name", "Media");
        l->source = m;
    } else if (l->is_browser) {
        auto b = std::make_shared<BrowserSource>();
        b->init(device, l->browser_props);
        b->name = lj.value("source_name", "Browser");
        l->source = b;
    } else if (l->is_window) {
        auto w = std::make_shared<WindowCaptureSource>();
        w->init(device, nullptr, nullptr);
        l->source = w;
    } else if (l->is_game) {
        auto g = std::make_shared<GameCaptureSource>();
        g->init(device, nullptr);
        l->source = g;
    } else if (l->is_camera) {
        auto cam = std::make_shared<CameraSource>();
        cam->init(device, l->camera_props);
        cam->name = lj.value("source_name", "Camera");
        l->source = cam;
    } else if (!l->is_comp) {
        l->source = match_source(lj.value("source_file", ""), lj.value("source_name", ""), source_list);
    }
    scene.add_layer(l);
    LayerId saved_id = lj.value("id", 0);
    if (saved_id != 0) id_map[saved_id] = l->id;
}

bool deserialize_collection(const std::string& text, SceneCollection& collection,
                            const std::vector<std::shared_ptr<Z2ZSource>>& source_list,
                            ID3D11Device* device) {
    json j;
    try { j = json::parse(text); }
    catch (...) { return false; }

    int version = j.value("version", 1);
    if (version >= 2 && j.contains("scenes") && j["scenes"].is_array()) {
        collection.scenes.clear();
        collection.reset_id_counter();
        std::unordered_map<SceneId, SceneId> scene_id_map;
        for (auto& sj : j["scenes"]) {
            Scene scene;
            SceneId old_id = sj.value("id", (SceneId)0);
            scene.id = collection.allocate_id();
            scene_id_map[old_id] = scene.id;
            scene.name = sj.value("name", "Scene");
            load_scene_comp(sj, scene);
            if (sj.contains("camera")) load_camera(sj["camera"], scene.camera);
            if (sj.contains("layers") && sj["layers"].is_array()) {
                std::unordered_map<LayerId, LayerId> id_map;
                for (auto it = sj["layers"].rbegin(); it != sj["layers"].rend(); ++it)
                    load_layer_match(*it, scene, source_list, id_map, device);
                for (auto& l : scene.layers()) {
                    if (l->parent_id != 0) {
                        auto it = id_map.find(l->parent_id);
                        l->parent_id = (it != id_map.end()) ? it->second : 0;
                    }
                }
                if (scene.camera.parent_id != 0) {
                    auto it = id_map.find(scene.camera.parent_id);
                    scene.camera.parent_id = (it != id_map.end()) ? it->second : 0;
                }
            }
            collection.scenes.push_back(std::move(scene));
        }
        remap_nested_scene_ids(collection, scene_id_map);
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
            for (auto it = j["layers"].rbegin(); it != j["layers"].rend(); ++it)
                load_layer_match(*it, scene, source_list, id_map, device);
            for (auto& l : scene.layers()) {
                if (l->parent_id != 0) {
                    auto it = id_map.find(l->parent_id);
                    l->parent_id = (it != id_map.end()) ? it->second : 0;
                }
            }
            if (scene.camera.parent_id != 0) {
                auto it = id_map.find(scene.camera.parent_id);
                scene.camera.parent_id = (it != id_map.end()) ? it->second : 0;
            }
        }
    }
    return true;
}

} // namespace z2z
