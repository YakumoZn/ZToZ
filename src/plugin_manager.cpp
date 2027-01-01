// ZToZ v0.5.0 —— 原生 DLL 插件管理器实现。
// 设计要点：
//   - plugins\<subdir>\manifest.json 单层扫描，目录/入口严格隔离。
//   - LoadLibraryExW 使用 DLL_LOAD_DIR | DEFAULT_DIRS，私有 DLL 留在插件目录内。
//   - 所有插件导出函数与回调均经过无 C++ 析构对象的 SEH 包装；硬件异常只隔离该插件。
//   - 宿主 API 不提供读取本机持久化 rtmp_key 的 getter，session target 只写。
#include "plugin_manager.h"
#include "settings.h"
#include "diagnostics.h"
#include "version.h"
#include "hotkey_manager.h"
#include "scene.h"
#include "plugin_ui.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <exception>
#include <iterator>
#include <set>
#include <unordered_set>

#include <shellapi.h>
#include <d3dcompiler.h>
#include <nlohmann/json.hpp>
#pragma comment(lib, "d3dcompiler.lib")

namespace z2z {
namespace {

using nlohmann::json;

// ---- SEH 包装：函数内不得出现带析构的局部对象 ----
static bool seh_load_library(const wchar_t* path, HMODULE* out_module, unsigned long* code) {
    __try {
        *out_module = LoadLibraryExW(path, nullptr,
                                     LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out_module = nullptr;
        *code = (unsigned long)GetExceptionCode();
        return false;
    }
}

static bool seh_free_library(HMODULE module, unsigned long* code) {
    __try {
        FreeLibrary(module);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = (unsigned long)GetExceptionCode();
        return false;
    }
}

static bool seh_query(PluginQueryFn fn, const Z2zPluginInfo** out_info, unsigned long* code) {
    __try {
        *out_info = fn();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out_info = nullptr;
        *code = (unsigned long)GetExceptionCode();
        return false;
    }
}

static bool seh_copy_plugin_info(const Z2zPluginInfo* src, Z2zPluginInfo* dst, unsigned long* code) {
    __try {
        *dst = *src;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = (unsigned long)GetExceptionCode();
        return false;
    }
}

// 返回 1=成功，0=超过缓冲区，-1=硬件异常。
static int seh_copy_string(const char* src, char* dst, size_t cap, unsigned long* code) {
    __try {
        if (!src) {
            if (cap > 0) dst[0] = 0;
            return 1;
        }
        size_t i = 0;
        while (i + 1 < cap && src[i] != 0) {
            dst[i] = src[i];
            ++i;
        }
        if (cap > 0) dst[i] = 0;
        return src[i] == 0 ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = (unsigned long)GetExceptionCode();
        if (cap > 0) dst[0] = 0;
        return -1;
    }
}

static bool seh_init_plugin(PluginInitFn fn, const Z2zHostApi* host, int* out_rc, unsigned long* code) {
    __try {
        *out_rc = fn(host);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out_rc = Z2Z_PLUGIN_ERROR;
        *code = (unsigned long)GetExceptionCode();
        return false;
    }
}

static bool seh_shutdown_plugin(PluginShutdownFn fn, unsigned long* code) {
    __try {
        fn();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = (unsigned long)GetExceptionCode();
        return false;
    }
}

static bool seh_menu_callback(Z2zMenuCallback cb, void* user_data, const char* item_id,
                              unsigned long* code) {
    __try {
        cb(user_data, item_id);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = (unsigned long)GetExceptionCode();
        return false;
    }
}

static bool seh_event_callback(Z2zEventCallback cb, void* user_data, uint32_t event_type,
                               unsigned long* code) {
    __try {
        cb(user_data, event_type);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = (unsigned long)GetExceptionCode();
        return false;
    }
}

static bool seh_panel_callback(Z2zPanelRenderCallback cb, Z2zUiCtx* ui, void* user_data,
                               unsigned long* code) {
    __try {
        cb(ui, user_data);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = (unsigned long)GetExceptionCode();
        return false;
    }
}

static bool seh_component_create(Z2zComponentCreateFn fn, uint64_t layer_id, uint64_t instance_id,
                                 void* user_data, void** out_inst, unsigned long* code) {
    __try {
        *out_inst = fn(layer_id, instance_id, user_data);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out_inst = nullptr;
        *code = (unsigned long)GetExceptionCode();
        return false;
    }
}

static bool seh_component_void(Z2zComponentDestroyFn fn, void* comp_inst, unsigned long* code) {
    __try {
        fn(comp_inst);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = (unsigned long)GetExceptionCode();
        return false;
    }
}

static bool seh_component_enable(Z2zComponentEnableFn fn, void* comp_inst, int enabled,
                                 unsigned long* code) {
    __try {
        fn(comp_inst, enabled);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = (unsigned long)GetExceptionCode();
        return false;
    }
}

static bool seh_component_tick(Z2zComponentTickFn fn, void* comp_inst, const Z2zPropReader* props,
                               Z2zLayerRuntimeTransform* rt, unsigned long* code) {
    __try {
        fn(comp_inst, props, rt);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = (unsigned long)GetExceptionCode();
        return false;
    }
}

static bool seh_component_audio(Z2zComponentAudioFn fn, void* comp_inst, const Z2zPropReader* props,
                                float* pcm, int frames, int sample_rate, unsigned long* code) {
    __try {
        fn(comp_inst, props, pcm, frames, sample_rate);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = (unsigned long)GetExceptionCode();
        return false;
    }
}

static bool seh_component_prepare_shader(Z2zComponentPrepareShaderFn fn, void* comp_inst,
                                         const Z2zPropReader* props,
                                         const Z2zLayerRuntimeTransform* rt,
                                         float out_params[16], unsigned long* code) {
    __try {
        fn(comp_inst, props, rt, out_params);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = (unsigned long)GetExceptionCode();
        return false;
    }
}

static bool seh_source_create(Z2zSourceCreateFn fn, void* source_handle, void* user_data,
                              void** out_inst, unsigned long* code) {
    __try {
        *out_inst = fn(source_handle, user_data);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out_inst = nullptr;
        *code = (unsigned long)GetExceptionCode();
        return false;
    }
}

static bool seh_source_destroy(Z2zSourceDestroyFn fn, void* source_inst, unsigned long* code) {
    __try {
        fn(source_inst);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = (unsigned long)GetExceptionCode();
        return false;
    }
}

static bool seh_source_props_changed(Z2zSourcePropsChangedFn fn, void* source_inst,
                                     const Z2zPropReader* props, unsigned long* code) {
    __try {
        fn(source_inst, props);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = (unsigned long)GetExceptionCode();
        return false;
    }
}

static bool seh_source_tick(Z2zSourceTickFn fn, void* source_inst, const Z2zPropReader* props,
                            double time_sec, float dt_sec, unsigned long* code) {
    __try {
        fn(source_inst, props, time_sec, dt_sec);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = (unsigned long)GetExceptionCode();
        return false;
    }
}

static bool seh_confirm_callback(Z2zConfirmCallback fn, int confirmed, void* user_data,
                                 unsigned long* code) {
    __try {
        fn(confirmed, user_data);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = (unsigned long)GetExceptionCode();
        return false;
    }
}

// ---- 通用小工具 ----
static std::string lower_ascii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    }
    return out;
}

static bool valid_plugin_id(const std::string& id) {
    if (id.empty() || id.size() > 128) return false;
    for (unsigned char c : id) {
        if (std::isalnum(c) || c == '.' || c == '_' || c == '-') continue;
        return false;
    }
    return id != "." && id != "..";
}

static bool valid_local_id(const std::string& id) {
    if (id.empty() || id.size() > 128) return false;
    for (unsigned char c : id) {
        if (std::isalnum(c) || c == '.' || c == '_' || c == '-') continue;
        return false;
    }
    return id != "." && id != "..";
}

static bool ends_with_dll_ci(const std::string& name) {
    if (name.size() < 4) return false;
    const std::string tail = lower_ascii(name.substr(name.size() - 4));
    return tail == ".dll";
}

static bool valid_entry_name(const std::string& entry) {
    if (entry.empty() || entry.size() > 255) return false;
    if (!ends_with_dll_ci(entry)) return false;
    if (entry.find('/') != std::string::npos || entry.find('\\') != std::string::npos ||
        entry.find(':') != std::string::npos) return false;
    if (entry.find("..") != std::string::npos) return false;
    for (unsigned char c : entry) {
        if (c < 0x20) return false;
    }
    return true;
}

static bool read_text_file(const std::wstring& path, std::string& out) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;
    out.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    if (out.size() >= 3 && (unsigned char)out[0] == 0xEF &&
        (unsigned char)out[1] == 0xBB && (unsigned char)out[2] == 0xBF) {
        out.erase(0, 3);
    }
    return true;
}

static bool json_get_string(const json& j, const char* key, std::string& out) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_string()) return false;
    out = it->get<std::string>();
    return true;
}

static bool parse_manifest(PluginManager::PluginRecord& rec) {
    std::string text;
    if (!read_text_file(rec.manifest_path, text)) {
        rec.reason = "manifest.json unreadable";
        return false;
    }
    json j;
    try {
        j = json::parse(text);
    } catch (const std::exception& e) {
        rec.reason = std::string("manifest.json parse error: ") + e.what();
        return false;
    }
    if (!j.is_object()) {
        rec.reason = "manifest.json root is not an object";
        return false;
    }

    std::string id, name, version, author, description, entry;
    if (!json_get_string(j, "id", id) || !json_get_string(j, "name", name) ||
        !json_get_string(j, "version", version) || !json_get_string(j, "author", author) ||
        !json_get_string(j, "description", description) || !json_get_string(j, "entry", entry)) {
        rec.reason = "manifest.json missing or invalid required string field";
        return false;
    }
    if (!valid_plugin_id(id)) {
        rec.reason = "manifest.json id invalid (allowed: A-Z a-z 0-9 . _ -)";
        return false;
    }
    if (name.empty() || version.empty()) {
        rec.reason = "manifest.json id/name/version must not be empty";
        return false;
    }
    if (!valid_entry_name(entry)) {
        rec.reason = "manifest.json entry must be a simple .dll file name without path traversal";
        return false;
    }
    auto api_it = j.find("api_version");
    if (api_it == j.end() || !api_it->is_number_integer()) {
        rec.reason = "manifest.json api_version missing or not an integer";
        return false;
    }
    const int api_version = api_it->get<int>();
    if (api_version != Z2Z_PLUGIN_API_VERSION) {
        rec.reason = "manifest.json api_version not supported";
        return false;
    }
    bool top_menu = false;
    auto top_it = j.find("top_menu");
    if (top_it != j.end()) {
        if (!top_it->is_boolean()) {
            rec.reason = "manifest.json top_menu must be a boolean";
            return false;
        }
        top_menu = top_it->get<bool>();
    }

    rec.id = std::move(id);
    rec.name = std::move(name);
    rec.version = std::move(version);
    rec.author = std::move(author);
    rec.description = std::move(description);
    rec.entry = std::move(entry);
    rec.manifest_api_version = api_version;
    rec.top_menu = top_menu;
    rec.dll_path = rec.dir_path + L"\\" + wide_from_utf8(rec.entry);
    rec.manifest_ok = true;
    return true;
}

struct PropReaderCtx {
    const std::vector<ComponentProp>* props = nullptr;
    const nlohmann::json* params = nullptr;
};

static const ComponentProp* find_prop(const std::vector<ComponentProp>& props, const char* id) {
    if (!id || !id[0]) return nullptr;
    for (const auto& p : props) {
        if (p.id == id) return &p;
    }
    return nullptr;
}

static float clamp_finite_float(float v, float lo, float hi, float def) {
    if (!std::isfinite(v)) return def;
    return v < lo ? lo : (v > hi ? hi : v);
}

// 插件提供的 ImGui 浮点格式串按白名单字符校验，禁止 %n/%s 等非数字格式。
static bool safe_float_format(const char* s) {
    if (!s || s[0] != '%' || !s[1]) return false;
    for (const char* p = s + 1; *p; ++p) {
        if (*p == 'f') return p[1] == 0;
        const unsigned char c = (unsigned char)*p;
        if (!(std::isdigit(c) || c == '.' || c == '+' || c == '-' || c == ' ' || c == '#'))
            return false;
    }
    return false;
}

static bool convert_prop_desc(const Z2zPropDesc& pd, ComponentProp& p) {
    if (pd.struct_size < sizeof(Z2zPropDesc) || pd.api_version != Z2Z_PLUGIN_API_VERSION)
        return false;
    if (!pd.id || !pd.id[0] || pd.type > Z2Z_PROP_ENUM) return false;
    p = {};
    p.id = pd.id;
    p.label = (pd.label && pd.label[0]) ? pd.label : pd.id;
    p.type = pd.type;
    p.min_value = pd.min_value;
    p.max_value = pd.max_value;
    p.default_float = pd.default_float;
    p.min_int = pd.min_int;
    p.max_int = pd.max_int;
    p.default_int = pd.default_int;
    for (int k = 0; k < 4; ++k)
        p.default_color[k] = std::isfinite(pd.default_color[k]) ? pd.default_color[k] : 0.0f;
    p.default_string = pd.default_string ? pd.default_string : "";
    p.fmt = (pd.fmt && safe_float_format(pd.fmt)) ? pd.fmt : "%.3f";
    if (p.type == Z2Z_PROP_FLOAT) {
        if (!std::isfinite(p.min_value) || !std::isfinite(p.max_value) ||
            !(p.max_value > p.min_value)) {
            p.min_value = 0.0f;
            p.max_value = 1.0f;
        }
        p.default_float = clamp_finite_float(p.default_float, p.min_value, p.max_value, 0.0f);
    } else if (p.type == Z2Z_PROP_INT) {
        if (p.max_int < p.min_int) p.max_int = p.min_int;
        if (p.default_int < p.min_int) p.default_int = p.min_int;
        if (p.default_int > p.max_int) p.default_int = p.max_int;
    } else if (p.type == Z2Z_PROP_BOOL) {
        p.default_int = p.default_int ? 1 : 0;
    } else if (p.type == Z2Z_PROP_ENUM) {
        if (!pd.enum_items || pd.enum_count <= 0) return false;
        for (int32_t k = 0; k < pd.enum_count; ++k) {
            if (!pd.enum_items[k] || !pd.enum_items[k][0]) return false;
            p.enum_items.emplace_back(pd.enum_items[k]);
        }
        if (p.default_int < 0) p.default_int = 0;
        if (p.default_int >= (int32_t)p.enum_items.size())
            p.default_int = (int32_t)p.enum_items.size() - 1;
    }
    return true;
}

