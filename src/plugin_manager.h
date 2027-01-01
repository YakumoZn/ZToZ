#pragma once
// ZToZ v0.5.0 —— 原生 DLL 插件管理器（目录隔离加载 + SEH 异常隔离）。
#include <Windows.h>
#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "plugin_api.h"
#include "effects/effect_interface.h"
#include "scene.h"

namespace z2z {

struct AppSettings;
struct Layer;
class SceneCollection;

using PluginQueryFn = const Z2zPluginInfo* (Z2Z_CALL*)(void);
using PluginInitFn = int (Z2Z_CALL*)(const Z2zHostApi*);
using PluginShutdownFn = void (Z2Z_CALL*)(void);

// 插件热键动作编码起点；1..5 保留给宿主核心动作。
inline constexpr int kPluginHotkeyActionBase = 1000;

enum class PluginState : uint32_t {
    Loaded,    // 已启用并成功初始化
    Disabled,  // 已被用户禁用（config.json disabled_plugins）
    SafeMode,  // --safe-mode 跳过加载
    Failed,    // manifest / DLL / 导出符号 / init 失败
    Faulted,   // 运行时硬件异常，后续回调已停用
};

struct PluginView {
    std::string id;
    std::string name;
    std::string version;
    std::string author;
    std::string description;
    std::string reason;
    PluginState state = PluginState::Failed;
    bool top_menu = false;
};

struct PluginPendingActions {
    int stream = 0;     // +1 = start, -1 = stop, 0 = none
    int recording = 0;  // +1 = start, -1 = stop, 0 = none
    std::vector<std::string> switch_scenes;
};

struct ComponentProp {
    std::string id;
    std::string label;
    uint32_t type = 0;
    float min_value = 0.0f, max_value = 0.0f, default_float = 0.0f;
    int32_t min_int = 0, max_int = 0, default_int = 0;
    float default_color[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    std::string default_string;
    std::string fmt;
    std::vector<std::string> enum_items;
};

struct ComponentRecord {
    size_t plugin_index = 0;
    std::string plugin_id;
    std::string component_id;
    std::string display_name;
    uint32_t category = 0;
    std::vector<ComponentProp> props;
    Z2zComponentCreateFn create = nullptr;
    Z2zComponentDestroyFn destroy = nullptr;
    Z2zComponentEnableFn on_enable = nullptr;
    Z2zComponentTickFn on_tick = nullptr;
    Z2zComponentAudioFn on_audio = nullptr;
    Z2zComponentPrepareShaderFn on_prepare_shader = nullptr;
    std::string hlsl_body;
    std::vector<uint8_t> hlsl_bytecode;
    bool hlsl_compiled = false;
    int add_effect_type = 0;
    void* user_data = nullptr;
    bool tick_logged = false;
};

struct PluginShaderPass {
    std::string key;
    const void* bytecode = nullptr;
    size_t bytecode_size = 0;
    float params[16] = {};
};

// 5.0-C1：插件自定义源描述与运行时。
struct SourceRecord {
    size_t plugin_index = 0;
    std::string plugin_id;
    std::string source_id;
    std::string display_name;
    uint32_t caps = 0;
    int default_width = 640;
    int default_height = 360;
    std::vector<ComponentProp> props;
    Z2zSourceCreateFn create = nullptr;
    Z2zSourceDestroyFn destroy = nullptr;
    Z2zSourcePropsChangedFn on_props_changed = nullptr;
    Z2zSourceTickFn on_tick = nullptr;
    void* user_data = nullptr;
};

class PluginSource;
struct PluginSourceRuntime {
    PluginSource* owner = nullptr;
    uint64_t handle_token = 0;
    size_t source_index = 0;
    std::string plugin_id;
    std::string source_id;
    void* source_inst = nullptr;
    bool created = false;
    bool video_logged = false;
    bool video_accepted_logged = false;
    bool audio_logged = false;
    nlohmann::json last_params;

    std::mutex frame_mutex;
    std::vector<uint8_t> pending;
    std::vector<uint8_t> upload;
    int pending_w = 0, pending_h = 0, pending_stride = 0;
    int upload_w = 0, upload_h = 0;
    bool pending_dirty = false;
    bool has_upload = false;
    uint64_t frame_serial = 0;
    uint64_t upload_serial = 0;

