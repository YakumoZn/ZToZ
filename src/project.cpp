#define NOMINMAX
#include "project.h"
#include "command.h"
#include "plugin_manager.h"
#include "diagnostics.h"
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
#include <unordered_set>
#include <cmath>
#include <algorithm>
#include <climits>
#include <cstdint>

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

static float safe_float_value(const json& v, float def) {
    if (!v.is_number()) return def;
    const float f = v.get<float>();
    return std::isfinite(f) ? f : def;
}
static float clamp_finite(float v, float lo, float hi, float def) {
    if (!std::isfinite(v)) return def;
    return v < lo ? lo : (v > hi ? hi : v);
}
static float json_float(const json& j, const char* key, float def) {
    if (!j.is_object() || !j.contains(key)) return def;
    return safe_float_value(j[key], def);
}
static int json_int(const json& j, const char* key, int def) {
    if (!j.is_object() || !j.contains(key)) return def;
    const json& v = j[key];
    if (v.is_number_unsigned()) {
        const uint64_t n = v.get<uint64_t>();
        return n > (uint64_t)INT_MAX ? def : (int)n;
    }
    if (v.is_number_integer()) {
        const long long n = v.get<long long>();
        if (n < (long long)INT_MIN || n > (long long)INT_MAX) return def;
        return (int)n;
    }
    if (v.is_number_float()) {
        const double d = v.get<double>();
        if (!std::isfinite(d) || d < (double)INT_MIN || d > (double)INT_MAX) return def;
        return (int)d;
    }
    return def;
}
static uint64_t json_uint(const json& j, const char* key, uint64_t def) {
    if (!j.is_object() || !j.contains(key)) return def;
    const json& v = j[key];
    if (v.is_number_unsigned()) return v.get<uint64_t>();
    if (v.is_number_integer()) {
        const long long n = v.get<long long>();
        return n < 0 ? def : (uint64_t)n;
    }
    if (v.is_number_float()) {
        const double d = v.get<double>();
        if (!std::isfinite(d) || d < 0.0 || d > (double)UINT64_MAX) return def;
        return (uint64_t)d;
    }
    return def;
}
static bool json_bool(const json& j, const char* key, bool def) {
    if (!j.is_object() || !j.contains(key) || !j[key].is_boolean()) return def;
    return j[key].get<bool>();
}
static std::string json_string(const json& j, const char* key, const std::string& def) {
    if (!j.is_object() || !j.contains(key) || !j[key].is_string()) return def;
    return j[key].get<std::string>();
}
static XMFLOAT3 get_vec3(const json& v, const XMFLOAT3& def) {
    if (!v.is_array() || v.size() < 3) return def;
    return {safe_float_value(v[0], def.x), safe_float_value(v[1], def.y), safe_float_value(v[2], def.z)};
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
    if (j.contains("position")) cam.position = get_vec3(j["position"], cam.position);
    if (j.contains("target"))   cam.target = get_vec3(j["target"], cam.target);
    if (j.contains("up"))       cam.up = get_vec3(j["up"], cam.up);
    cam.fov_deg = json_float(j, "fov", cam.fov_deg);
    cam.parent_id = (LayerId)json_uint(j, "parent_id", cam.parent_id);   // 暂存旧 id，稍后经 id_map 重映射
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
    p.method = std::max(0, std::min(p.method, 2));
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
    p.mode = std::max(0, std::min(p.mode, 2));
    p.hotkey = std::max(0, std::min(p.hotkey, 4));
    return p;
}
static json effect_to_json(const LayerEffect& e) {
    LayerEffect le = e;
    // 5.0-B：UI 通过 AddLayerEffect 入栈的插件组件使用临时效果令牌；
    // 保存/撤销快照前先归一化为 PluginComponent 并补齐组件元信息。
    plugin_manager_instance().normalize_effect(le);
    json j;
    j["id"] = le.instance_id;
    const IEffectHandler* h = find_effect_handler(le.type);
    j["type"] = h ? h->descriptor().id_str : "crop";
    j["enabled"] = le.enabled;
    if (h) h->serialize_params(le, j);
    return j;
}
// 返回 false 表示未知效果器/畸形效果数据：安全跳过，保留图层其余效果。
static bool effect_from_json(const json& j, LayerEffect& out) {
    if (!j.is_object()) return false;
    try {
        LayerEffect e;
        e.instance_id = json_uint(j, "id", 0);
        note_effect_instance_id(e.instance_id);
        const std::string t = json_string(j, "type", "crop");
        const IEffectHandler* h = find_effect_handler_by_id(t);
        if (!h) return false;   // 未知效果器 ID：不再伪装成 Crop
        e.type = h->descriptor().type;
        e.enabled = json_bool(j, "enabled", true);
        h->deserialize_params(e, j);
        out = e;
        return true;
    } catch (...) {
        return false;
    }
}