static void ensure_prop_default(const ComponentProp& p, json& params) {
    if (!params.is_object()) params = json::object();
    auto it = params.find(p.id);
    switch (p.type) {
    case Z2Z_PROP_FLOAT: {
        float v = p.default_float;
        if (it != params.end() && it->is_number()) v = it->get<float>();
        v = clamp_finite_float(v, p.min_value, p.max_value, p.default_float);
        params[p.id] = v;
        break;
    }
    case Z2Z_PROP_INT:
    case Z2Z_PROP_BOOL:
    case Z2Z_PROP_ENUM: {
        int32_t v = p.default_int;
        if (it != params.end() && (it->is_number_integer() || it->is_number_unsigned()))
            v = it->get<int32_t>();
        if (p.type == Z2Z_PROP_BOOL) {
            v = v ? 1 : 0;
        } else if (p.type == Z2Z_PROP_ENUM) {
            const int32_t last = (p.enum_items.empty() ? 0 : (int32_t)p.enum_items.size() - 1);
            if (v < 0) v = 0;
            if (v > last) v = last;
        } else {
            if (v < p.min_int) v = p.min_int;
            if (v > p.max_int) v = p.max_int;
        }
        params[p.id] = v;
        break;
    }
    case Z2Z_PROP_COLOR4: {
        bool valid = it != params.end() && it->is_array() && it->size() >= 4;
        if (valid) {
            for (int i = 0; i < 4; ++i) {
                if (!(*it)[(size_t)i].is_number() || !std::isfinite((*it)[(size_t)i].get<float>())) {
                    valid = false;
                    break;
                }
            }
        }
        json arr = json::array();
        for (int i = 0; i < 4; ++i) {
            float v = p.default_color[i];
            if (valid) v = (*it)[(size_t)i].get<float>();
            if (!std::isfinite(v)) v = p.default_color[i];
            arr.push_back(v);
        }
        params[p.id] = std::move(arr);
        break;
    }
    case Z2Z_PROP_STRING: {
        std::string v = p.default_string;
        if (it != params.end() && it->is_string()) v = it->get<std::string>();
        params[p.id] = std::move(v);
        break;
    }
    default:
        break;
    }
}

static void ensure_component_defaults(const ComponentRecord& comp, LayerEffect& fx) {
    if (!fx.plugin_params.is_object()) fx.plugin_params = json::object();
    for (const auto& p : comp.props) ensure_prop_default(p, fx.plugin_params);
}

static void ensure_source_defaults(const SourceRecord& rec, nlohmann::json& params) {
    if (!params.is_object()) params = json::object();
    for (const auto& p : rec.props) ensure_prop_default(p, params);
}

static int Z2Z_CALL prop_get_float(const Z2zPropReader* reader, const char* id, float* out) {
    if (!reader || !reader->host || !id || !out) return Z2Z_PLUGIN_ERROR;
    const auto* ctx = static_cast<const PropReaderCtx*>(reader->host);
    if (!ctx->props || !ctx->params) return Z2Z_PLUGIN_ERROR;
    const ComponentProp* p = find_prop(*ctx->props, id);
    if (!p || p->type != Z2Z_PROP_FLOAT) return Z2Z_PLUGIN_ERROR;
    float v = p->default_float;
    if (ctx->params->is_object()) {
        auto it = ctx->params->find(id);
        if (it != ctx->params->end() && it->is_number()) v = it->get<float>();
    }
    *out = clamp_finite_float(v, p->min_value, p->max_value, p->default_float);
    return Z2Z_PLUGIN_OK;
}

static int Z2Z_CALL prop_get_int(const Z2zPropReader* reader, const char* id, int32_t* out) {
    if (!reader || !reader->host || !id || !out) return Z2Z_PLUGIN_ERROR;
    const auto* ctx = static_cast<const PropReaderCtx*>(reader->host);
    if (!ctx->props || !ctx->params) return Z2Z_PLUGIN_ERROR;
    const ComponentProp* p = find_prop(*ctx->props, id);
    if (!p || (p->type != Z2Z_PROP_INT && p->type != Z2Z_PROP_BOOL && p->type != Z2Z_PROP_ENUM))
        return Z2Z_PLUGIN_ERROR;
    int32_t v = p->default_int;
    if (ctx->params->is_object()) {
        auto it = ctx->params->find(id);
        if (it != ctx->params->end() &&
            (it->is_number_integer() || it->is_number_unsigned()))
            v = it->get<int32_t>();
    }
    if (p->type == Z2Z_PROP_BOOL) {
        v = v ? 1 : 0;
    } else if (p->type == Z2Z_PROP_ENUM) {
        const int32_t last = p->enum_items.empty() ? 0 : (int32_t)p->enum_items.size() - 1;
        if (v < 0) v = 0;
        if (v > last) v = last;
    } else {
        if (v < p->min_int) v = p->min_int;
        if (v > p->max_int) v = p->max_int;
    }
    *out = v;
    return Z2Z_PLUGIN_OK;
}

static int Z2Z_CALL prop_get_bool(const Z2zPropReader* reader, const char* id, int* out) {
    if (!reader || !reader->host || !id || !out) return Z2Z_PLUGIN_ERROR;
    const auto* ctx = static_cast<const PropReaderCtx*>(reader->host);
    if (!ctx->props || !ctx->params) return Z2Z_PLUGIN_ERROR;
    const ComponentProp* p = find_prop(*ctx->props, id);
    if (!p || p->type != Z2Z_PROP_BOOL) return Z2Z_PLUGIN_ERROR;
    int32_t v = p->default_int;
    if (ctx->params->is_object()) {
        auto it = ctx->params->find(id);
        if (it != ctx->params->end() &&
            (it->is_number_integer() || it->is_number_unsigned()))
            v = it->get<int32_t>();
    }
    *out = v ? 1 : 0;
    return Z2Z_PLUGIN_OK;
}

static int Z2Z_CALL prop_get_color4(const Z2zPropReader* reader, const char* id,
                                    float out_rgba[4]) {
    if (!reader || !reader->host || !id || !out_rgba) return Z2Z_PLUGIN_ERROR;
    const auto* ctx = static_cast<const PropReaderCtx*>(reader->host);
    if (!ctx->props || !ctx->params) return Z2Z_PLUGIN_ERROR;
    const ComponentProp* p = find_prop(*ctx->props, id);
    if (!p || p->type != Z2Z_PROP_COLOR4) return Z2Z_PLUGIN_ERROR;
    for (int i = 0; i < 4; ++i) out_rgba[i] = p->default_color[i];
    if (ctx->params->is_object()) {
        auto it = ctx->params->find(id);
        if (it != ctx->params->end() && it->is_array() && it->size() >= 4) {
            for (int i = 0; i < 4; ++i) {
                const json& v = (*it)[(size_t)i];
                if (v.is_number() && std::isfinite(v.get<float>())) out_rgba[i] = v.get<float>();
            }
        }
    }
    return Z2Z_PLUGIN_OK;
}

static int Z2Z_CALL prop_get_string(const Z2zPropReader* reader, const char* id,
                                    char* out_utf8, size_t cap) {
    if (!reader || !reader->host || !id || !out_utf8 || cap == 0) return Z2Z_PLUGIN_ERROR;
    const auto* ctx = static_cast<const PropReaderCtx*>(reader->host);
    if (!ctx->props || !ctx->params) return Z2Z_PLUGIN_ERROR;
    const ComponentProp* p = find_prop(*ctx->props, id);
    if (!p || p->type != Z2Z_PROP_STRING) return Z2Z_PLUGIN_ERROR;
    std::string v = p->default_string;
    if (ctx->params->is_object()) {
        auto it = ctx->params->find(id);
        if (it != ctx->params->end() && it->is_string()) v = it->get<std::string>();
    }
    std::snprintf(out_utf8, cap, "%s", v.c_str());
    return Z2Z_PLUGIN_OK;
}

static void make_prop_reader(Z2zPropReader& reader, PropReaderCtx& ctx,
                             const std::vector<ComponentProp>& props,
                             const nlohmann::json& params) {
    reader = {};
    reader.struct_size = (uint32_t)sizeof(Z2zPropReader);
    reader.api_version = Z2Z_PLUGIN_API_VERSION;
    reader.get_float = &prop_get_float;
    reader.get_int = &prop_get_int;
    reader.get_bool = &prop_get_bool;
    reader.get_color4 = &prop_get_color4;
    reader.get_string = &prop_get_string;
    ctx.props = &props;
    ctx.params = &params;
    reader.host = &ctx;
}

// 托管 HLSL：纯 C 插件只提供函数体，宿主拼装 cbuffer/PSMain 后编译为像素着色器。
static const char* kPluginShaderHeader = R"(
cbuffer PostCB : register(b0) {
    row_major float4x4 ViewProj;
    row_major float4x4 World;
    float4 C0;
    float4 C1;
    float4 C2;
    float4 C3;
    float4 C4;
}
Texture2D tex0 : register(t0);
SamplerState samp : register(s0);
struct PSIn { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
)";

static const char* kPluginShaderFooter = R"(
float4 PSMain(PSIn i) : SV_TARGET {
    float4 src = tex0.Sample(samp, i.uv);
    return z2z_plugin_ps(i.uv, src, C4.yz, C4.x, C0, C1, C2, C3);
}
)";

static bool compile_component_shader(const std::string& body, std::vector<uint8_t>& bytecode,
                                     std::string& error) {
    const std::string source = std::string(kPluginShaderHeader) + body + kPluginShaderFooter;
    ID3DBlob* blob = nullptr;
    ID3DBlob* err = nullptr;
    const HRESULT hr = D3DCompile(source.data(), source.size(), nullptr, nullptr, nullptr,
                                  "PSMain", "ps_4_0", 0, 0, &blob, &err);
    if (FAILED(hr) || !blob) {
        if (err) {
            error.assign((const char*)err->GetBufferPointer(), err->GetBufferSize());
            err->Release();
        } else {
            error = "D3DCompile failed";
        }
        if (blob) blob->Release();
        return false;
    }
    bytecode.assign((const uint8_t*)blob->GetBufferPointer(),
                    (const uint8_t*)blob->GetBufferPointer() + blob->GetBufferSize());
    blob->Release();
    if (err) err->Release();
    return true;
}

static void sanitize_runtime_transform(Z2zLayerRuntimeTransform& rt,
                                       const Z2zLayerRuntimeTransform& base) {
    const auto fin = [](float v, float def) { return std::isfinite(v) ? v : def; };
    // 输入字段恒由宿主掌握，不接受组件改写。
    rt.struct_size = (uint32_t)sizeof(Z2zLayerRuntimeTransform);
    rt.api_version = Z2Z_PLUGIN_API_VERSION;
    rt.time_sec = base.time_sec;
    rt.dt_sec = base.dt_sec;
    rt.audio_level = base.audio_level;
    rt.is_3d = base.is_3d;
    rt.base_w = base.base_w;
    rt.base_h = base.base_h;

    for (int i = 0; i < 2; ++i) {
        rt.pos_2d[i] = clamp_finite_float(rt.pos_2d[i], -1000000.0f, 1000000.0f, base.pos_2d[i]);
        rt.size_2d[i] = clamp_finite_float(rt.size_2d[i], 0.001f, 1000000.0f, base.size_2d[i]);
    }
    rt.rot_2d_deg = clamp_finite_float(rt.rot_2d_deg, -1000000.0f, 1000000.0f, base.rot_2d_deg);
    for (int i = 0; i < 3; ++i) {
        rt.pos_3d[i] = clamp_finite_float(rt.pos_3d[i], -1000000.0f, 1000000.0f, base.pos_3d[i]);
        rt.rot_3d_deg[i] = clamp_finite_float(rt.rot_3d_deg[i], -1000000.0f, 1000000.0f,
                                              base.rot_3d_deg[i]);
        rt.scale_3d[i] = clamp_finite_float(rt.scale_3d[i], -10000.0f, 10000.0f, base.scale_3d[i]);
    }
    rt.opacity = clamp_finite_float(rt.opacity, 0.0f, 1.0f, base.opacity);
    rt.visible = fin((float)rt.visible, (float)base.visible) != 0.0f ? 1 : 0;
    (void)fin;
}

static void sanitize_shader_params(float params[16]) {
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(params[i])) params[i] = 0.0f;
    }
}

static void sanitize_pcm(float* pcm, int frames) {
    if (!pcm || frames <= 0) return;
    for (int i = 0; i < frames * 2; ++i) {
        if (!std::isfinite(pcm[i])) pcm[i] = 0.0f;
    }
}

} // namespace

PluginManager& plugin_manager_instance() {
    static PluginManager instance;
    return instance;
}

PluginSource::PluginSource(std::string plugin_id, std::string source_id, nlohmann::json params,
                           uint32_t caps, int default_w, int default_h, ID3D11Device* device)
    : plugin_id_(std::move(plugin_id)), source_id_(std::move(source_id)),
      params_(std::move(params)), caps_(caps), device_(device) {
    if (device_) device_->AddRef();
    width = default_w > 0 ? default_w : 640;
    height = default_h > 0 ? default_h : 360;
}

PluginSource::~PluginSource() {
    plugin_manager_instance().release_plugin_source(this);
    release_video_texture();
    if (device_) { device_->Release(); device_ = nullptr; }
}

void PluginSource::release_video_texture() {
    if (srv_) { srv_->Release(); srv_ = nullptr; }
    if (tex_) { tex_->Release(); tex_ = nullptr; }
    tex_w_ = tex_h_ = 0;
}

bool PluginSource::ensure_video_texture(int w, int h) {
    if (!device_ || w <= 0 || h <= 0) return false;
    if (tex_ && srv_ && w == tex_w_ && h == tex_h_) return true;
    release_video_texture();
    D3D11_TEXTURE2D_DESC td{};
    td.Width = (UINT)w;
    td.Height = (UINT)h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DYNAMIC;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &tex_)) || !tex_) {
        release_video_texture();
        return false;
    }
    if (FAILED(device_->CreateShaderResourceView(tex_, nullptr, &srv_)) || !srv_) {
        release_video_texture();
        return false;
    }
    tex_w_ = w;
    tex_h_ = h;
    return true;
}