    std::mutex audio_mutex;
    std::vector<float> audio_ring;
    size_t audio_read = 0, audio_write = 0, audio_count = 0;
};

// 宿主自定义源包装：视频上传到 BGRA8 动态纹理，音频来自有界环形缓冲。
class PluginSource final : public Z2ZSource {
public:
    PluginSource(std::string plugin_id, std::string source_id, nlohmann::json params,
                 uint32_t caps, int default_w, int default_h, ID3D11Device* device);
    ~PluginSource() override;

    bool source_is_plugin() const override { return true; }
    bool source_has_audio() const override { return (caps_ & Z2Z_SOURCE_CAP_AUDIO) != 0; }
    bool source_has_video() const override { return (caps_ & Z2Z_SOURCE_CAP_VIDEO) != 0; }
    bool source_premultiplied() const override { return false; }

    HRESULT begin_read(ID3D11ShaderResourceView*& srv) override;
    void end_read() override {}
    void read_audio(float* dst, size_t frames);

    const std::string& plugin_id() const { return plugin_id_; }
    const std::string& source_id() const { return source_id_; }
    const nlohmann::json& params() const { return params_; }
    uint32_t caps() const { return caps_; }
    void attach_runtime(PluginSourceRuntime* rt) { runtime_ = rt; }
    PluginSourceRuntime* runtime() const { return runtime_; }

private:
    bool ensure_video_texture(int w, int h);
    void release_video_texture();

    std::string plugin_id_;
    std::string source_id_;
    nlohmann::json params_;
    uint32_t caps_ = 0;
    ID3D11Device* device_ = nullptr;
    ID3D11Texture2D* tex_ = nullptr;
    ID3D11ShaderResourceView* srv_ = nullptr;
    int tex_w_ = 0, tex_h_ = 0;
    PluginSourceRuntime* runtime_ = nullptr;
    std::vector<uint8_t> staging_;
    int staging_w_ = 0, staging_h_ = 0;
    uint64_t uploaded_serial_ = 0;
    bool frame_logged_ = false;
};

class PluginManager {
public:
    struct PluginRecord {
        std::string dir_name;
        std::wstring dir_path;
        std::wstring manifest_path;
        std::string entry;
        std::wstring dll_path;
        std::string id;
        std::string name;
        std::string version;
        std::string author;
        std::string description;
        int manifest_api_version = 0;
        bool manifest_ok = false;
        bool top_menu = false;
        bool initialized = false;
        PluginState state = PluginState::Failed;
        std::string reason;
        HMODULE module = nullptr;
        PluginQueryFn query_fn = nullptr;
        PluginInitFn init_fn = nullptr;
        PluginShutdownFn shutdown_fn = nullptr;
    };

    struct MenuRecord {
        size_t plugin_index = 0;
        uint32_t location = Z2Z_MENU_TOOLS;
        std::string id;
        std::string label;
        bool separator = false;
        bool enabled = true;
        Z2zMenuCallback callback = nullptr;
        void* user_data = nullptr;
    };

    struct PanelRecord {
        size_t plugin_index = 0;
        std::string id;
        std::string title;
        uint32_t flags = 0;
        float width = 360.0f;
        float height = 260.0f;
        bool popup = false;
        bool visible = false;
        Z2zPanelRenderCallback on_render_ui = nullptr;
        void* user_data = nullptr;
    };

    struct EventRecord {
        size_t plugin_index = 0;
        uint32_t event_mask = 0;
        Z2zEventCallback callback = nullptr;
        void* user_data = nullptr;
    };

    struct HotkeyActionRecord {
        size_t plugin_index = 0;
        std::string action_id;
        std::string display_name;
        int action_code = 0;
        Z2zActionCallback callback = nullptr;
        void* user_data = nullptr;
        bool committed = false;
    };

    bool initialize(HWND hwnd, AppSettings* settings, bool safe_mode);
    void shutdown();
    void broadcast_app_closing();
    void update_runtime_state(const Z2zRuntimeState& state);
    PluginPendingActions take_pending_actions();

    bool safe_mode() const { return safe_mode_; }
    std::vector<PluginView> views() const;

    bool has_session_stream_target() const { return has_session_target_; }
    void apply_session_stream_target(AppSettings& settings) const;

    // 给插件 UI 使用。
    bool plugin_loaded(size_t plugin_index) const;
    bool plugin_faulted(size_t plugin_index) const;
    bool plugin_top_menu(size_t plugin_index) const;
    const PluginRecord& plugin(size_t plugin_index) const;
    size_t plugins_count() const { return plugins_.size(); }
    const std::vector<MenuRecord>& menus() const { return menus_; }
    const std::vector<PanelRecord>& panels() const { return panels_; }
    void set_panel_visible(size_t panel_index, bool visible);
    bool invoke_menu(size_t menu_index);
    bool invoke_panel_render(size_t panel_index, Z2zUiCtx* ui);