static void load_scene_comp(const json& sj, Scene& scene) {
    if (!sj.is_object()) return;
    scene.width = json_int(sj, "width", 1920);
    scene.height = json_int(sj, "height", 1080);
    scene.fps = json_int(sj, "fps", 60);
    if (sj.contains("bg_color") && sj["bg_color"].is_array() && sj["bg_color"].size() >= 4) {
        for (int i = 0; i < 4; ++i) scene.bg_color[i] = safe_float_value(sj["bg_color"][i], scene.bg_color[i]);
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
    t.font_size = std::max(1, std::min(t.font_size, 512));
    t.align = std::max(0, std::min(t.align, 2));
    t.outline_size = std::max(1, std::min(t.outline_size, 20));
    t.extents_w = std::max(1, std::min(t.extents_w, 8192));
    t.extents_h = std::max(1, std::min(t.extents_h, 8192));
    for (int i = 0; i < 4; ++i) {
        t.color[i] = clamp_finite(t.color[i], 0.0f, 1.0f, 1.0f);
        t.outline_color[i] = clamp_finite(t.outline_color[i], 0.0f, 1.0f, 0.0f);
        t.bg_color[i] = clamp_finite(t.bg_color[i], 0.0f, 1.0f, 0.0f);
    }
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
    m.speed = clamp_finite(m.speed, 0.01f, 16.0f, 1.0f);
    m.volume = clamp_finite(m.volume, 0.0f, 2.0f, 1.0f);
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
    b.width = std::max(1, std::min(b.width, 8192));
    b.height = std::max(1, std::min(b.height, 8192));
    b.fps = std::max(1, std::min(b.fps, 240));
    b.volume = clamp_finite(b.volume, 0.0f, 2.0f, 1.0f);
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
    c.width = std::max(1, std::min(c.width, 8192));
    c.height = std::max(1, std::min(c.height, 8192));
    c.fps = std::max(1, std::min(c.fps, 240));
    return c;
}

static void load_layer(const json& lj, Scene& scene,
                       SourceRegistry& registry,
                       std::vector<std::shared_ptr<Z2ZSource>>& source_list,
                       std::vector<ID3D11ShaderResourceView*>& textures,
                       ID3D11Device* device,
                       std::unordered_map<std::string, std::shared_ptr<Z2ZSource>>& file_map,
                       std::unordered_map<LayerId, LayerId>& id_map) {
    if (!lj.is_object()) return;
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
    l->is_plugin_source = lj.value("is_plugin_source", false);
    if (l->is_plugin_source) {
        l->plugin_source_plugin_id = lj.value("plugin_id", "");
        l->plugin_source_id = lj.value("source_id", "");
        if (lj.contains("params")) l->plugin_source_params = lj["params"];
    }
    l->opacity = lj.value("opacity", 1.0f);
    // 效果栈反序列化 + 旧工程迁移（100% 兼容旧 .z2z）
    if (lj.contains("effects") && lj["effects"].is_array()) {
        for (auto& ej : lj["effects"]) {
            LayerEffect e;
            if (effect_from_json(ej, e)) l->effects.push_back(e);
        }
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
    if (l->is_plugin_source) {
        auto ps = plugin_manager_instance().create_plugin_source(
            l->plugin_source_plugin_id, l->plugin_source_id, l->plugin_source_params, device);
        if (ps) {
            registry.add(ps);
            source_list.push_back(ps);
            l->source = ps;
            l->plugin_source_missing = false;
        } else {
            l->plugin_source_missing = true;
            l->source = nullptr;
            diag_log("plugin", "missing source preserved: %s/%s",
                     l->plugin_source_plugin_id.c_str(), l->plugin_source_id.c_str());
        }
    } else if (l->is_solid) {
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
    const LayerId saved_id = (LayerId)json_uint(lj, "id", 0);
    scene.add_layer(l);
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

static void sanitize_effect_params(LayerEffect& e) {
    auto fc = [](float v, float lo, float hi, float def) { return clamp_finite(v, lo, hi, def); };
    switch (e.type) {
    case EffectType::Crop:
        e.crop.left = std::max(0, std::min(e.crop.left, 100000));
        e.crop.right = std::max(0, std::min(e.crop.right, 100000));
        e.crop.top = std::max(0, std::min(e.crop.top, 100000));
        e.crop.bottom = std::max(0, std::min(e.crop.bottom, 100000));
        break;
    case EffectType::ChromaKey:
        for (int i = 0; i < 3; ++i) e.chroma_key.key_color[i] = fc(e.chroma_key.key_color[i], 0.0f, 1.0f, 0.0f);
        e.chroma_key.similarity = fc(e.chroma_key.similarity, 0.0f, 1.0f, 0.40f);
        e.chroma_key.smoothness = fc(e.chroma_key.smoothness, 0.0f, 1.0f, 0.08f);
        e.chroma_key.spill = fc(e.chroma_key.spill, 0.0f, 1.0f, 0.10f);
        break;
    case EffectType::ColorCorrection:
        e.color_correction.gamma = fc(e.color_correction.gamma, 0.10f, 3.0f, 1.0f);
        e.color_correction.contrast = fc(e.color_correction.contrast, -1.0f, 1.0f, 0.0f);
        e.color_correction.brightness = fc(e.color_correction.brightness, -1.0f, 1.0f, 0.0f);
        e.color_correction.saturation = fc(e.color_correction.saturation, -1.0f, 1.0f, 0.0f);
        e.color_correction.hue_shift = fc(e.color_correction.hue_shift, -180.0f, 180.0f, 0.0f);
        break;
    case EffectType::RoundedRect:
        e.rounded_rect.radius_px = fc(e.rounded_rect.radius_px, 0.0f, 512.0f, 24.0f);
        e.rounded_rect.feather_px = fc(e.rounded_rect.feather_px, 0.0f, 64.0f, 1.0f);
        e.rounded_rect.border_width_px = fc(e.rounded_rect.border_width_px, 0.0f, 64.0f, 0.0f);
        for (int i = 0; i < 4; ++i) e.rounded_rect.border_color[i] = fc(e.rounded_rect.border_color[i], 0.0f, 1.0f, 1.0f);
        break;
    case EffectType::ShapeMask:
        e.shape_mask.shape = std::max(0, std::min(e.shape_mask.shape, 3));
        e.shape_mask.feather = fc(e.shape_mask.feather, 0.0f, 0.5f, 0.05f);
        e.shape_mask.corner_radius = fc(e.shape_mask.corner_radius, 0.0f, 0.5f, 0.15f);
        e.shape_mask.scale_x = fc(e.shape_mask.scale_x, 0.05f, 1.5f, 1.0f);
        e.shape_mask.scale_y = fc(e.shape_mask.scale_y, 0.05f, 1.5f, 1.0f);
        e.shape_mask.offset_x = fc(e.shape_mask.offset_x, -0.5f, 0.5f, 0.0f);
        e.shape_mask.offset_y = fc(e.shape_mask.offset_y, -0.5f, 0.5f, 0.0f);
        break;
    case EffectType::Blur:
        e.blur.strength = fc(e.blur.strength, 0.0f, 100.0f, 20.0f);
        break;
    case EffectType::DropShadow:
        for (int i = 0; i < 3; ++i) e.drop_shadow.color[i] = fc(e.drop_shadow.color[i], 0.0f, 1.0f, 0.0f);
        e.drop_shadow.opacity = fc(e.drop_shadow.opacity, 0.0f, 1.0f, 0.6f);
        e.drop_shadow.offset_x = fc(e.drop_shadow.offset_x, -100.0f, 100.0f, 8.0f);
        e.drop_shadow.offset_y = fc(e.drop_shadow.offset_y, -100.0f, 100.0f, 8.0f);
        e.drop_shadow.blur = fc(e.drop_shadow.blur, 0.0f, 64.0f, 16.0f);
        break;
    case EffectType::AudioGain:
        e.gain.gain_db = fc(e.gain.gain_db, -30.0f, 30.0f, 0.0f);
        break;
    case EffectType::AudioGate: {
        e.gate.close_threshold_db = fc(e.gate.close_threshold_db, -60.0f, 0.0f, -32.0f);
        e.gate.open_threshold_db = fc(e.gate.open_threshold_db, -60.0f, 0.0f, -26.0f);
        if (e.gate.open_threshold_db < e.gate.close_threshold_db) e.gate.open_threshold_db = e.gate.close_threshold_db;
        e.gate.attack_ms = fc(e.gate.attack_ms, 0.0f, 500.0f, 25.0f);
        e.gate.hold_ms = fc(e.gate.hold_ms, 0.0f, 2000.0f, 200.0f);
        e.gate.release_ms = fc(e.gate.release_ms, 0.0f, 2000.0f, 150.0f);
        break;
    }
    case EffectType::AudioCompressor:
        e.compressor.threshold_db = fc(e.compressor.threshold_db, -60.0f, 0.0f, -18.0f);
        e.compressor.ratio = fc(e.compressor.ratio, 1.0f, 32.0f, 4.0f);
        e.compressor.attack_ms = fc(e.compressor.attack_ms, 0.0f, 200.0f, 6.0f);
        e.compressor.release_ms = fc(e.compressor.release_ms, 0.0f, 2000.0f, 60.0f);
        e.compressor.output_gain_db = fc(e.compressor.output_gain_db, -30.0f, 30.0f, 0.0f);
        break;
    default:
        break;
    }
}

// 坏工程/坏撤销快照载入后的统一钳位与悬空/环清理。
static void sanitize_loaded_collection(SceneCollection& collection) {
    auto clamp_int = [](int v, int lo, int hi, int def) { return v < lo ? lo : (v > hi ? hi : v); };
    auto vec_finite = [](XMFLOAT3& v, const XMFLOAT3& def) {
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) v = def;
    };
    for (auto& scene : collection.scenes) {
        scene.width = clamp_int(scene.width, 1, 8192, 1920);
        scene.height = clamp_int(scene.height, 1, 8192, 1080);
        scene.fps = clamp_int(scene.fps, 1, 240, 60);
        for (int i = 0; i < 4; ++i) scene.bg_color[i] = clamp_finite(scene.bg_color[i], 0.0f, 1.0f, 0.0f);

        scene.camera.fov_deg = clamp_finite(scene.camera.fov_deg, 1.0f, 179.0f, 60.0f);
        vec_finite(scene.camera.position, XMFLOAT3{ 0.0f, 0.0f, -5.0f });
        vec_finite(scene.camera.target, XMFLOAT3{ 0.0f, 0.0f, 0.0f });
        vec_finite(scene.camera.up, XMFLOAT3{ 0.0f, 1.0f, 0.0f });
        if (scene.camera.up.x == 0.0f && scene.camera.up.y == 0.0f && scene.camera.up.z == 0.0f)
            scene.camera.up = XMFLOAT3{ 0.0f, 1.0f, 0.0f };

        for (auto& l : scene.layers()) {
            l->opacity = clamp_finite(l->opacity, 0.0f, 1.0f, 1.0f);
            l->x = clamp_finite(l->x, -1.0e7f, 1.0e7f, 0.0f);
            l->y = clamp_finite(l->y, -1.0e7f, 1.0e7f, 0.0f);
            l->w = clamp_finite(l->w, 1.0f, 16384.0f, 100.0f);
            l->h = clamp_finite(l->h, 1.0f, 16384.0f, 100.0f);
            l->rot_deg = clamp_finite(l->rot_deg, -36000.0f, 36000.0f, 0.0f);
            vec_finite(l->position, XMFLOAT3{ 0.0f, 0.0f, 0.0f });
            vec_finite(l->rotation_deg, XMFLOAT3{ 0.0f, 0.0f, 0.0f });
            vec_finite(l->anchor_point, XMFLOAT3{ 0.0f, 0.0f, 0.0f });
            l->scale.x = clamp_finite(l->scale.x, 0.01f, 100.0f, 1.0f);
            l->scale.y = clamp_finite(l->scale.y, 0.01f, 100.0f, 1.0f);
            l->scale.z = clamp_finite(l->scale.z, 0.01f, 100.0f, 1.0f);
            l->audio_volume = clamp_finite(l->audio_volume, 0.0f, 2.0f, 1.0f);
            l->audio_ref_dist = clamp_finite(l->audio_ref_dist, 0.01f, 1000.0f, 2.0f);
            l->audio_max_dist = clamp_finite(l->audio_max_dist, 0.01f, 1000.0f, 15.0f);
            if ((int)l->audio_kind < 0 || (int)l->audio_kind > 2) l->audio_kind = AudioCaptureKind::DesktopLoopback;

            for (int i = 0; i < 4; ++i) l->solid_color[i] = clamp_finite(l->solid_color[i], 0.0f, 1.0f, 1.0f);
            l->text_props.font_size = clamp_int(l->text_props.font_size, 1, 512, 48);
            l->text_props.align = clamp_int(l->text_props.align, 0, 2, 0);
            l->text_props.outline_size = clamp_int(l->text_props.outline_size, 1, 20, 2);
            l->text_props.extents_w = clamp_int(l->text_props.extents_w, 1, 8192, 600);
            l->text_props.extents_h = clamp_int(l->text_props.extents_h, 1, 8192, 200);
            for (int i = 0; i < 4; ++i) {
                l->text_props.color[i] = clamp_finite(l->text_props.color[i], 0.0f, 1.0f, 1.0f);
                l->text_props.outline_color[i] = clamp_finite(l->text_props.outline_color[i], 0.0f, 1.0f, 0.0f);
                l->text_props.bg_color[i] = clamp_finite(l->text_props.bg_color[i], 0.0f, 1.0f, 0.0f);
            }
            l->media_props.speed = clamp_finite(l->media_props.speed, 0.01f, 16.0f, 1.0f);
            l->media_props.volume = clamp_finite(l->media_props.volume, 0.0f, 2.0f, 1.0f);
            l->browser_props.width = clamp_int(l->browser_props.width, 1, 8192, 800);
            l->browser_props.height = clamp_int(l->browser_props.height, 1, 8192, 600);
            l->browser_props.fps = clamp_int(l->browser_props.fps, 1, 240, 30);
            l->browser_props.volume = clamp_finite(l->browser_props.volume, 0.0f, 2.0f, 1.0f);
            l->camera_props.width = clamp_int(l->camera_props.width, 1, 8192, 1280);
            l->camera_props.height = clamp_int(l->camera_props.height, 1, 8192, 720);
            l->camera_props.fps = clamp_int(l->camera_props.fps, 1, 240, 30);
            l->window_props.method = clamp_int(l->window_props.method, 0, 2, 0);
            l->game_props.mode = clamp_int(l->game_props.mode, 0, 2, 0);
            l->game_props.hotkey = clamp_int(l->game_props.hotkey, 0, 4, 0);

            for (auto& e : l->effects) sanitize_effect_params(e);
        }

        // 父级环/悬空父级：沿父链检测，任一点缺失或回到已访问节点即解绑。
        for (auto& l : scene.layers()) {
            std::unordered_set<LayerId> seen;
            LayerId cur = l->id;
            bool invalid = false;
            while (cur != 0) {
                if (!seen.insert(cur).second) { invalid = true; break; }
                auto node = scene.layer(cur);
                if (!node) { invalid = true; break; }
                cur = node->parent_id;
            }
            if (invalid) l->parent_id = 0;
        }
        if (scene.camera.parent_id != 0 && !scene.layer(scene.camera.parent_id))
            scene.camera.parent_id = 0;

        // 嵌套合成环：加载的 .z2z 也不能通过 A->B->A 触发递归；保留合法嵌套。
        for (auto& l : scene.layers()) {
            if (l->is_comp && l->nested_scene_id != 0) {
                if (!collection.find_scene(l->nested_scene_id) ||
                    collection.would_create_scene_cycle(scene.id, l->nested_scene_id))
                    l->nested_scene_id = 0;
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
            const PluginSource* ps = l->source ? dynamic_cast<PluginSource*>(l->source.get()) : nullptr;
            if (l->is_plugin_source || ps) {
                lj["is_plugin_source"] = true;
                if (ps) {
                    lj["plugin_id"] = ps->plugin_id();
                    lj["source_id"] = ps->source_id();
                    lj["params"] = ps->params();
                } else {
                    lj["plugin_id"] = l->plugin_source_plugin_id;
                    lj["source_id"] = l->plugin_source_id;
                    lj["params"] = l->plugin_source_params;
                }
            }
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

    if (!j.is_object()) return false;
    // 切换/重载工程：先销毁旧工程的组件实例与自定义源实例；新实例由下一帧同步按需重建。
    plugin_manager_instance().release_all_component_instances();
    plugin_manager_instance().release_all_source_runtimes();
    std::unordered_map<std::string, std::shared_ptr<Z2ZSource>> file_map;
    const int version = json_int(j, "version", 1);
    try {
        if (version >= 2 && j.contains("scenes") && j["scenes"].is_array()) {
            collection.scenes.clear();
            collection.reset_id_counter();
            std::unordered_map<SceneId, SceneId> scene_id_map;
            for (auto& sj : j["scenes"]) {
                if (!sj.is_object()) continue;
                try {
                    Scene scene;
                    const SceneId old_id = (SceneId)json_uint(sj, "id", 0);
                    scene.id = collection.allocate_id();
                    scene.name = json_string(sj, "name", "Scene");
                    load_scene_comp(sj, scene);
                    if (sj.contains("camera") && sj["camera"].is_object()) load_camera(sj["camera"], scene.camera);
                    if (sj.contains("layers") && sj["layers"].is_array()) {
                        std::unordered_map<LayerId, LayerId> id_map;
                        for (auto it = sj["layers"].rbegin(); it != sj["layers"].rend(); ++it) {
                            try { load_layer(*it, scene, registry, source_list, textures, device, file_map, id_map); }
                            catch (...) { continue; }   // 单个畸形图层跳过，其余继续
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
                    scene_id_map[old_id] = scene.id;
                    collection.scenes.push_back(std::move(scene));
                } catch (...) {
                    continue;   // 单个畸形场景跳过
                }
            }
            remap_nested_scene_ids(collection, scene_id_map);
            if (collection.scenes.empty()) collection.clear_to_single();
            collection.active_index = json_int(j, "active_scene", 0);
            if (collection.active_index < 0 || collection.active_index >= (int)collection.scenes.size())
                collection.active_index = 0;
        } else {
            // version 1：单场景旧格式
            collection.clear_to_single();
            Scene& scene = collection.scenes[0];
            scene.name = json_string(j, "name", "Scene");
            if (j.contains("camera") && j["camera"].is_object()) load_camera(j["camera"], scene.camera);
            if (j.contains("layers") && j["layers"].is_array()) {
                std::unordered_map<LayerId, LayerId> id_map;
                for (auto& lj : j["layers"]) {
                    try { load_layer(lj, scene, registry, source_list, textures, device, file_map, id_map); }
                    catch (...) { continue; }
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
            collection.active_index = 0;
        }
        sanitize_loaded_collection(collection);
        return true;
    } catch (...) {
        return false;
    }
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
    if (!lj.is_object()) return;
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
    l->is_plugin_source = lj.value("is_plugin_source", false);
    if (l->is_plugin_source) {
        l->plugin_source_plugin_id = lj.value("plugin_id", "");
        l->plugin_source_id = lj.value("source_id", "");
        if (lj.contains("params")) l->plugin_source_params = lj["params"];
    }
    l->opacity = lj.value("opacity", 1.0f);
    // 效果栈反序列化 + 旧工程迁移（100% 兼容旧 .z2z）
    if (lj.contains("effects") && lj["effects"].is_array()) {
        for (auto& ej : lj["effects"]) {
            LayerEffect e;
            if (effect_from_json(ej, e)) l->effects.push_back(e);
        }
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
    if (l->is_plugin_source) {
        auto ps = plugin_manager_instance().create_plugin_source(
            l->plugin_source_plugin_id, l->plugin_source_id, l->plugin_source_params, device);
        if (ps) {
            l->source = ps;
            l->plugin_source_missing = false;
        } else {
            l->plugin_source_missing = true;
            l->source = nullptr;
            diag_log("plugin", "missing source preserved: %s/%s",
                     l->plugin_source_plugin_id.c_str(), l->plugin_source_id.c_str());
        }
    } else if (l->is_solid) {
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
    const LayerId saved_id = (LayerId)json_uint(lj, "id", 0);
    scene.add_layer(l);
    if (saved_id != 0) id_map[saved_id] = l->id;
}

bool deserialize_collection(const std::string& text, SceneCollection& collection,
                            const std::vector<std::shared_ptr<Z2ZSource>>& source_list,
                            ID3D11Device* device) {
    json j;
    try { j = json::parse(text); }
    catch (...) { return false; }

    if (!j.is_object()) return false;
    // 撤销/重做/历史快照恢复：旧组件实例/自定义源实例先销毁，随后按新效果栈重建。
    plugin_manager_instance().release_all_component_instances();
    plugin_manager_instance().release_all_source_runtimes();
    const int version = json_int(j, "version", 1);
    try {
        if (version >= 2 && j.contains("scenes") && j["scenes"].is_array()) {
            collection.scenes.clear();
            collection.reset_id_counter();
            std::unordered_map<SceneId, SceneId> scene_id_map;
            for (auto& sj : j["scenes"]) {
                if (!sj.is_object()) continue;
                try {
                    Scene scene;
                    const SceneId old_id = (SceneId)json_uint(sj, "id", 0);
                    scene.id = collection.allocate_id();
                    scene.name = json_string(sj, "name", "Scene");
                    load_scene_comp(sj, scene);
                    if (sj.contains("camera") && sj["camera"].is_object()) load_camera(sj["camera"], scene.camera);
                    if (sj.contains("layers") && sj["layers"].is_array()) {
                        std::unordered_map<LayerId, LayerId> id_map;
                        for (auto it = sj["layers"].rbegin(); it != sj["layers"].rend(); ++it) {
                            try { load_layer_match(*it, scene, source_list, id_map, device); }
                            catch (...) { continue; }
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
                    scene_id_map[old_id] = scene.id;
                    collection.scenes.push_back(std::move(scene));
                } catch (...) {
                    continue;
                }
            }
            remap_nested_scene_ids(collection, scene_id_map);
            if (collection.scenes.empty()) collection.clear_to_single();
            collection.active_index = json_int(j, "active_scene", 0);
            if (collection.active_index < 0 || collection.active_index >= (int)collection.scenes.size())
                collection.active_index = 0;
        } else {
            collection.clear_to_single();
            Scene& scene = collection.scenes[0];
            scene.name = json_string(j, "name", "Scene");
            if (j.contains("camera") && j["camera"].is_object()) load_camera(j["camera"], scene.camera);
            if (j.contains("layers") && j["layers"].is_array()) {
                std::unordered_map<LayerId, LayerId> id_map;
                for (auto it = j["layers"].rbegin(); it != j["layers"].rend(); ++it) {
                    try { load_layer_match(*it, scene, source_list, id_map, device); }
                    catch (...) { continue; }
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
            collection.active_index = 0;
        }
        sanitize_loaded_collection(collection);
        return true;
    } catch (...) {
        return false;
    }
}

} // namespace z2z