HRESULT PluginSource::begin_read(ID3D11ShaderResourceView*& srv) {
    srv = nullptr;
    PluginSourceRuntime* rt = runtime_;
    if (!rt) return E_FAIL;

    int w = 0, h = 0;
    {
        std::lock_guard<std::mutex> lk(rt->frame_mutex);
        if (rt->pending_dirty) {
            std::swap(rt->pending, rt->upload);
            rt->upload_w = rt->pending_w;
            rt->upload_h = rt->pending_h;
            rt->has_upload = true;
            rt->pending_dirty = false;
            rt->upload_serial = rt->frame_serial;
        }
        if (!rt->has_upload || rt->upload_w <= 0 || rt->upload_h <= 0) return E_FAIL;
        if (rt->upload_serial == uploaded_serial_ && tex_ && srv_) {
            srv = srv_;
            return S_OK;
        }
        w = rt->upload_w;
        h = rt->upload_h;
        const size_t bytes = (size_t)w * (size_t)h * 4;
        if (rt->upload.size() < bytes) return E_FAIL;
        if (staging_w_ != w || staging_h_ != h) {
            staging_.resize(bytes);
            staging_w_ = w;
            staging_h_ = h;
        }
        std::memcpy(staging_.data(), rt->upload.data(), bytes);
        uploaded_serial_ = rt->upload_serial;
    }

    if (!ensure_video_texture(w, h)) return E_FAIL;
    D3D11_MAPPED_SUBRESOURCE map{};
    ID3D11DeviceContext* ctx = nullptr;
    device_->GetImmediateContext(&ctx);
    if (!ctx) return E_FAIL;
    HRESULT hr = ctx->Map(tex_, 0, D3D11_MAP_WRITE_DISCARD, 0, &map);
    if (FAILED(hr)) { ctx->Release(); return E_FAIL; }
    for (int y = 0; y < h; ++y) {
        std::memcpy((uint8_t*)map.pData + (size_t)y * map.RowPitch,
                    staging_.data() + (size_t)y * (size_t)w * 4, (size_t)w * 4);
    }
    ctx->Unmap(tex_, 0);
    ctx->Release();
    width = w;
    height = h;
    srv = srv_;
    if (!frame_logged_) {
        frame_logged_ = true;
        diag_log("plugin", "custom source video uploaded to D3D11: %s/%s %dx%d",
                 plugin_id_.c_str(), source_id_.c_str(), w, h);
    }
    return S_OK;
}

void PluginSource::read_audio(float* dst, size_t frames) {
    if (!dst || frames == 0) return;
    for (size_t i = 0; i < frames * 2; ++i) dst[i] = 0.0f;
    PluginSourceRuntime* rt = runtime_;
    if (!rt) return;
    std::lock_guard<std::mutex> lk(rt->audio_mutex);
    const size_t cap = rt->audio_ring.size();
    if (cap == 0) return;
    const size_t want = frames * 2;
    const size_t take = want < rt->audio_count ? want : rt->audio_count;
    for (size_t i = 0; i < take; ++i) {
        dst[i] = rt->audio_ring[(rt->audio_read + i) % cap];
    }
    rt->audio_read = (rt->audio_read + take) % cap;
    rt->audio_count -= take;
}

std::wstring plugins_directory() {
    return exe_dir() + L"\\plugins";
}

bool ensure_plugins_directory() {
    std::error_code ec;
    const std::filesystem::path p(plugins_directory());
    std::filesystem::create_directories(p, ec);
    if (ec) return false;
    return std::filesystem::is_directory(p, ec);
}

void PluginManager::init_host_api() {
    host_api_ = {};
    host_api_.struct_size = (uint32_t)sizeof(Z2zHostApi);
    host_api_.api_version = Z2Z_PLUGIN_API_VERSION;
    host_api_.log_message = &PluginManager::host_log_message;
    host_api_.get_runtime_state = &PluginManager::host_get_runtime_state;
    host_api_.register_hotkey_action = &PluginManager::host_register_hotkey_action;
    host_api_.set_stream_session_target = &PluginManager::host_set_stream_session_target;
    host_api_.request_stream_control = &PluginManager::host_request_stream_control;
    host_api_.get_main_hwnd = &PluginManager::host_get_main_hwnd;
    host_api_.get_plugin_dir = &PluginManager::host_get_plugin_dir;
    host_api_.log = &PluginManager::host_log;
    host_api_.start_stream = &PluginManager::host_start_stream;
    host_api_.stop_stream = &PluginManager::host_stop_stream;
    host_api_.start_recording = &PluginManager::host_start_recording;
    host_api_.stop_recording = &PluginManager::host_stop_recording;
    host_api_.switch_scene = &PluginManager::host_switch_scene;
    host_api_.register_event_listener = &PluginManager::host_register_event_listener;
    host_api_.register_menu_item = &PluginManager::host_register_menu_item;
    host_api_.register_panel = &PluginManager::host_register_panel;
    host_api_.open_panel = &PluginManager::host_open_panel;
    host_api_.close_panel = &PluginManager::host_close_panel;
    host_api_.register_component = &PluginManager::host_register_component;
    host_api_.register_source = &PluginManager::host_register_source;
    host_api_.source_submit_video = &PluginManager::host_source_submit_video;
    host_api_.source_submit_audio = &PluginManager::host_source_submit_audio;
    host_api_.update_menu_item = &PluginManager::host_update_menu_item;
    host_api_.open_url = &PluginManager::host_open_url;
    host_api_.set_clipboard_text = &PluginManager::host_set_clipboard_text;
    host_api_.show_confirm_dialog = &PluginManager::host_show_confirm_dialog;
}

bool PluginManager::initialize(HWND hwnd, AppSettings* settings, bool safe_mode) {
    if (initialized_) return true;

    hwnd_ = hwnd;
    settings_ = settings;
    safe_mode_ = safe_mode;
    closing_broadcast_ = false;
    current_plugin_ = -1;
    stream_request_ = 0;
    recording_request_ = 0;
    scene_switch_requests_.clear();
    menus_.clear();
    panels_.clear();
    events_.clear();
    hotkeys_.clear();
    plugins_.clear();
    components_.clear();
    sources_.clear();
    source_runtimes_.clear();
    {
        std::lock_guard<std::mutex> lk(source_token_mutex_);
        source_tokens_.clear();
    }
    next_source_token_ = 1;
    component_instances_.clear();
    audio_levels_.clear();
    component_clock_started_ = false;
    component_time_sec_ = 0.0;
    component_dt_sec_ = 0.0f;
    next_component_add_type_ = kPluginComponentEffectTypeBase;
    next_hotkey_action_ = kPluginHotkeyActionBase;
    session_rtmp_url_.clear();
    session_rtmp_key_.clear();
    has_session_target_ = false;

    runtime_ = {};
    runtime_.struct_size = (uint32_t)sizeof(Z2zRuntimeState);
    runtime_.api_version = Z2Z_PLUGIN_API_VERSION;
    runtime_.app_version = kAppVersion;
    if (settings_) {
        runtime_.canvas_width = (uint32_t)settings_->canvas_width;
        runtime_.canvas_height = (uint32_t)settings_->canvas_height;
        runtime_.canvas_fps = (uint32_t)settings_->fps;
        runtime_.multi_track_audio = settings_->record_multitrack_audio ? 1u : 0u;
    }
    have_runtime_ = false;

    init_host_api();
    initialized_ = true;
    scan_and_load();

    size_t loaded = 0;
    for (const auto& p : plugins_) {
        if (p.state == PluginState::Loaded) ++loaded;
    }
    if (safe_mode_) {
        diag_log("plugin", "safe mode active: skipped loading all plugins (scanned %zu manifest(s))",
                 plugins_.size());
    } else {
        diag_log("plugin", "plugin manager ready: scanned=%zu loaded=%zu", plugins_.size(), loaded);
    }
    return true;
}

void PluginManager::scan_and_load() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path root(plugins_directory());
    if (!fs::exists(root, ec) || !fs::is_directory(root, ec)) {
        // plugins\ 不存在时静默跳过（设置页可创建目录）。
        return;
    }

    std::vector<fs::path> dirs;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entry_ec;
        if (!it->is_directory(entry_ec)) continue;
        dirs.push_back(it->path());
    }
    std::sort(dirs.begin(), dirs.end(), [](const fs::path& a, const fs::path& b) {
        return lower_ascii(utf8_from_wide(a.filename().wstring())) <
               lower_ascii(utf8_from_wide(b.filename().wstring()));
    });

    for (const fs::path& dir : dirs) {
        const fs::path manifest = dir / L"manifest.json";
        std::error_code exists_ec;
        if (!fs::exists(manifest, exists_ec)) continue;   // 无 manifest 的目录自动跳过

        PluginManager::PluginRecord rec;
        rec.dir_name = utf8_from_wide(dir.filename().wstring());
        rec.dir_path = dir.wstring();
        rec.manifest_path = manifest.wstring();
        rec.id = rec.dir_name;
        rec.name = rec.dir_name;
        rec.state = PluginState::Failed;

        const bool parsed = parse_manifest(rec);
        if (!parsed) {
            if (rec.reason.empty()) rec.reason = "manifest.json parse error";
        }
        plugins_.push_back(std::move(rec));
    }

    // 重复 id：按扫描顺序保留第一个，其余记录失败。
    std::unordered_set<std::string> seen;
    for (auto& p : plugins_) {
        if (!p.manifest_ok) continue;
        if (!seen.insert(p.id).second) {
            p.manifest_ok = false;
            p.state = PluginState::Failed;
            p.reason = "duplicate plugin id";
        }
    }

    for (size_t i = 0; i < plugins_.size(); ++i) {
        PluginManager::PluginRecord& rec = plugins_[i];
        if (!rec.manifest_ok) {
            diag_log("plugin", "manifest failed: %s (%s)", rec.dir_name.c_str(), rec.reason.c_str());
            continue;
        }
        if (is_disabled_by_settings(rec.id)) {
            rec.state = PluginState::Disabled;
            continue;
        }
        if (safe_mode_) {
            rec.state = PluginState::SafeMode;
            continue;
        }
        load_plugin(i);
    }
}

bool PluginManager::is_disabled_by_settings(const std::string& id) const {
    if (!settings_) return false;
    return std::find(settings_->disabled_plugins.begin(), settings_->disabled_plugins.end(), id) !=
           settings_->disabled_plugins.end();
}

const char* PluginManager::current_plugin_id() const {
    if (current_plugin_ >= 0 && (size_t)current_plugin_ < plugins_.size()) {
        return plugins_[(size_t)current_plugin_].id.c_str();
    }
    return "host";
}

int PluginManager::find_plugin_by_id(const char* plugin_id) const {
    if (!plugin_id || !plugin_id[0]) return -1;
    for (size_t i = 0; i < plugins_.size(); ++i) {
        if (plugins_[i].id == plugin_id) return (int)i;
    }
    return -1;
}

int PluginManager::find_panel_local(size_t plugin_index, const char* panel_id) const {
    if (!panel_id || !panel_id[0]) return -1;
    for (size_t i = 0; i < panels_.size(); ++i) {
        if (panels_[i].plugin_index == plugin_index && panels_[i].id == panel_id) return (int)i;
    }
    return -1;
}