    // 宿主消息循环收到插件热键动作编码后调用。
    bool dispatch_hotkey_action(int action_code);

    // ---- 5.0-B 图层组件 ----
    const std::vector<ComponentRecord>& components() const { return components_; }
    const ComponentRecord* find_component(const std::string& plugin_id,
                                          const std::string& component_id) const;
    bool component_available(const std::string& plugin_id, const std::string& component_id) const;
    void normalize_effect(LayerEffect& fx) const;
    void normalize_collection_effects(SceneCollection& collection) const;
    void ensure_component_params(LayerEffect& fx) const;
    void reset_component_params(LayerEffect& fx) const;

    void begin_component_frame();
    double component_time_sec() const { return component_time_sec_; }
    float component_dt_sec() const { return component_dt_sec_; }
    void set_audio_level(uint32_t layer_id, float level);
    float audio_level_for_layer(uint32_t layer_id) const;

    void sync_component_instances(SceneCollection& collection);
    void release_all_component_instances();
    void destroy_component_instances_for_plugin(size_t plugin_index);

    void build_layer_runtime_transform(const Layer& layer, Z2zLayerRuntimeTransform& rt) const;
    void apply_layer_ticks(const Layer& layer, Z2zLayerRuntimeTransform& rt);
    void prepare_layer_visual_passes(const Layer& layer, const Z2zLayerRuntimeTransform& rt,
                                     std::vector<PluginShaderPass>& out);
    void process_component_audio(uint32_t layer_id, const LayerEffect& fx,
                                 float* stereo_pcm, int frames, int sample_rate);

    // ---- 5.0-C1 自定义源 ----
    const std::vector<SourceRecord>& sources() const { return sources_; }
    const SourceRecord* find_source(const std::string& plugin_id,
                                    const std::string& source_id) const;
    bool source_available(const std::string& plugin_id, const std::string& source_id) const;
    std::shared_ptr<PluginSource> create_plugin_source(const std::string& plugin_id,
                                                        const std::string& source_id,
                                                        const nlohmann::json& params,
                                                        ID3D11Device* device);
    std::shared_ptr<PluginSource> create_plugin_source_defaults(const std::string& plugin_id,
                                                                 const std::string& source_id,
                                                                 ID3D11Device* device);
    void ensure_source_params(const SourceRecord& rec, nlohmann::json& params) const;
    void sync_plugin_sources(SceneCollection& collection);
    void release_all_source_runtimes();
    void destroy_source_runtimes_for_plugin(size_t plugin_index);
    void release_plugin_source(PluginSource* source);

    // 供 plugin_ui 确认弹窗在关闭时回调（内部 set current_plugin + SEH）。
    void invoke_confirm_callback(size_t plugin_index, Z2zConfirmCallback cb,
                                 void* user_data, int confirmed);

private:
    static void Z2Z_CALL host_log_message(int level, const char* tag, const char* utf8_msg);
    static int Z2Z_CALL host_get_runtime_state(Z2zRuntimeState* out_state);
    static int Z2Z_CALL host_register_hotkey_action(const char* action_id, const char* display_name,
                                                    Z2zActionCallback cb, void* user_data);
    static int Z2Z_CALL host_set_stream_session_target(const char* rtmp_url, const char* rtmp_key);
    static int Z2Z_CALL host_request_stream_control(int start);
    static void* Z2Z_CALL host_get_main_hwnd();
    static int Z2Z_CALL host_get_plugin_dir(const char* plugin_id, char* out_utf8, size_t cap);
    static int Z2Z_CALL host_log(int level, const char* tag, const char* utf8_msg);
    static int Z2Z_CALL host_start_stream();
    static int Z2Z_CALL host_stop_stream();
    static int Z2Z_CALL host_start_recording();
    static int Z2Z_CALL host_stop_recording();
    static int Z2Z_CALL host_switch_scene(const char* utf8_name);
    static int Z2Z_CALL host_register_event_listener(uint32_t event_mask, Z2zEventCallback cb,
                                                     void* user_data);
    static int Z2Z_CALL host_register_menu_item(const Z2zMenuItemDesc* desc);
    static int Z2Z_CALL host_register_panel(const Z2zPanelDesc* desc);
    static int Z2Z_CALL host_open_panel(const char* panel_id);
    static int Z2Z_CALL host_close_panel(const char* panel_id);
    static int Z2Z_CALL host_register_component(const Z2zComponentDesc* desc);
    static int Z2Z_CALL host_register_source(const Z2zSourceDesc* desc);
    static int Z2Z_CALL host_source_submit_video(void* source_handle, const uint8_t* bgra_pixels,
                                                 int width, int height, int stride_bytes);
    static int Z2Z_CALL host_source_submit_audio(void* source_handle, const float* stereo_pcm,
                                                 int frames, int sample_rate);
    static int Z2Z_CALL host_update_menu_item(const char* item_id, const char* new_label,
                                              int enabled);
    static int Z2Z_CALL host_open_url(const char* utf8_url);
    static int Z2Z_CALL host_set_clipboard_text(const char* utf8_text);
    static int Z2Z_CALL host_show_confirm_dialog(const char* title, const char* message,
                                                 const char* ok_label, const char* cancel_label,
                                                 Z2zConfirmCallback cb, void* user_data);