void PluginManager::load_plugin(size_t plugin_index) {
    if (plugin_index >= plugins_.size()) return;
    PluginRecord& rec = plugins_[plugin_index];
    rec.state = PluginState::Failed;
    rec.reason.clear();

    if (GetFileAttributesW(rec.dll_path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        rec.reason = "entry DLL not found: " + rec.entry;
        diag_log("plugin", "load failed: %s (%s)", rec.id.c_str(), rec.reason.c_str());
        return;
    }

    unsigned long code = 0;
    HMODULE module = nullptr;
    if (!seh_load_library(rec.dll_path.c_str(), &module, &code)) {
        mark_fault(plugin_index, "LoadLibraryExW", code);
        return;
    }
    if (!module) {
        const DWORD err = GetLastError();
        char buf[128] = {};
        std::snprintf(buf, sizeof(buf), "LoadLibraryExW failed (Win32 error %lu)", (unsigned long)err);
        rec.reason = buf;
        diag_log("plugin", "load failed: %s (%s)", rec.id.c_str(), rec.reason.c_str());
        return;
    }
    rec.module = module;

    rec.query_fn = reinterpret_cast<PluginQueryFn>(GetProcAddress(module, "z2z_plugin_query"));
    rec.init_fn = reinterpret_cast<PluginInitFn>(GetProcAddress(module, "z2z_plugin_init"));
    rec.shutdown_fn = reinterpret_cast<PluginShutdownFn>(GetProcAddress(module, "z2z_plugin_shutdown"));
    if (!rec.query_fn || !rec.init_fn || !rec.shutdown_fn) {
        rec.reason = "missing z2z_plugin_query/init/shutdown export";
        diag_log("plugin", "load failed: %s (%s)", rec.id.c_str(), rec.reason.c_str());
        unsigned long free_code = 0;
        if (!seh_free_library(module, &free_code)) {
            diag_log("plugin", "FreeLibrary fault: %s (exception 0x%08lX)",
                     rec.id.c_str(), free_code);
        }
        rec.module = nullptr;
        rec.query_fn = nullptr;
        rec.init_fn = nullptr;
        rec.shutdown_fn = nullptr;
        return;
    }

    const Z2zPluginInfo* info_ptr = nullptr;
    if (!seh_query(rec.query_fn, &info_ptr, &code)) {
        mark_fault(plugin_index, "z2z_plugin_query", code);
        return;
    }
    if (!info_ptr) {
        rec.reason = "z2z_plugin_query returned null";
        diag_log("plugin", "load failed: %s (%s)", rec.id.c_str(), rec.reason.c_str());
        unsigned long free_code = 0;
        if (!seh_free_library(module, &free_code)) {
            diag_log("plugin", "FreeLibrary fault: %s (exception 0x%08lX)",
                     rec.id.c_str(), free_code);
        }
        rec.module = nullptr;
        rec.query_fn = nullptr;
        rec.init_fn = nullptr;
        rec.shutdown_fn = nullptr;
        return;
    }

    Z2zPluginInfo info = {};
    if (!seh_copy_plugin_info(info_ptr, &info, &code)) {
        mark_fault(plugin_index, "z2z_plugin_query(info copy)", code);
        return;
    }
    if (info.struct_size < sizeof(Z2zPluginInfo) || info.api_version != Z2Z_PLUGIN_API_VERSION) {
        rec.reason = "Z2zPluginInfo size/api_version mismatch";
        diag_log("plugin", "load failed: %s (%s)", rec.id.c_str(), rec.reason.c_str());
        unsigned long free_code = 0;
        if (!seh_free_library(module, &free_code)) {
            diag_log("plugin", "FreeLibrary fault: %s (exception 0x%08lX)",
                     rec.id.c_str(), free_code);
        }
        rec.module = nullptr;
        rec.query_fn = nullptr;
        rec.init_fn = nullptr;
        rec.shutdown_fn = nullptr;
        return;
    }

    char id_buf[192] = {};
    char name_buf[256] = {};
    char ver_buf[64] = {};
    char author_buf[192] = {};
    char desc_buf[1024] = {};
    const char* string_fields[] = { info.id, info.name, info.version, info.author, info.description };
    char* string_dsts[] = { id_buf, name_buf, ver_buf, author_buf, desc_buf };
    const size_t string_caps[] = { sizeof(id_buf), sizeof(name_buf), sizeof(ver_buf),
                                   sizeof(author_buf), sizeof(desc_buf) };
    for (int k = 0; k < 5; ++k) {
        const int cr = seh_copy_string(string_fields[k], string_dsts[k], string_caps[k], &code);
        if (cr < 0) {
            mark_fault(plugin_index, "z2z_plugin_query(string)", code);
            return;
        }
        if (cr == 0) {
            rec.reason = "Z2zPluginInfo string too long";
            diag_log("plugin", "load failed: %s (%s)", rec.id.c_str(), rec.reason.c_str());
            unsigned long free_code = 0;
            if (!seh_free_library(module, &free_code)) {
                diag_log("plugin", "FreeLibrary fault: %s (exception 0x%08lX)",
                         rec.id.c_str(), free_code);
            }
            rec.module = nullptr;
            rec.query_fn = nullptr;
            rec.init_fn = nullptr;
            rec.shutdown_fn = nullptr;
            return;
        }
    }
    if (!id_buf[0] || !name_buf[0] || !ver_buf[0]) {
        rec.reason = "Z2zPluginInfo id/name/version empty";
        diag_log("plugin", "load failed: %s (%s)", rec.id.c_str(), rec.reason.c_str());
        unsigned long free_code = 0;
        if (!seh_free_library(module, &free_code)) {
            diag_log("plugin", "FreeLibrary fault: %s (exception 0x%08lX)",
                     rec.id.c_str(), free_code);
        }
        rec.module = nullptr;
        rec.query_fn = nullptr;
        rec.init_fn = nullptr;
        rec.shutdown_fn = nullptr;
        return;
    }
    if (rec.id != id_buf) {
        rec.reason = "manifest id and z2z_plugin_query id mismatch";
        diag_log("plugin", "load failed: %s (%s)", rec.id.c_str(), rec.reason.c_str());
        unsigned long free_code = 0;
        if (!seh_free_library(module, &free_code)) {
            diag_log("plugin", "FreeLibrary fault: %s (exception 0x%08lX)",
                     rec.id.c_str(), free_code);
        }
        rec.module = nullptr;
        rec.query_fn = nullptr;
        rec.init_fn = nullptr;
        rec.shutdown_fn = nullptr;
        return;
    }

    const int prev_current = current_plugin_;
    current_plugin_ = (int)plugin_index;
    int init_rc = Z2Z_PLUGIN_ERROR;
    const bool init_ok = seh_init_plugin(rec.init_fn, &host_api_, &init_rc, &code);
    if (!init_ok) {
        current_plugin_ = prev_current;
        mark_fault(plugin_index, "z2z_plugin_init", code);
        rollback_runtime_registrations(plugin_index);
        return;
    }
    if (init_rc != Z2Z_PLUGIN_OK) {
        // 初始化返回失败：给插件一次清理机会，再卸载 DLL。
        if (rec.shutdown_fn) {
            unsigned long shutdown_code = 0;
            if (!seh_shutdown_plugin(rec.shutdown_fn, &shutdown_code)) {
                diag_log("plugin", "shutdown fault during init rollback: %s (exception 0x%08lX)",
                         rec.id.c_str(), shutdown_code);
            }
        }
        current_plugin_ = prev_current;
        char buf[128] = {};
        std::snprintf(buf, sizeof(buf), "z2z_plugin_init returned %d", init_rc);
        rec.reason = buf;
        diag_log("plugin", "load failed: %s (%s)", rec.id.c_str(), rec.reason.c_str());
        rollback_runtime_registrations(plugin_index);
        unsigned long free_code = 0;
        if (!seh_free_library(module, &free_code)) {
            diag_log("plugin", "FreeLibrary fault: %s (exception 0x%08lX)",
                     rec.id.c_str(), free_code);
        }
        rec.module = nullptr;
        rec.query_fn = nullptr;
        rec.init_fn = nullptr;
        rec.shutdown_fn = nullptr;
        return;
    }
    current_plugin_ = prev_current;

    rec.initialized = true;
    rec.state = PluginState::Loaded;
    rec.reason.clear();
    diag_log("plugin", "loaded %s v%s by %s [%s]", rec.id.c_str(), rec.version.c_str(),
             rec.author.c_str(), rec.dir_name.c_str());
    commit_hotkeys(plugin_index);
}

void PluginManager::purge_hotkey_registrations(size_t plugin_index) {
    hotkeys_.erase(std::remove_if(hotkeys_.begin(), hotkeys_.end(),
                                  [plugin_index](const HotkeyActionRecord& r) {
                                      return r.plugin_index == plugin_index && !r.committed;
                                  }),
                   hotkeys_.end());
}

void PluginManager::rollback_runtime_registrations(size_t plugin_index) {
    menus_.erase(std::remove_if(menus_.begin(), menus_.end(),
                                [plugin_index](const MenuRecord& r) {
                                    return r.plugin_index == plugin_index;
                                }),
                 menus_.end());
    panels_.erase(std::remove_if(panels_.begin(), panels_.end(),
                                 [plugin_index](const PanelRecord& r) {
                                     return r.plugin_index == plugin_index;
                                 }),
                  panels_.end());
    events_.erase(std::remove_if(events_.begin(), events_.end(),
                                 [plugin_index](const EventRecord& r) {
                                     return r.plugin_index == plugin_index;
                                 }),
                  events_.end());
    destroy_component_instances_for_plugin(plugin_index);
    components_.erase(std::remove_if(components_.begin(), components_.end(),
                                     [plugin_index](const ComponentRecord& r) {
                                         return r.plugin_index == plugin_index;
                                     }),
                      components_.end());
    destroy_source_runtimes_for_plugin(plugin_index);
    sources_.erase(std::remove_if(sources_.begin(), sources_.end(),
                                  [plugin_index](const SourceRecord& r) {
                                      return r.plugin_index == plugin_index;
                                  }),
                   sources_.end());
    purge_hotkey_registrations(plugin_index);
}

void PluginManager::commit_hotkeys(size_t plugin_index) {
    bool any = false;
    for (auto& h : hotkeys_) {
        if (h.plugin_index != plugin_index || h.committed) continue;
        g_hotkeys.register_hotkey(h.action_id.c_str(), "hotkey.cat_plugins",
                                  h.display_name.c_str(), 0, 0, h.action_code);
        h.committed = true;
        any = true;
    }
    if (any && settings_) {
        g_hotkeys.apply(*settings_);
    }
}

void PluginManager::mark_fault(size_t plugin_index, const char* phase, unsigned long exception_code) {
    if (plugin_index >= plugins_.size()) return;
    PluginRecord& rec = plugins_[plugin_index];
    if (rec.state == PluginState::Faulted) return;
    rec.state = PluginState::Faulted;
    char buf[192] = {};
    std::snprintf(buf, sizeof(buf), "hardware exception 0x%08lX in %s", exception_code, phase);
    rec.reason = buf;
    diag_log("plugin", "FAULT %s: %s (callbacks disabled)", rec.id.c_str(), rec.reason.c_str());
}

void PluginManager::update_runtime_state(const Z2zRuntimeState& state) {
    Z2zRuntimeState next = state;
    next.struct_size = (uint32_t)sizeof(Z2zRuntimeState);
    next.api_version = Z2Z_PLUGIN_API_VERSION;
    if (!next.app_version) next.app_version = kAppVersion;

    const bool scene_changed = have_runtime_ &&
        (runtime_.active_scene_id != next.active_scene_id ||
         std::strncmp(runtime_.active_scene, next.active_scene, sizeof(runtime_.active_scene)) != 0);
    const bool recording_changed = have_runtime_ && runtime_.recording != next.recording;
    const bool streaming_changed = have_runtime_ && runtime_.streaming != next.streaming;

    runtime_ = next;
    have_runtime_ = true;

    if (scene_changed) dispatch_event(Z2Z_EVENT_SCENE_CHANGED);
    if (recording_changed) dispatch_event(Z2Z_EVENT_RECORDING_CHANGED);
    if (streaming_changed) dispatch_event(Z2Z_EVENT_STREAMING_CHANGED);
}

void PluginManager::dispatch_event(uint32_t event_type) {
    const size_t count = events_.size();
    for (size_t i = 0; i < count && i < events_.size(); ++i) {
        const EventRecord ev = events_[i];
        if ((ev.event_mask & event_type) == 0) continue;
        if (!plugin_loaded(ev.plugin_index)) continue;

        const int prev_current = current_plugin_;
        current_plugin_ = (int)ev.plugin_index;
        unsigned long code = 0;
        const bool ok = seh_event_callback(ev.callback, ev.user_data, event_type, &code);
        current_plugin_ = prev_current;
        if (!ok) {
            const char* phase = event_type == Z2Z_EVENT_SCENE_CHANGED ? "SCENE_CHANGED event callback" :
                                event_type == Z2Z_EVENT_RECORDING_CHANGED ? "RECORDING_CHANGED event callback" :
                                event_type == Z2Z_EVENT_STREAMING_CHANGED ? "STREAMING_CHANGED event callback" :
                                "APP_CLOSING event callback";
            mark_fault(ev.plugin_index, phase, code);
        }
    }
}

void PluginManager::broadcast_app_closing() {
    if (closing_broadcast_) return;
    closing_broadcast_ = true;
    dispatch_event(Z2Z_EVENT_APP_CLOSING);
}

void PluginManager::shutdown() {
    if (!initialized_) return;
    if (!closing_broadcast_) broadcast_app_closing();

    // 先销毁组件实例与自定义源实例（插件模块仍在内存中），再按逆序 shutdown DLL。
    release_all_component_instances();
    release_all_source_runtimes();

    for (size_t n = plugins_.size(); n > 0; --n) {
        PluginRecord& rec = plugins_[n - 1];
        if (!rec.module) continue;

        if (rec.shutdown_fn) {
            const int prev_current = current_plugin_;
            current_plugin_ = (int)(n - 1);
            unsigned long code = 0;
            if (!seh_shutdown_plugin(rec.shutdown_fn, &code)) {
                diag_log("plugin", "shutdown fault: %s (exception 0x%08lX); continuing unload",
                         rec.id.c_str(), code);
            }
            current_plugin_ = prev_current;
        }

        unsigned long free_code = 0;
        if (!seh_free_library(rec.module, &free_code)) {
            diag_log("plugin", "FreeLibrary fault: %s (exception 0x%08lX); continuing",
                     rec.id.c_str(), free_code);
        } else {
            rec.module = nullptr;
        }
        rec.shutdown_fn = nullptr;
        rec.query_fn = nullptr;
        rec.init_fn = nullptr;
    }

    menus_.clear();
    panels_.clear();
    events_.clear();
    hotkeys_.clear();
    components_.clear();
    sources_.clear();
    source_runtimes_.clear();
    {
        std::lock_guard<std::mutex> lk(source_token_mutex_);
        source_tokens_.clear();
    }
    component_instances_.clear();
    audio_levels_.clear();
    current_plugin_ = -1;
    initialized_ = false;
    diag_log("plugin", "plugin manager shutdown complete");
}

void PluginManager::set_panel_visible(size_t panel_index, bool visible) {
    if (panel_index >= panels_.size()) return;
    panels_[panel_index].visible = visible;
}

bool PluginManager::plugin_loaded(size_t plugin_index) const {
    return plugin_index < plugins_.size() && plugins_[plugin_index].state == PluginState::Loaded;
}

bool PluginManager::plugin_faulted(size_t plugin_index) const {
    return plugin_index < plugins_.size() && plugins_[plugin_index].state == PluginState::Faulted;
}

bool PluginManager::plugin_top_menu(size_t plugin_index) const {
    return plugin_index < plugins_.size() && plugins_[plugin_index].top_menu;
}

const PluginManager::PluginRecord& PluginManager::plugin(size_t plugin_index) const {
    return plugins_[plugin_index];
}

bool PluginManager::invoke_menu(size_t menu_index) {
    if (menu_index >= menus_.size()) return false;
    const MenuRecord menu = menus_[menu_index];
    if (!plugin_loaded(menu.plugin_index)) return false;
    if (menu.separator || !menu.callback || !menu.enabled) return false;

    const int prev_current = current_plugin_;
    current_plugin_ = (int)menu.plugin_index;
    unsigned long code = 0;
    const bool ok = seh_menu_callback(menu.callback, menu.user_data, menu.id.c_str(), &code);
    current_plugin_ = prev_current;
    if (!ok) {
        mark_fault(menu.plugin_index, "menu callback", code);
        return false;
    }
    return true;
}

bool PluginManager::invoke_panel_render(size_t panel_index, Z2zUiCtx* ui) {
    if (panel_index >= panels_.size() || !ui) return false;
    const PanelRecord panel = panels_[panel_index];
    if (!plugin_loaded(panel.plugin_index) || !panel.on_render_ui) return false;

    const int prev_current = current_plugin_;
    current_plugin_ = (int)panel.plugin_index;
    unsigned long code = 0;
    const bool ok = seh_panel_callback(panel.on_render_ui, ui, panel.user_data, &code);
    current_plugin_ = prev_current;
    if (!ok) {
        mark_fault(panel.plugin_index, "panel UI callback", code);
        return false;
    }
    return true;
}

bool PluginManager::dispatch_hotkey_action(int action_code) {
    for (const auto& h : hotkeys_) {
        if (!h.committed || h.action_code != action_code) continue;
        if (!plugin_loaded(h.plugin_index) || !h.callback) return false;
        const int prev_current = current_plugin_;
        current_plugin_ = (int)h.plugin_index;
        unsigned long code = 0;
        const bool ok = seh_menu_callback(h.callback, h.user_data, h.action_id.c_str(), &code);
        current_plugin_ = prev_current;
        if (!ok) mark_fault(h.plugin_index, "hotkey action callback", code);
        return ok;
    }
    return false;
}

std::vector<PluginView> PluginManager::views() const {
    std::vector<PluginView> out;
    out.reserve(plugins_.size());
    for (const auto& p : plugins_) {
        PluginView v;
        v.id = p.id;
        v.name = p.name;
        v.version = p.version;
        v.author = p.author;
        v.description = p.description;
        v.reason = p.reason;
        v.state = p.state;
        v.top_menu = p.top_menu;
        out.push_back(std::move(v));
    }
    return out;
}

PluginPendingActions PluginManager::take_pending_actions() {
    PluginPendingActions out;
    out.stream = stream_request_;
    out.recording = recording_request_;
    out.switch_scenes = std::move(scene_switch_requests_);
    stream_request_ = 0;
    recording_request_ = 0;
    scene_switch_requests_.clear();
    return out;
}

void PluginManager::apply_session_stream_target(AppSettings& settings) const {
    if (!has_session_target_) return;
    settings.rtmp_url = session_rtmp_url_;
    settings.rtmp_key = session_rtmp_key_;
}

// ---- 宿主 API 实现 ----
void Z2Z_CALL PluginManager::host_log_message(int level, const char* tag, const char* utf8_msg) {
    host_log(level, tag, utf8_msg);
}

int Z2Z_CALL PluginManager::host_log(int level, const char* tag, const char* utf8_msg) {
    const char* lvl = "INFO";
    switch (level) {
    case Z2Z_LOG_DEBUG: lvl = "DEBUG"; break;
    case Z2Z_LOG_WARN: lvl = "WARN"; break;
    case Z2Z_LOG_ERROR: lvl = "ERROR"; break;
    default: break;
    }
    PluginManager& self = plugin_manager_instance();
    const char* pid = self.current_plugin_id();
    // 插件日志在进入全局诊断脱敏前，先用本次会话密钥与配置密钥各脱敏一次；
    // 即使其他路径改写了全局 redact secret，也不会把任一 rtmp_key 写进日志。
    std::string safe_tag = tag ? tag : "-";
    std::string safe_msg = utf8_msg ? utf8_msg : "";
    if (!self.session_rtmp_key_.empty()) {
        safe_tag = diag_sanitize(safe_tag, self.session_rtmp_key_);
        safe_msg = diag_sanitize(safe_msg, self.session_rtmp_key_);
    }
    if (self.settings_ && !self.settings_->rtmp_key.empty()) {
        safe_tag = diag_sanitize(safe_tag, self.settings_->rtmp_key);
        safe_msg = diag_sanitize(safe_msg, self.settings_->rtmp_key);
    }
    diag_log("plugin", "[%s][%s] %s: %s", pid, lvl, safe_tag.c_str(), safe_msg.c_str());
    return Z2Z_PLUGIN_OK;
}

int Z2Z_CALL PluginManager::host_get_runtime_state(Z2zRuntimeState* out_state) {
    PluginManager& self = plugin_manager_instance();
    if (!out_state) return Z2Z_PLUGIN_ERROR;
    if (out_state->struct_size < 8 || out_state->api_version != Z2Z_PLUGIN_API_VERSION)
        return Z2Z_PLUGIN_ERROR;

    const uint32_t size = out_state->struct_size;
    unsigned char* bytes = reinterpret_cast<unsigned char*>(out_state);
#define Z2Z_COPY_FIELD(field) \
    do { \
        const size_t off = offsetof(Z2zRuntimeState, field); \
        if ((size_t)size >= off + sizeof(out_state->field)) \
            std::memcpy(bytes + off, &self.runtime_.field, sizeof(out_state->field)); \
    } while (0)
    Z2Z_COPY_FIELD(app_version);
    Z2Z_COPY_FIELD(canvas_width);
    Z2Z_COPY_FIELD(canvas_height);
    Z2Z_COPY_FIELD(canvas_fps);
    Z2Z_COPY_FIELD(scene_count);
    Z2Z_COPY_FIELD(recording);
    Z2Z_COPY_FIELD(streaming);
    Z2Z_COPY_FIELD(virtual_camera);
    Z2Z_COPY_FIELD(multi_track_audio);
    Z2Z_COPY_FIELD(active_scene_id);
    Z2Z_COPY_FIELD(active_scene);
#undef Z2Z_COPY_FIELD
    return Z2Z_PLUGIN_OK;
}

int Z2Z_CALL PluginManager::host_register_hotkey_action(const char* action_id, const char* display_name,
                                                        Z2zActionCallback cb, void* user_data) {
    PluginManager& self = plugin_manager_instance();
    if (self.current_plugin_ < 0 || (size_t)self.current_plugin_ >= self.plugins_.size())
        return Z2Z_PLUGIN_ERROR;
    if (!action_id || !action_id[0] || !display_name || !display_name[0] || !cb)
        return Z2Z_PLUGIN_ERROR;
    const size_t pi = (size_t)self.current_plugin_;
    PluginRecord& rec = self.plugins_[pi];
    const std::string prefix = "plugin." + rec.id + ".";
    if (std::strncmp(action_id, prefix.c_str(), prefix.size()) != 0 || action_id[prefix.size()] == 0)
        return Z2Z_PLUGIN_ERROR;
    for (const auto& h : self.hotkeys_) {
        if (h.action_id == action_id) return Z2Z_PLUGIN_ERROR;
    }
    HotkeyActionRecord h;
    h.plugin_index = pi;
    h.action_id = action_id;
    h.display_name = display_name;
    h.action_code = self.next_hotkey_action_++;
    h.callback = cb;
    h.user_data = user_data;
    h.committed = false;
    self.hotkeys_.push_back(std::move(h));
    if (rec.initialized) self.commit_hotkeys(pi);
    return Z2Z_PLUGIN_OK;
}

int Z2Z_CALL PluginManager::host_set_stream_session_target(const char* rtmp_url, const char* rtmp_key) {
    PluginManager& self = plugin_manager_instance();
    if (self.current_plugin_ < 0) return Z2Z_PLUGIN_ERROR;
    const std::string url = rtmp_url ? rtmp_url : "";
    const std::string key = rtmp_key ? rtmp_key : "";
    self.session_rtmp_url_ = url;
    self.session_rtmp_key_ = key;
    self.has_session_target_ = !url.empty() || !key.empty();
    if (self.has_session_target_) {
        // 只写接口：立即把本次会话密钥纳入全局日志脱敏，绝不提供任何读取接口。
        diag_set_redact_secret(key.empty() && self.settings_ ? self.settings_->rtmp_key : key);
    } else if (self.settings_) {
        diag_set_redact_secret(self.settings_->rtmp_key);
    }
    return Z2Z_PLUGIN_OK;
}

int Z2Z_CALL PluginManager::host_request_stream_control(int start) {
    PluginManager& self = plugin_manager_instance();
    if (self.current_plugin_ < 0) return Z2Z_PLUGIN_ERROR;
    self.stream_request_ = start ? 1 : -1;
    return Z2Z_PLUGIN_OK;
}

int Z2Z_CALL PluginManager::host_start_stream() {
    PluginManager& self = plugin_manager_instance();
    if (self.current_plugin_ < 0) return Z2Z_PLUGIN_ERROR;
    self.stream_request_ = 1;
    return Z2Z_PLUGIN_OK;
}

int Z2Z_CALL PluginManager::host_stop_stream() {
    PluginManager& self = plugin_manager_instance();
    if (self.current_plugin_ < 0) return Z2Z_PLUGIN_ERROR;
    self.stream_request_ = -1;
    return Z2Z_PLUGIN_OK;
}

int Z2Z_CALL PluginManager::host_start_recording() {
    PluginManager& self = plugin_manager_instance();
    if (self.current_plugin_ < 0) return Z2Z_PLUGIN_ERROR;
    self.recording_request_ = 1;
    return Z2Z_PLUGIN_OK;
}

int Z2Z_CALL PluginManager::host_stop_recording() {
    PluginManager& self = plugin_manager_instance();
    if (self.current_plugin_ < 0) return Z2Z_PLUGIN_ERROR;
    self.recording_request_ = -1;
    return Z2Z_PLUGIN_OK;
}

int Z2Z_CALL PluginManager::host_switch_scene(const char* utf8_name) {
    PluginManager& self = plugin_manager_instance();
    if (self.current_plugin_ < 0 || !utf8_name || !utf8_name[0]) return Z2Z_PLUGIN_ERROR;
    self.scene_switch_requests_.emplace_back(utf8_name);
    return Z2Z_PLUGIN_OK;
}

void* Z2Z_CALL PluginManager::host_get_main_hwnd() {
    return plugin_manager_instance().hwnd_;
}

int Z2Z_CALL PluginManager::host_get_plugin_dir(const char* plugin_id, char* out_utf8, size_t cap) {
    PluginManager& self = plugin_manager_instance();
    if (!out_utf8 || cap == 0) return Z2Z_PLUGIN_ERROR;
    out_utf8[0] = 0;
    if (self.current_plugin_ >= 0 && (size_t)self.current_plugin_ < self.plugins_.size()) {
        const PluginRecord& current = self.plugins_[(size_t)self.current_plugin_];
        if (plugin_id && plugin_id[0] && current.id != plugin_id) return Z2Z_PLUGIN_UNSUPPORTED;
    } else if (!plugin_id || !plugin_id[0]) {
        return Z2Z_PLUGIN_ERROR;
    }
    const int idx = (plugin_id && plugin_id[0]) ? self.find_plugin_by_id(plugin_id)
                                                : self.current_plugin_;
    if (idx < 0) return Z2Z_PLUGIN_ERROR;
    const std::string dir = utf8_from_wide(self.plugins_[(size_t)idx].dir_path);
    if (dir.size() + 1 > cap) return Z2Z_PLUGIN_ERROR;
    std::memcpy(out_utf8, dir.c_str(), dir.size() + 1);
    return Z2Z_PLUGIN_OK;
}

int Z2Z_CALL PluginManager::host_register_event_listener(uint32_t event_mask,
                                                         Z2zEventCallback cb, void* user_data) {
    PluginManager& self = plugin_manager_instance();
    if (self.current_plugin_ < 0 || self.current_plugin_ >= (int)self.plugins_.size()) return Z2Z_PLUGIN_ERROR;
    if (!cb || event_mask == 0) return Z2Z_PLUGIN_ERROR;
    EventRecord ev;
    ev.plugin_index = (size_t)self.current_plugin_;
    ev.event_mask = event_mask;
    ev.callback = cb;
    ev.user_data = user_data;
    self.events_.push_back(ev);
    return Z2Z_PLUGIN_OK;
}

int Z2Z_CALL PluginManager::host_register_menu_item(const Z2zMenuItemDesc* desc) {
    PluginManager& self = plugin_manager_instance();
    if (self.current_plugin_ < 0 || self.current_plugin_ >= (int)self.plugins_.size()) return Z2Z_PLUGIN_ERROR;
    if (!desc || desc->struct_size < sizeof(Z2zMenuItemDesc) ||
        desc->api_version != Z2Z_PLUGIN_API_VERSION) return Z2Z_PLUGIN_ERROR;

    const size_t pi = (size_t)self.current_plugin_;
    const PluginRecord& rec = self.plugins_[pi];
    if (desc->location != Z2Z_MENU_TOOLS && desc->location != Z2Z_MENU_TOP_BAR)
        return Z2Z_PLUGIN_ERROR;
    if (desc->location == Z2Z_MENU_TOP_BAR && !rec.top_menu) {
        diag_log("plugin", "menu registration rejected: %s requested top menu without manifest top_menu=true",
                 rec.id.c_str());
        return Z2Z_PLUGIN_UNSUPPORTED;
    }

    const bool separator = (desc->flags & Z2Z_MENU_ITEM_SEPARATOR) != 0;
    std::string id = desc->id ? desc->id : "";
    std::string label = desc->label ? desc->label : "";
    if (separator) {
        if (id.empty()) {
            char buf[64] = {};
            std::snprintf(buf, sizeof(buf), "sep.%zu.%zu", pi, self.menus_.size());
            id = buf;
        }
        label.clear();
    } else {
        if (!desc->callback || label.empty() || !valid_local_id(id)) return Z2Z_PLUGIN_ERROR;
    }
    if (!valid_local_id(id)) return Z2Z_PLUGIN_ERROR;
    for (const auto& m : self.menus_) {
        if (m.plugin_index == pi && m.location == desc->location && m.id == id)
            return Z2Z_PLUGIN_ERROR;
    }

    MenuRecord menu;
    menu.plugin_index = pi;
    menu.location = desc->location;
    menu.id = id;
    menu.label = label;
    menu.separator = separator;
    menu.callback = desc->callback;
    menu.user_data = desc->user_data;
    self.menus_.push_back(std::move(menu));
    return Z2Z_PLUGIN_OK;
}

int Z2Z_CALL PluginManager::host_register_panel(const Z2zPanelDesc* desc) {
    PluginManager& self = plugin_manager_instance();
    if (self.current_plugin_ < 0 || self.current_plugin_ >= (int)self.plugins_.size()) return Z2Z_PLUGIN_ERROR;
    if (!desc || desc->struct_size < sizeof(Z2zPanelDesc) ||
        desc->api_version != Z2Z_PLUGIN_API_VERSION) return Z2Z_PLUGIN_ERROR;
    if (!desc->id || !desc->id[0] || !desc->title || !desc->title[0] || !desc->on_render_ui)
        return Z2Z_PLUGIN_ERROR;
    if ((desc->flags & Z2Z_PANEL_FLAG_DOCKABLE) && (desc->flags & Z2Z_PANEL_FLAG_POPUP))
        return Z2Z_PLUGIN_ERROR;
    const size_t pi = (size_t)self.current_plugin_;
    for (const auto& p : self.panels_) {
        if (p.plugin_index == pi && p.id == desc->id) return Z2Z_PLUGIN_ERROR;
    }

    PanelRecord panel;
    panel.plugin_index = pi;
    panel.id = desc->id;
    panel.title = desc->title;
    panel.flags = desc->flags;
    panel.popup = (desc->flags & Z2Z_PANEL_FLAG_POPUP) != 0;
    if (!(desc->width > 0.0f) || desc->width > 8192.0f) panel.width = 360.0f;
    else panel.width = desc->width;
    if (!(desc->height > 0.0f) || desc->height > 8192.0f) panel.height = 260.0f;
    else panel.height = desc->height;
    panel.visible = (desc->flags & Z2Z_PANEL_FLAG_DEFAULT_VISIBLE) != 0;
    panel.on_render_ui = desc->on_render_ui;
    panel.user_data = desc->user_data;
    self.panels_.push_back(std::move(panel));
    return Z2Z_PLUGIN_OK;
}

int Z2Z_CALL PluginManager::host_open_panel(const char* panel_id) {
    PluginManager& self = plugin_manager_instance();
    if (self.current_plugin_ < 0) return Z2Z_PLUGIN_ERROR;
    const int idx = self.find_panel_local((size_t)self.current_plugin_, panel_id);
    if (idx < 0) return Z2Z_PLUGIN_UNSUPPORTED;
    self.panels_[(size_t)idx].visible = true;
    return Z2Z_PLUGIN_OK;
}

int Z2Z_CALL PluginManager::host_close_panel(const char* panel_id) {
    PluginManager& self = plugin_manager_instance();
    if (self.current_plugin_ < 0) return Z2Z_PLUGIN_ERROR;
    const int idx = self.find_panel_local((size_t)self.current_plugin_, panel_id);
    if (idx < 0) return Z2Z_PLUGIN_UNSUPPORTED;
    self.panels_[(size_t)idx].visible = false;
    return Z2Z_PLUGIN_OK;
}

int Z2Z_CALL PluginManager::host_register_component(const Z2zComponentDesc* desc) {
    PluginManager& self = plugin_manager_instance();
    if (self.current_plugin_ < 0 || self.current_plugin_ >= (int)self.plugins_.size())
        return Z2Z_PLUGIN_ERROR;
    if (!desc || desc->struct_size < sizeof(Z2zComponentDesc) ||
        desc->api_version != Z2Z_PLUGIN_API_VERSION)
        return Z2Z_PLUGIN_ERROR;
    if (!desc->component_id || !desc->component_id[0] || !valid_local_id(desc->component_id) ||
        !desc->display_name || !desc->display_name[0])
        return Z2Z_PLUGIN_ERROR;
    const uint32_t valid_categories =
        Z2Z_COMPONENT_CATEGORY_BEHAVIOR | Z2Z_COMPONENT_CATEGORY_VISUAL |
        Z2Z_COMPONENT_CATEGORY_AUDIO;
    if (desc->category == 0 || (desc->category & ~valid_categories) != 0)
        return Z2Z_PLUGIN_ERROR;
    if (desc->prop_count > 0 && !desc->props) return Z2Z_PLUGIN_ERROR;
    const size_t pi = (size_t)self.current_plugin_;
    for (const auto& c : self.components_) {
        if (c.plugin_index == pi && c.component_id == desc->component_id) return Z2Z_PLUGIN_ERROR;
    }

    ComponentRecord rec;
    rec.plugin_index = pi;
    rec.plugin_id = self.plugins_[pi].id;
    rec.component_id = desc->component_id;
    rec.display_name = desc->display_name;
    rec.category = desc->category;
    rec.create = desc->create;
    rec.destroy = desc->destroy;
    rec.on_enable = desc->on_enable;
    rec.on_tick = desc->on_tick;
    rec.on_audio = desc->on_audio;
    rec.on_prepare_shader = desc->on_prepare_shader;
    rec.user_data = desc->user_data;
    rec.hlsl_body = desc->hlsl_pixel_body ? desc->hlsl_pixel_body : "";
    rec.add_effect_type = self.next_component_add_type_++;

    for (uint32_t i = 0; i < desc->prop_count; ++i) {
        const Z2zPropDesc& pd = desc->props[i];
        if (pd.struct_size < sizeof(Z2zPropDesc) || pd.api_version != Z2Z_PLUGIN_API_VERSION)
            return Z2Z_PLUGIN_ERROR;
        if (!pd.id || !pd.id[0] || pd.type > Z2Z_PROP_ENUM) return Z2Z_PLUGIN_ERROR;
        for (const auto& existing : rec.props) {
            if (existing.id == pd.id) return Z2Z_PLUGIN_ERROR;
        }
        ComponentProp p;
        p.id = pd.id;
        p.label = (pd.label && pd.label[0]) ? pd.label : pd.id;
        p.type = pd.type;
        p.min_value = pd.min_value;
        p.max_value = pd.max_value;
        p.default_float = pd.default_float;
        p.min_int = pd.min_int;
        p.max_int = pd.max_int;
        p.default_int = pd.default_int;
        for (int k = 0; k < 4; ++k)
            p.default_color[k] = std::isfinite(pd.default_color[k]) ? pd.default_color[k] : 0.0f;
        p.default_string = pd.default_string ? pd.default_string : "";
        p.fmt = (pd.fmt && safe_float_format(pd.fmt)) ? pd.fmt : "%.3f";
        if (p.type == Z2Z_PROP_FLOAT) {
            if (!std::isfinite(p.min_value) || !std::isfinite(p.max_value) ||
                !(p.max_value > p.min_value)) {
                p.min_value = 0.0f;
                p.max_value = 1.0f;
            }
            p.default_float = clamp_finite_float(p.default_float, p.min_value, p.max_value, 0.0f);
        } else if (p.type == Z2Z_PROP_INT) {
            if (p.max_int < p.min_int) p.max_int = p.min_int;
            if (p.default_int < p.min_int) p.default_int = p.min_int;
            if (p.default_int > p.max_int) p.default_int = p.max_int;
        } else if (p.type == Z2Z_PROP_BOOL) {
            p.default_int = p.default_int ? 1 : 0;
        } else if (p.type == Z2Z_PROP_ENUM) {
            if (!pd.enum_items || pd.enum_count <= 0) return Z2Z_PLUGIN_ERROR;
            for (int32_t k = 0; k < pd.enum_count; ++k) {
                if (!pd.enum_items[k] || !pd.enum_items[k][0]) return Z2Z_PLUGIN_ERROR;
                p.enum_items.emplace_back(pd.enum_items[k]);
            }
            if (p.default_int < 0) p.default_int = 0;
            if (p.default_int >= (int32_t)p.enum_items.size())
                p.default_int = (int32_t)p.enum_items.size() - 1;
        }
        rec.props.push_back(std::move(p));
    }

    if (!rec.hlsl_body.empty()) {
        std::string err;
        if (compile_component_shader(rec.hlsl_body, rec.hlsl_bytecode, err)) {
            rec.hlsl_compiled = true;
            diag_log("plugin", "component HLSL compiled: %s/%s", rec.plugin_id.c_str(),
                     rec.component_id.c_str());
        } else {
            rec.hlsl_compiled = false;
            rec.hlsl_bytecode.clear();
            diag_log("plugin", "component HLSL compile failed (component skipped in shader chain): %s/%s: %s",
                     rec.plugin_id.c_str(), rec.component_id.c_str(), err.c_str());
        }
    }

    const int token = rec.add_effect_type;
    diag_log("plugin", "component registered: %s/%s category=0x%X props=%u hlsl=%s token=%d",
             rec.plugin_id.c_str(), rec.component_id.c_str(), rec.category,
             (unsigned)rec.props.size(), rec.hlsl_compiled ? "compiled" : "none", token);
    self.components_.push_back(std::move(rec));
    return Z2Z_PLUGIN_OK;
}

const ComponentRecord* PluginManager::find_component(const std::string& plugin_id,
                                                                   const std::string& component_id) const {
    for (const auto& c : components_) {
        if (c.plugin_id == plugin_id && c.component_id == component_id) return &c;
    }
    return nullptr;
}

bool PluginManager::component_available(const std::string& plugin_id,
                                        const std::string& component_id) const {
    const ComponentRecord* c = find_component(plugin_id, component_id);
    return c && plugin_loaded(c->plugin_index);
}

int PluginManager::component_token_index(int effect_type) const {
    for (size_t i = 0; i < components_.size(); ++i) {
        if (components_[i].add_effect_type == effect_type) return (int)i;
    }
    return -1;
}

void PluginManager::ensure_component_params(LayerEffect& fx) const {
    const ComponentRecord* c = find_component(fx.plugin_id, fx.component_id);
    if (!c || !plugin_loaded(c->plugin_index)) return;
    ensure_component_defaults(*c, fx);
    fx.plugin_missing = false;
}

void PluginManager::reset_component_params(LayerEffect& fx) const {
    const ComponentRecord* c = find_component(fx.plugin_id, fx.component_id);
    if (!c || !plugin_loaded(c->plugin_index)) return;
    fx.plugin_params = json::object();
    ensure_component_defaults(*c, fx);
    fx.plugin_missing = false;
}

void PluginManager::normalize_effect(LayerEffect& fx) const {
    if ((int)fx.type >= kPluginComponentEffectTypeBase) {
        const int idx = component_token_index((int)fx.type);
        if (idx >= 0 && (size_t)idx < components_.size()) {
            const ComponentRecord& c = components_[(size_t)idx];
            fx.type = EffectType::PluginComponent;
            fx.plugin_id = c.plugin_id;
            fx.component_id = c.component_id;
            fx.plugin_missing = !plugin_loaded(c.plugin_index);
            if (!fx.plugin_missing) ensure_component_defaults(c, fx);
        } else {
            fx.type = EffectType::PluginComponent;
            fx.plugin_missing = true;
        }
        return;
    }
    if (fx.type == EffectType::PluginComponent) {
        const ComponentRecord* c = find_component(fx.plugin_id, fx.component_id);
        const bool avail = c && plugin_loaded(c->plugin_index);
        fx.plugin_missing = !avail;
        if (avail) ensure_component_defaults(*c, fx);
    }
}

void PluginManager::normalize_layer_effects(Layer& layer) const {
    for (auto& fx : layer.effects) normalize_effect(fx);
}

void PluginManager::normalize_collection_effects(SceneCollection& collection) const {
    for (auto& scene : collection.scenes) {
        for (auto& l : scene.layers()) normalize_layer_effects(*l);
    }
}

void PluginManager::begin_component_frame() {
    const auto now = std::chrono::steady_clock::now();
    if (!component_clock_started_) {
        component_clock_started_ = true;
        component_clock_start_ = now;
        component_clock_last_ = now;
        component_time_sec_ = 0.0;
        component_dt_sec_ = 0.0f;
        return;
    }
    double dt = std::chrono::duration<double>(now - component_clock_last_).count();
    if (!std::isfinite(dt) || dt < 0.0) dt = 0.0;
    if (dt > 0.25) dt = 0.25;
    component_dt_sec_ = (float)dt;
    component_clock_last_ = now;
    component_time_sec_ = std::chrono::duration<double>(now - component_clock_start_).count();
}

void PluginManager::set_audio_level(uint32_t layer_id, float level) {
    if (!std::isfinite(level)) level = 0.0f;
    if (level < 0.0f) level = 0.0f;
    if (level > 4.0f) level = 4.0f;
    audio_levels_[layer_id] = level;
}

float PluginManager::audio_level_for_layer(uint32_t layer_id) const {
    auto it = audio_levels_.find(layer_id);
    return it != audio_levels_.end() ? it->second : 0.0f;
}

void PluginManager::build_layer_runtime_transform(const Layer& layer,
                                                  Z2zLayerRuntimeTransform& rt) const {
    rt = {};
    rt.struct_size = (uint32_t)sizeof(Z2zLayerRuntimeTransform);
    rt.api_version = Z2Z_PLUGIN_API_VERSION;
    rt.time_sec = component_time_sec_;
    rt.dt_sec = component_dt_sec_;
    rt.audio_level = audio_level_for_layer(layer.id);
    rt.is_3d = layer.is_3d ? 1 : 0;
    rt.base_w = layer.w;
    rt.base_h = layer.h;
    rt.pos_2d[0] = layer.x;
    rt.pos_2d[1] = layer.y;
    rt.size_2d[0] = layer.w;
    rt.size_2d[1] = layer.h;
    rt.rot_2d_deg = layer.rot_deg;
    rt.pos_3d[0] = layer.position.x;
    rt.pos_3d[1] = layer.position.y;
    rt.pos_3d[2] = layer.position.z;
    rt.rot_3d_deg[0] = layer.rotation_deg.x;
    rt.rot_3d_deg[1] = layer.rotation_deg.y;
    rt.rot_3d_deg[2] = layer.rotation_deg.z;
    rt.scale_3d[0] = layer.scale.x;
    rt.scale_3d[1] = layer.scale.y;
    rt.scale_3d[2] = layer.scale.z;
    rt.opacity = layer.opacity;
    rt.visible = layer.visible ? 1 : 0;
}

PluginManager::ComponentInstance* PluginManager::ensure_component_instance(uint32_t layer_id,
                                                                          uint64_t instance_id,
                                                                          size_t component_index,
                                                                          bool enabled) {
    if (component_index >= components_.size()) return nullptr;
    const std::pair<uint32_t, uint64_t> key{layer_id, instance_id};
    auto it = component_instances_.find(key);
    if (it != component_instances_.end() && it->second.component_index != component_index) {
        destroy_component_instance(it->second.comp_inst, it->second.component_index);
        component_instances_.erase(it);
        it = component_instances_.end();
    }
    if (it == component_instances_.end()) {
        ComponentRecord& rec = components_[component_index];
        ComponentInstance inst;
        inst.component_index = component_index;
        inst.enabled = enabled;
        const int prev_current = current_plugin_;
        current_plugin_ = (int)rec.plugin_index;
        unsigned long code = 0;
        if (rec.create) {
            void* created = nullptr;
            if (!seh_component_create(rec.create, (uint64_t)layer_id, instance_id, rec.user_data,
                                      &created, &code)) {
                current_plugin_ = prev_current;
                mark_fault(rec.plugin_index, "component create", code);
                created = nullptr;
            }
            inst.comp_inst = created;
        }
        if (rec.on_enable) {
            if (!seh_component_enable(rec.on_enable, inst.comp_inst, enabled ? 1 : 0, &code)) {
                current_plugin_ = prev_current;
                mark_fault(rec.plugin_index, "component on_enable", code);
                inst.comp_inst = nullptr;
            }
        }
        current_plugin_ = prev_current;
        it = component_instances_.emplace(key, inst).first;
        return &it->second;
    }
    if (it->second.enabled != enabled) {
        it->second.enabled = enabled;
        const ComponentRecord& rec = components_[component_index];
        if (rec.on_enable) {
            const int prev_current = current_plugin_;
            current_plugin_ = (int)rec.plugin_index;
            unsigned long code = 0;
            if (!seh_component_enable(rec.on_enable, it->second.comp_inst, enabled ? 1 : 0, &code)) {
                current_plugin_ = prev_current;
                mark_fault(rec.plugin_index, "component on_enable", code);
            } else {
                current_plugin_ = prev_current;
            }
        }
    }
    return &it->second;
}

void PluginManager::destroy_component_instance(void* comp_inst, size_t component_index) {
    if (component_index >= components_.size()) return;
    const ComponentRecord& rec = components_[component_index];
    if (!rec.destroy) return;
    const int prev_current = current_plugin_;
    current_plugin_ = (int)rec.plugin_index;
    unsigned long code = 0;
    if (!seh_component_void(rec.destroy, comp_inst, &code)) {
        current_plugin_ = prev_current;
        mark_fault(rec.plugin_index, "component destroy", code);
    } else {
        current_plugin_ = prev_current;
    }
}

void PluginManager::release_all_component_instances() {
    for (auto& kv : component_instances_) {
        destroy_component_instance(kv.second.comp_inst, kv.second.component_index);
    }
    component_instances_.clear();
}

void PluginManager::destroy_component_instances_for_plugin(size_t plugin_index) {
    for (auto it = component_instances_.begin(); it != component_instances_.end();) {
        const size_t ci = it->second.component_index;
        if (ci < components_.size() && components_[ci].plugin_index == plugin_index) {
            destroy_component_instance(it->second.comp_inst, ci);
            it = component_instances_.erase(it);
        } else {
            ++it;
        }
    }
}

void PluginManager::sync_component_instances(SceneCollection& collection) {
    normalize_collection_effects(collection);
    for (auto& kv : component_instances_) kv.second.active = false;
    for (auto& scene : collection.scenes) {
        for (auto& l : scene.layers()) {
            for (auto& fx : l->effects) {
                if (fx.type != EffectType::PluginComponent) continue;
                const ComponentRecord* c = find_component(fx.plugin_id, fx.component_id);
                if (!c || !plugin_loaded(c->plugin_index)) {
                    fx.plugin_missing = true;
                    continue;
                }
                fx.plugin_missing = false;
                ensure_component_params(fx);
                const size_t ci = (size_t)(c - components_.data());
                ComponentInstance* inst = ensure_component_instance(l->id, fx.instance_id, ci,
                                                                    fx.enabled);
                if (inst) inst->active = true;
            }
        }
    }
    for (auto it = component_instances_.begin(); it != component_instances_.end();) {
        if (!it->second.active) {
            destroy_component_instance(it->second.comp_inst, it->second.component_index);
            it = component_instances_.erase(it);
        } else {
            ++it;
        }
    }
}

void PluginManager::apply_layer_ticks(const Layer& layer, Z2zLayerRuntimeTransform& rt) {
    const Z2zLayerRuntimeTransform base = rt;
    for (const auto& fx : layer.effects) {
        if (!fx.enabled || fx.type != EffectType::PluginComponent) continue;
        const ComponentRecord* c = find_component(fx.plugin_id, fx.component_id);
        if (!c || !plugin_loaded(c->plugin_index) || fx.plugin_missing) continue;
        if (!c->on_tick) continue;
        const size_t ci = (size_t)(c - components_.data());
        ComponentInstance* inst = ensure_component_instance(layer.id, fx.instance_id, ci, true);
        if (!inst) continue;
        Z2zPropReader reader;
        PropReaderCtx ctx;
        make_prop_reader(reader, ctx, c->props, fx.plugin_params);
        const int prev_current = current_plugin_;
        current_plugin_ = (int)c->plugin_index;
        unsigned long code = 0;
        const bool ok = seh_component_tick(c->on_tick, inst->comp_inst, &reader, &rt, &code);
        current_plugin_ = prev_current;
        sanitize_runtime_transform(rt, base);
        if (!ok) {
            mark_fault(c->plugin_index, "component on_tick", code);
            continue;
        }
        if (!inst->tick_logged) {
            inst->tick_logged = true;
            diag_log("plugin", "component on_tick running: %s/%s", c->plugin_id.c_str(),
                     c->component_id.c_str());
        }
    }
}

void PluginManager::prepare_layer_visual_passes(const Layer& layer,
                                                const Z2zLayerRuntimeTransform& rt,
                                                std::vector<PluginShaderPass>& out) {
    for (const auto& fx : layer.effects) {
        if (!fx.enabled || fx.type != EffectType::PluginComponent) continue;
        const ComponentRecord* c = find_component(fx.plugin_id, fx.component_id);
        if (!c || !plugin_loaded(c->plugin_index) || fx.plugin_missing) continue;
        if ((c->category & Z2Z_COMPONENT_CATEGORY_VISUAL) == 0) continue;
        if (!c->hlsl_compiled || c->hlsl_bytecode.empty()) continue;
        const size_t ci = (size_t)(c - components_.data());
        ComponentInstance* inst = ensure_component_instance(layer.id, fx.instance_id, ci, true);
        if (!inst) continue;
        float params[16] = {};
        if (c->on_prepare_shader) {
            Z2zPropReader reader;
            PropReaderCtx ctx;
            make_prop_reader(reader, ctx, c->props, fx.plugin_params);
            const int prev_current = current_plugin_;
            current_plugin_ = (int)c->plugin_index;
            unsigned long code = 0;
            const bool ok = seh_component_prepare_shader(c->on_prepare_shader, inst->comp_inst,
                                                         &reader, &rt, params, &code);
            current_plugin_ = prev_current;
            if (!ok) {
                mark_fault(c->plugin_index, "component on_prepare_shader", code);
                continue;
            }
        }
        sanitize_shader_params(params);
        PluginShaderPass pass;
        pass.key = c->plugin_id + "/" + c->component_id;
        pass.bytecode = c->hlsl_bytecode.data();
        pass.bytecode_size = c->hlsl_bytecode.size();
        for (int i = 0; i < 16; ++i) pass.params[i] = params[i];
        if (!inst->shader_logged) {
            inst->shader_logged = true;
            diag_log("plugin", "component HLSL pass prepared: %s/%s", c->plugin_id.c_str(),
                     c->component_id.c_str());
        }
        out.push_back(std::move(pass));
    }
}

void PluginManager::process_component_audio(uint32_t layer_id, const LayerEffect& fx,
                                            float* stereo_pcm, int frames, int sample_rate) {
    if (!stereo_pcm || frames <= 0 || !fx.enabled || fx.type != EffectType::PluginComponent)
        return;
    const ComponentRecord* c = find_component(fx.plugin_id, fx.component_id);
    if (!c || !plugin_loaded(c->plugin_index) || fx.plugin_missing || !c->on_audio) return;
    const size_t ci = (size_t)(c - components_.data());
    ComponentInstance* inst = ensure_component_instance(layer_id, fx.instance_id, ci, true);
    if (!inst) return;
    Z2zPropReader reader;
    PropReaderCtx ctx;
    make_prop_reader(reader, ctx, c->props, fx.plugin_params);
    const int prev_current = current_plugin_;
    current_plugin_ = (int)c->plugin_index;
    unsigned long code = 0;
    const bool ok = seh_component_audio(c->on_audio, inst->comp_inst, &reader, stereo_pcm,
                                        frames, sample_rate, &code);
    current_plugin_ = prev_current;
    sanitize_pcm(stereo_pcm, frames);
    if (!ok) mark_fault(c->plugin_index, "component on_audio", code);
}

// ---- 5.0-C1 自定义源 ----
static constexpr size_t kPluginSourceAudioFloats = 48000u * 2u * 2u;   // 2 秒立体声上限

const SourceRecord* PluginManager::find_source(const std::string& plugin_id,
                                               const std::string& source_id) const {
    for (const auto& s : sources_) {
        if (s.plugin_id == plugin_id && s.source_id == source_id) return &s;
    }
    return nullptr;
}

bool PluginManager::source_available(const std::string& plugin_id,
                                     const std::string& source_id) const {
    const SourceRecord* s = find_source(plugin_id, source_id);
    return s && plugin_loaded(s->plugin_index);
}

void PluginManager::ensure_source_params(const SourceRecord& rec, nlohmann::json& params) const {
    ensure_source_defaults(rec, params);
}

std::shared_ptr<PluginSource> PluginManager::create_plugin_source(const std::string& plugin_id,
                                                                  const std::string& source_id,
                                                                  const nlohmann::json& params,
                                                                  ID3D11Device* device) {
    const SourceRecord* rec = find_source(plugin_id, source_id);
    if (!rec || !plugin_loaded(rec->plugin_index)) return nullptr;
    nlohmann::json p = params;
    ensure_source_defaults(*rec, p);
    auto src = std::make_shared<PluginSource>(rec->plugin_id, rec->source_id, std::move(p),
                                              rec->caps, rec->default_width, rec->default_height,
                                              device);
    src->name = rec->display_name;
    return src;
}

std::shared_ptr<PluginSource> PluginManager::create_plugin_source_defaults(
    const std::string& plugin_id, const std::string& source_id, ID3D11Device* device) {
    return create_plugin_source(plugin_id, source_id, nlohmann::json::object(), device);
}

int PluginManager::source_record_index_for(PluginSource* source) const {
    if (!source) return -1;
    for (size_t i = 0; i < sources_.size(); ++i) {
        if (sources_[i].plugin_id == source->plugin_id() &&
            sources_[i].source_id == source->source_id())
            return (int)i;
    }
    return -1;
}

void PluginManager::source_props_changed(PluginSourceRuntime* rt) {
    if (!rt || !rt->owner || rt->source_index >= sources_.size()) return;
    const SourceRecord rec = sources_[rt->source_index];
    Z2zPropReader reader;
    PropReaderCtx ctx;
    make_prop_reader(reader, ctx, rec.props, rt->owner->params());
    const int prev_current = current_plugin_;
    current_plugin_ = (int)rec.plugin_index;
    unsigned long code = 0;
    if (rec.on_props_changed &&
        !seh_source_props_changed(rec.on_props_changed, rt->source_inst, &reader, &code)) {
        current_plugin_ = prev_current;
        mark_fault(rec.plugin_index, "source on_props_changed", code);
        return;
    }
    current_plugin_ = prev_current;
    rt->last_params = rt->owner->params();
}

PluginSourceRuntime* PluginManager::ensure_source_runtime(PluginSource* source) {
    if (!source) return nullptr;
    const int idx = source_record_index_for(source);
    if (idx < 0) return nullptr;
    const SourceRecord rec = sources_[(size_t)idx];
    if (!plugin_loaded(rec.plugin_index)) return nullptr;

    auto existing = source_runtimes_.find(source);
    if (existing != source_runtimes_.end()) {
        existing->second->owner = source;
        existing->second->source_index = (size_t)idx;
        existing->second->plugin_id = rec.plugin_id;
        existing->second->source_id = rec.source_id;
        return existing->second.get();
    }

    auto rt = std::make_shared<PluginSourceRuntime>();
    rt->owner = source;
    rt->source_index = (size_t)idx;
    rt->plugin_id = rec.plugin_id;
    rt->source_id = rec.source_id;
    rt->handle_token = next_source_token_++;
    rt->audio_ring.assign(kPluginSourceAudioFloats, 0.0f);
    source->attach_runtime(rt.get());
    {
        std::lock_guard<std::mutex> lk(source_token_mutex_);
        source_tokens_[rt->handle_token] = rt;
    }
    source_runtimes_[source] = rt;

    const int prev_current = current_plugin_;
    current_plugin_ = (int)rec.plugin_index;
    unsigned long code = 0;
    if (rec.create) {
        void* inst = nullptr;
        if (!seh_source_create(rec.create, (void*)(uintptr_t)rt->handle_token, rec.user_data,
                               &inst, &code)) {
            current_plugin_ = prev_current;
            mark_fault(rec.plugin_index, "source create", code);
            return rt.get();
        }
        rt->source_inst = inst;
        rt->created = true;
    }
    current_plugin_ = prev_current;
    rt->last_params = source->params();
    source_props_changed(rt.get());
    return rt.get();
}

void PluginManager::destroy_source_runtime(const std::shared_ptr<PluginSourceRuntime>& rt) {
    if (!rt) return;
    const uint64_t token = rt->handle_token;
    if (rt->owner) rt->owner->attach_runtime(nullptr);
    rt->owner = nullptr;
    if (rt->source_index < sources_.size()) {
        const SourceRecord rec = sources_[rt->source_index];
        if (rec.destroy) {
            const int prev_current = current_plugin_;
            current_plugin_ = (int)rec.plugin_index;
            unsigned long code = 0;
            if (!seh_source_destroy(rec.destroy, rt->source_inst, &code)) {
                current_plugin_ = prev_current;
                mark_fault(rec.plugin_index, "source destroy", code);
            } else {
                current_plugin_ = prev_current;
            }
        }
    }
    rt->source_inst = nullptr;
    rt->created = false;
    rt->handle_token = 0;
    if (token != 0) {
        std::lock_guard<std::mutex> lk(source_token_mutex_);
        source_tokens_.erase(token);
    }
}

void PluginManager::release_plugin_source(PluginSource* source) {
    if (!source) return;
    auto it = source_runtimes_.find(source);
    if (it == source_runtimes_.end()) {
        source->attach_runtime(nullptr);
        return;
    }
    auto rt = it->second;
    source_runtimes_.erase(it);
    destroy_source_runtime(rt);
}

void PluginManager::release_all_source_runtimes() {
    std::vector<std::shared_ptr<PluginSourceRuntime>> runtimes;
    runtimes.reserve(source_runtimes_.size());
    for (auto& kv : source_runtimes_) runtimes.push_back(kv.second);
    source_runtimes_.clear();
    for (auto& rt : runtimes) destroy_source_runtime(rt);
}

void PluginManager::destroy_source_runtimes_for_plugin(size_t plugin_index) {
    for (auto it = source_runtimes_.begin(); it != source_runtimes_.end();) {
        const size_t idx = it->second->source_index;
        if (idx < sources_.size() && sources_[idx].plugin_index == plugin_index) {
            auto rt = it->second;
            it = source_runtimes_.erase(it);
            destroy_source_runtime(rt);
        } else {
            ++it;
        }
    }
}

void PluginManager::sync_plugin_sources(SceneCollection& collection) {
    std::unordered_set<const PluginSource*> live;
    for (auto& scene : collection.scenes) {
        for (auto& l : scene.layers()) {
            if (!l->source) continue;
            auto* ps = dynamic_cast<PluginSource*>(l->source.get());
            if (ps) live.insert(ps);
        }
    }

    std::unordered_set<const PluginSource*> active;
    for (const PluginSource* source : live) {
        const int idx = source_record_index_for(
            const_cast<PluginSource*>(source));
        if (idx < 0) continue;
        const SourceRecord rec = sources_[(size_t)idx];
        if (!plugin_loaded(rec.plugin_index)) continue;
        PluginSourceRuntime* rt = ensure_source_runtime(const_cast<PluginSource*>(source));
        if (!rt) continue;
        active.insert(source);
        if (!rt->owner) rt->owner = const_cast<PluginSource*>(source);
        if (!plugin_loaded(rec.plugin_index)) continue;
        if (rt->owner && rt->last_params != rt->owner->params()) source_props_changed(rt);
        if (!rec.on_tick) continue;
        if (!rt->owner) continue;
        Z2zPropReader reader;
        PropReaderCtx ctx;
        make_prop_reader(reader, ctx, rec.props, rt->owner->params());
        const int prev_current = current_plugin_;
        current_plugin_ = (int)rec.plugin_index;
        unsigned long code = 0;
        const bool ok = seh_source_tick(rec.on_tick, rt->source_inst, &reader,
                                        component_time_sec_, component_dt_sec_, &code);
        current_plugin_ = prev_current;
        if (!ok) mark_fault(rec.plugin_index, "source on_tick", code);
    }

    for (auto it = source_runtimes_.begin(); it != source_runtimes_.end();) {
        if (!active.count(it->first)) {
            auto rt = it->second;
            it = source_runtimes_.erase(it);
            destroy_source_runtime(rt);
        } else {
            ++it;
        }
    }
}

void PluginManager::invoke_confirm_callback(size_t plugin_index, Z2zConfirmCallback cb,
                                            void* user_data, int confirmed) {
    if (!cb || plugin_index >= plugins_.size() || !plugin_loaded(plugin_index)) return;
    const int prev_current = current_plugin_;
    current_plugin_ = (int)plugin_index;
    unsigned long code = 0;
    if (!seh_confirm_callback(cb, confirmed, user_data, &code)) {
        current_plugin_ = prev_current;
        mark_fault(plugin_index, "confirm callback", code);
    } else {
        current_plugin_ = prev_current;
    }
}

// ---- EffectType::PluginComponent 通用处理器 ----
namespace {
class PluginComponentEffectHandler final : public IEffectHandler {
public:
    const EffectDescriptor& descriptor() const override {
        static const EffectDescriptor d = {
            EffectType::PluginComponent, "plugin_component", "effect.plugin_component",
            "plugin component 插件 组件 component", TargetAll, false
        };
        return d;
    }
    bool supports_layer(const Layer&) const override { return true; }
    bool can_attach(const Layer&, std::string*) const override { return true; }
    LayerEffect make_default(uint64_t id) const override {
        LayerEffect fx;
        fx.instance_id = id;
        fx.type = EffectType::PluginComponent;
        fx.enabled = true;
        return fx;
    }
    void reset_params(LayerEffect& fx) const override {
        if (fx.type == EffectType::PluginComponent)
            plugin_manager_instance().reset_component_params(fx);
    }
    void serialize_params(const LayerEffect& fx, nlohmann::json& out) const override {
        out["plugin_id"] = fx.plugin_id;
        out["component_id"] = fx.component_id;
        out["params"] = fx.plugin_params;
    }
    void deserialize_params(LayerEffect& fx, const nlohmann::json& in) const override {
        fx.plugin_id = in.value("plugin_id", std::string());
        fx.component_id = in.value("component_id", std::string());
        if (in.contains("params")) fx.plugin_params = in["params"];
        else fx.plugin_params = nlohmann::json::object();
        fx.plugin_missing = !plugin_manager_instance().component_available(fx.plugin_id,
                                                                           fx.component_id);
        if (fx.plugin_missing) {
            diag_log("plugin", "missing component preserved: %s/%s", fx.plugin_id.c_str(),
                     fx.component_id.c_str());
        } else {
            plugin_manager_instance().ensure_component_params(fx);
        }
    }
    void draw_ui(EffectUiContext&, const Layer&, const LayerEffect&) const override {}
};
} // namespace

const IEffectHandler* plugin_component_effect_handler() {
    static PluginComponentEffectHandler handler;
    return &handler;
}

int Z2Z_CALL PluginManager::host_register_source(const Z2zSourceDesc* desc) {
    PluginManager& self = plugin_manager_instance();
    if (self.current_plugin_ < 0 || self.current_plugin_ >= (int)self.plugins_.size())
        return Z2Z_PLUGIN_ERROR;
    if (!desc || desc->struct_size < sizeof(Z2zSourceDesc) ||
        desc->api_version != Z2Z_PLUGIN_API_VERSION)
        return Z2Z_PLUGIN_ERROR;
    if (!desc->source_id || !desc->source_id[0] || !valid_local_id(desc->source_id) ||
        !desc->display_name || !desc->display_name[0])
        return Z2Z_PLUGIN_ERROR;
    if (desc->caps == 0 || (desc->caps & ~(Z2Z_SOURCE_CAP_VIDEO | Z2Z_SOURCE_CAP_AUDIO)) != 0)
        return Z2Z_PLUGIN_ERROR;
    if (desc->default_width < 1 || desc->default_width > 4096 ||
        desc->default_height < 1 || desc->default_height > 4096)
        return Z2Z_PLUGIN_ERROR;
    if (desc->prop_count > 0 && !desc->props) return Z2Z_PLUGIN_ERROR;
    const size_t pi = (size_t)self.current_plugin_;
    for (const auto& s : self.sources_) {
        if (s.plugin_index == pi && s.source_id == desc->source_id) return Z2Z_PLUGIN_ERROR;
    }

    SourceRecord rec;
    rec.plugin_index = pi;
    rec.plugin_id = self.plugins_[pi].id;
    rec.source_id = desc->source_id;
    rec.display_name = desc->display_name;
    rec.caps = desc->caps;
    rec.default_width = desc->default_width;
    rec.default_height = desc->default_height;
    rec.create = desc->create;
    rec.destroy = desc->destroy;
    rec.on_props_changed = desc->on_props_changed;
    rec.on_tick = desc->on_tick;
    rec.user_data = desc->user_data;
    for (uint32_t i = 0; i < desc->prop_count; ++i) {
        ComponentProp p;
        if (!convert_prop_desc(desc->props[i], p)) return Z2Z_PLUGIN_ERROR;
        for (const auto& existing : rec.props) {
            if (existing.id == p.id) return Z2Z_PLUGIN_ERROR;
        }
        rec.props.push_back(std::move(p));
    }
    diag_log("plugin", "source registered: %s/%s caps=0x%X props=%u default=%dx%d",
             rec.plugin_id.c_str(), rec.source_id.c_str(), rec.caps, (unsigned)rec.props.size(),
             rec.default_width, rec.default_height);
    self.sources_.push_back(std::move(rec));
    return Z2Z_PLUGIN_OK;
}

int Z2Z_CALL PluginManager::host_source_submit_video(void* source_handle,
                                                      const uint8_t* bgra_pixels,
                                                      int width, int height,
                                                      int stride_bytes) {
    if (!source_handle || !bgra_pixels) return Z2Z_PLUGIN_ERROR;
    if (width < 1 || width > 4096 || height < 1 || height > 4096) return Z2Z_PLUGIN_ERROR;
    const int row_bytes = width * 4;
    if (stride_bytes < row_bytes || stride_bytes > row_bytes + 65536) return Z2Z_PLUGIN_ERROR;
    PluginManager& self = plugin_manager_instance();
    std::shared_ptr<PluginSourceRuntime> rt;
    {
        std::lock_guard<std::mutex> lk(self.source_token_mutex_);
        auto it = self.source_tokens_.find((uint64_t)(uintptr_t)source_handle);
        if (it != self.source_tokens_.end()) rt = it->second.lock();
    }
    if (!rt) return Z2Z_PLUGIN_ERROR;
    const size_t bytes = (size_t)width * (size_t)height * 4u;
    try {
        std::lock_guard<std::mutex> lk(rt->frame_mutex);
        if (rt->pending.size() < bytes) rt->pending.resize(bytes);
        for (int y = 0; y < height; ++y) {
            std::memcpy(rt->pending.data() + (size_t)y * (size_t)width * 4u,
                        bgra_pixels + (size_t)y * (size_t)stride_bytes, (size_t)width * 4u);
        }
        rt->pending_w = width;
        rt->pending_h = height;
        rt->pending_stride = stride_bytes;
        rt->pending_dirty = true;
        ++rt->frame_serial;
        if (!rt->video_accepted_logged) {
            rt->video_accepted_logged = true;
            diag_log("plugin", "custom source video accepted: %s/%s %dx%d stride=%d",
                     rt->plugin_id.c_str(), rt->source_id.c_str(), width, height, stride_bytes);
        }
    } catch (...) {
        return Z2Z_PLUGIN_ERROR;
    }
    return Z2Z_PLUGIN_OK;
}

int Z2Z_CALL PluginManager::host_source_submit_audio(void* source_handle,
                                                      const float* stereo_pcm,
                                                      int frames, int sample_rate) {
    if (!source_handle || !stereo_pcm) return Z2Z_PLUGIN_ERROR;
    if (frames <= 0 || frames > 480000 || sample_rate < 8000 || sample_rate > 192000)
        return Z2Z_PLUGIN_ERROR;
    PluginManager& self = plugin_manager_instance();
    std::shared_ptr<PluginSourceRuntime> rt;
    {
        std::lock_guard<std::mutex> lk(self.source_token_mutex_);
        auto it = self.source_tokens_.find((uint64_t)(uintptr_t)source_handle);
        if (it != self.source_tokens_.end()) rt = it->second.lock();
    }
    if (!rt) return Z2Z_PLUGIN_ERROR;
    try {
        std::lock_guard<std::mutex> lk(rt->audio_mutex);
        if (rt->audio_ring.empty()) rt->audio_ring.assign(kPluginSourceAudioFloats, 0.0f);
        const size_t cap = rt->audio_ring.size();
        if (cap < 4) return Z2Z_PLUGIN_ERROR;
        auto push_frame = [&](float l, float r) {
            if (!std::isfinite(l)) l = 0.0f;
            if (!std::isfinite(r)) r = 0.0f;
            if (rt->audio_count + 2 > cap) {
                rt->audio_read = (rt->audio_read + 2) % cap;
                rt->audio_count -= 2;
            }
            rt->audio_ring[rt->audio_write] = l;
            rt->audio_ring[(rt->audio_write + 1) % cap] = r;
            rt->audio_write = (rt->audio_write + 2) % cap;
            rt->audio_count += 2;
        };
        if (sample_rate == 48000) {
            for (int i = 0; i < frames; ++i) {
                push_frame(stereo_pcm[i * 2], stereo_pcm[i * 2 + 1]);
            }
        } else {
            int64_t out_frames = (int64_t)frames * 48000 / sample_rate;
            if (out_frames < 1) out_frames = 1;
            for (int64_t j = 0; j < out_frames; ++j) {
                const double pos = (double)j * (double)sample_rate / 48000.0;
                int i0 = (int)pos;
                if (i0 >= frames) i0 = frames - 1;
                int i1 = (i0 + 1 < frames) ? (i0 + 1) : i0;
                const float f = (float)(pos - (double)i0);
                const float l = stereo_pcm[i0 * 2] * (1.0f - f) + stereo_pcm[i1 * 2] * f;
                const float r = stereo_pcm[i0 * 2 + 1] * (1.0f - f) + stereo_pcm[i1 * 2 + 1] * f;
                push_frame(l, r);
            }
        }
        if (!rt->audio_logged) {
            rt->audio_logged = true;
            diag_log("plugin", "custom source audio accepted: %s/%s frames=%d sr=%d",
                     rt->plugin_id.c_str(), rt->source_id.c_str(), frames, sample_rate);
        }
    } catch (...) {
        return Z2Z_PLUGIN_ERROR;
    }
    return Z2Z_PLUGIN_OK;
}

int Z2Z_CALL PluginManager::host_update_menu_item(const char* item_id, const char* new_label,
                                                   int enabled) {
    PluginManager& self = plugin_manager_instance();
    if (self.current_plugin_ < 0 || (size_t)self.current_plugin_ >= self.plugins_.size())
        return Z2Z_PLUGIN_ERROR;
    if (!item_id || !item_id[0]) return Z2Z_PLUGIN_ERROR;
    const size_t pi = (size_t)self.current_plugin_;
    bool found = false;
    for (auto& m : self.menus_) {
        if (m.plugin_index != pi || m.id != item_id) continue;
        if (m.separator) continue;
        if (new_label) m.label = new_label;
        if (enabled >= 0) m.enabled = (enabled != 0);
        found = true;
    }
    return found ? Z2Z_PLUGIN_OK : Z2Z_PLUGIN_UNSUPPORTED;
}

int Z2Z_CALL PluginManager::host_open_url(const char* utf8_url) {
    if (!utf8_url || !utf8_url[0]) return Z2Z_PLUGIN_ERROR;
    if (_strnicmp(utf8_url, "http://", 7) != 0 && _strnicmp(utf8_url, "https://", 8) != 0)
        return Z2Z_PLUGIN_UNSUPPORTED;
    const std::wstring url = wide_from_utf8(utf8_url);
    if (url.empty()) return Z2Z_PLUGIN_ERROR;
    const HINSTANCE h = ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr,
                                       SW_SHOWNORMAL);
    return ((INT_PTR)h > 32) ? Z2Z_PLUGIN_OK : Z2Z_PLUGIN_ERROR;
}

int Z2Z_CALL PluginManager::host_set_clipboard_text(const char* utf8_text) {
    PluginManager& self = plugin_manager_instance();
    if (!utf8_text) return Z2Z_PLUGIN_ERROR;
    const int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8_text, -1, nullptr, 0);
    if (wlen <= 0) return Z2Z_PLUGIN_ERROR;
    std::wstring wide((size_t)wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8_text, -1, wide.data(), wlen);
    if (!OpenClipboard(self.hwnd_)) return Z2Z_PLUGIN_ERROR;
    if (!EmptyClipboard()) { CloseClipboard(); return Z2Z_PLUGIN_ERROR; }
    const SIZE_T bytes = (SIZE_T)wlen * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!mem) { CloseClipboard(); return Z2Z_PLUGIN_ERROR; }
    void* p = GlobalLock(mem);
    if (!p) { GlobalFree(mem); CloseClipboard(); return Z2Z_PLUGIN_ERROR; }
    std::memcpy(p, wide.data(), bytes);
    GlobalUnlock(mem);
    if (!SetClipboardData(CF_UNICODETEXT, mem)) {
        GlobalFree(mem);
        CloseClipboard();
        return Z2Z_PLUGIN_ERROR;
    }
    CloseClipboard();
    return Z2Z_PLUGIN_OK;
}

int Z2Z_CALL PluginManager::host_show_confirm_dialog(const char* title, const char* message,
                                                      const char* ok_label,
                                                      const char* cancel_label,
                                                      Z2zConfirmCallback cb, void* user_data) {
    PluginManager& self = plugin_manager_instance();
    if (self.current_plugin_ < 0 || (size_t)self.current_plugin_ >= self.plugins_.size())
        return Z2Z_PLUGIN_ERROR;
    if (!title || !title[0] || !message || !message[0] || !cb) return Z2Z_PLUGIN_ERROR;
    return plugin_ui_enqueue_confirm((size_t)self.current_plugin_, title, message,
                                     ok_label, cancel_label, cb, user_data);
}

} // namespace z2z