    void init_host_api();
    void scan_and_load();
    void load_plugin(size_t plugin_index);
    void rollback_runtime_registrations(size_t plugin_index);
    void purge_hotkey_registrations(size_t plugin_index);
    void mark_fault(size_t plugin_index, const char* phase, unsigned long exception_code);
    void dispatch_event(uint32_t event_type);
    void commit_hotkeys(size_t plugin_index);
    int find_plugin_by_id(const char* plugin_id) const;
    int find_panel_local(size_t plugin_index, const char* panel_id) const;
    bool is_disabled_by_settings(const std::string& id) const;
    const char* current_plugin_id() const;

    struct ComponentInstance {
        size_t component_index = 0;
        void* comp_inst = nullptr;
        bool enabled = true;
        bool active = false;
        bool tick_logged = false;
        bool shader_logged = false;
    };
    int component_token_index(int effect_type) const;
    ComponentInstance* ensure_component_instance(uint32_t layer_id, uint64_t instance_id,
                                                 size_t component_index, bool enabled);
    void destroy_component_instance(void* comp_inst, size_t component_index);
    void normalize_layer_effects(Layer& layer) const;

    int source_record_index_for(PluginSource* source) const;
    PluginSourceRuntime* ensure_source_runtime(PluginSource* source);
    void destroy_source_runtime(const std::shared_ptr<PluginSourceRuntime>& rt);
    void source_props_changed(PluginSourceRuntime* rt);

    HWND hwnd_ = nullptr;
    AppSettings* settings_ = nullptr;
    bool initialized_ = false;
    bool safe_mode_ = false;
    bool closing_broadcast_ = false;
    int current_plugin_ = -1;

    Z2zHostApi host_api_{};
    Z2zRuntimeState runtime_{};
    bool have_runtime_ = false;

    std::vector<PluginRecord> plugins_;
    std::vector<MenuRecord> menus_;
    std::vector<PanelRecord> panels_;
    std::vector<EventRecord> events_;
    std::vector<HotkeyActionRecord> hotkeys_;
    int next_hotkey_action_ = kPluginHotkeyActionBase;

    std::vector<ComponentRecord> components_;
    std::vector<SourceRecord> sources_;
    std::unordered_map<const PluginSource*, std::shared_ptr<PluginSourceRuntime>> source_runtimes_;
    std::unordered_map<uint64_t, std::weak_ptr<PluginSourceRuntime>> source_tokens_;
    std::mutex source_token_mutex_;
    uint64_t next_source_token_ = 1;
    std::map<std::pair<uint32_t, uint64_t>, ComponentInstance> component_instances_;
    std::map<uint32_t, float> audio_levels_;
    int next_component_add_type_ = kPluginComponentEffectTypeBase;
    std::chrono::steady_clock::time_point component_clock_start_{};
    std::chrono::steady_clock::time_point component_clock_last_{};
    double component_time_sec_ = 0.0;
    float component_dt_sec_ = 0.0f;
    bool component_clock_started_ = false;

    int stream_request_ = 0;
    int recording_request_ = 0;
    std::vector<std::string> scene_switch_requests_;

    std::string session_rtmp_url_;
    std::string session_rtmp_key_;
    bool has_session_target_ = false;
};

PluginManager& plugin_manager_instance();

// 5.0-B：EffectType::PluginComponent 的通用效果处理器（声明式属性/序列化/缺插件保留）。
const IEffectHandler* plugin_component_effect_handler();

// <exe_dir>\plugins
std::wstring plugins_directory();
// 不影响主流程；不存在时创建。
bool ensure_plugins_directory();

} // namespace z2z
