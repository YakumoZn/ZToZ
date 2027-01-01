/* ZToZ v0.5.0 5.0-A pure C sample plugin.
 * Build with build_sample.bat: MSVC /TC /W4 /utf-8 /MT -> hello_tool.dll.
 * Only depends on ../../../src/plugin_api.h and Windows system libraries.
 */
#include "../../../src/plugin_api.h"

static const Z2zPluginInfo k_info = {
    (uint32_t)sizeof(Z2zPluginInfo), Z2Z_PLUGIN_API_VERSION,
    "com.z2z.hello_tool", "Hello Tool", "1.0.0", "ZToZ",
    "ZToZ 5.0-A pure C sample plugin",
    Z2Z_PLUGIN_CAP_MENU_ENTRY | Z2Z_PLUGIN_CAP_STATE_LISTENER
};

static const Z2zHostApi* g_host = 0;
static char g_input[128] = "hello z2z";
static float g_slider = 0.50f;
static int g_combo = 0;
static int g_checkbox = 1;
static int g_pattern_seed = 0;
static int g_image_ready = 0;
static unsigned char g_image[128 * 128 * 4];
static char g_last_scene[128] = "";

static int cstr_equal(const char* a, const char* b) {
    int i = 0;
    if (!a || !b) return 0;
    while (a[i] && b[i]) {
        if (a[i] != b[i]) return 0;
        ++i;
    }
    return a[i] == b[i];
}

static void copy_cstr(char* dst, size_t cap, const char* src) {
    size_t i = 0;
    if (!dst || cap == 0) return;
    if (!src) {
        dst[0] = 0;
        return;
    }
    while (i + 1 < cap && src[i]) {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = 0;
}

static int finder_module(int x, int y, int ox, int oy) {
    const int lx = x - ox;
    const int ly = y - oy;
    if (lx < 0 || ly < 0 || lx >= 24 || ly >= 24) return 0;
    if (lx < 8 || lx >= 16 || ly < 8 || ly >= 16) return 1; /* black ring */
    if (lx >= 8 && lx < 16 && ly >= 8 && ly < 16) return 3;  /* black center */
    return 2;                                                /* white inner ring */
}

static void generate_test_image(void) {
    int x;
    int y;
    for (y = 0; y < 128; ++y) {
        for (x = 0; x < 128; ++x) {
            unsigned char* px = &g_image[(y * 128 + x) * 4];
            const int finder = finder_module(x, y, 8, 8);
            const int finder2 = finder_module(x, y, 96, 8);
            const int finder3 = finder_module(x, y, 8, 96);
            const int f = finder ? finder : (finder2 ? finder2 : finder3);
            if (f == 1 || f == 3) {
                px[0] = 18; px[1] = 18; px[2] = 24; px[3] = 255;
            } else if (f == 2) {
                px[0] = 245; px[1] = 245; px[2] = 250; px[3] = 255;
            } else {
                const int check = (((x / 8) + (y / 8) + g_pattern_seed) & 1) != 0;
                px[0] = check ? (unsigned char)(40 + g_pattern_seed * 20) : (unsigned char)230;
                px[1] = check ? (unsigned char)190 : (unsigned char)(120 + g_pattern_seed * 30);
                px[2] = check ? (unsigned char)90 : (unsigned char)245;
                px[3] = 255;
            }
        }
    }
    g_image_ready = 1;
}

static void Z2Z_CALL on_event(void* user_data, uint32_t event_type) {
    Z2zRuntimeState state = {0};
    (void)user_data;
    if (event_type != Z2Z_EVENT_SCENE_CHANGED || !g_host || !g_host->get_runtime_state)
        return;
    state.struct_size = (uint32_t)sizeof(Z2zRuntimeState);
    state.api_version = Z2Z_PLUGIN_API_VERSION;
    if (g_host->get_runtime_state(&state) != Z2Z_PLUGIN_OK) return;
    copy_cstr(g_last_scene, sizeof(g_last_scene), state.active_scene);
}

static void Z2Z_CALL on_menu(void* user_data, const char* item_id) {
    (void)user_data;
    if (!g_host || !item_id) return;
    if (cstr_equal(item_id, "tool.open_popup")) {
        if (g_host->open_panel) g_host->open_panel("hello_popup");
    } else if (cstr_equal(item_id, "top.open_panel")) {
        if (g_host->open_panel) g_host->open_panel("hello_panel");
    } else if (cstr_equal(item_id, "top.write_log")) {
        if (g_host->log)
            g_host->log(Z2Z_LOG_INFO, "hello_tool", "Hello from the top-bar plugin menu.");
    }
}

static void Z2Z_CALL render_test_panel(Z2zUiCtx* ui, void* user_data) {
    static const char* const items[] = { "Option A", "Option B", "Option C" };
    (void)user_data;
    if (!g_image_ready) generate_test_image();

    text(ui, "Hello Tool - ZToZ 5.0-A pure C plugin");
    text_colored(ui, Z2Z_RGBA(120, 220, 255, 255),
                 "Declarative UI + D3D11 RGBA image_rgba test");
    separator(ui);

    input_text(ui, "input", "Text input", g_input, sizeof(g_input), 0);
    slider_float(ui, "slider", "Slider", &g_slider, 0.0f, 1.0f, "%.2f");
    combo(ui, "combo", "Combo", &g_combo, items, 3);
    checkbox(ui, "checkbox", "Checkbox", &g_checkbox);

    if (button(ui, "refresh", "Regenerate test image")) {
        g_pattern_seed = (g_pattern_seed + 1) % 3;
        g_image_ready = 0;
        generate_test_image();
    }
    same_line(ui);
    text_colored(ui, Z2Z_RGBA(255, 220, 120, 255), "128x128 RGBA");

    separator(ui);
    text(ui, "Dynamic 128x128 RGBA checker / QR-style test image:");
    image_rgba(ui, "hello_test_qr", g_image, 128, 128, 160.0f, 160.0f);

    separator(ui);
    text(ui, "Last SCENE_CHANGED scene:");
    same_line(ui);
    text_colored(ui, Z2Z_RGBA(130, 255, 160, 255),
                 g_last_scene[0] ? g_last_scene : "(none yet)");
}

static void Z2Z_CALL render_popup_panel(Z2zUiCtx* ui, void* user_data) {
    (void)user_data;
    text(ui, "This floating popup was opened from the Tools menu.");
    text_colored(ui, Z2Z_RGBA(255, 200, 100, 255),
                 "Hello Tool remains a pure-C plugin with no private DLLs.");
    separator(ui);
    input_text(ui, "popup_note", "Note", g_input, sizeof(g_input), 0);
    if (button(ui, "close_popup", "Close popup")) {
        if (g_host && g_host->close_panel) g_host->close_panel("hello_popup");
    }
}

static const Z2zMenuItemDesc k_tool_item = {
    (uint32_t)sizeof(Z2zMenuItemDesc), Z2Z_PLUGIN_API_VERSION,
    "tool.open_popup", "打开测试弹窗", Z2Z_MENU_TOOLS, 0,
    on_menu, 0
};
static const Z2zMenuItemDesc k_top_open = {
    (uint32_t)sizeof(Z2zMenuItemDesc), Z2Z_PLUGIN_API_VERSION,
    "top.open_panel", "打开测试面板", Z2Z_MENU_TOP_BAR, 0,
    on_menu, 0
};
static const Z2zMenuItemDesc k_top_separator = {
    (uint32_t)sizeof(Z2zMenuItemDesc), Z2Z_PLUGIN_API_VERSION,
    "top.separator", 0, Z2Z_MENU_TOP_BAR, Z2Z_MENU_ITEM_SEPARATOR,
    0, 0
};
static const Z2zMenuItemDesc k_top_log = {
    (uint32_t)sizeof(Z2zMenuItemDesc), Z2Z_PLUGIN_API_VERSION,
    "top.write_log", "写入一条测试日志", Z2Z_MENU_TOP_BAR, 0,
    on_menu, 0
};
static const Z2zPanelDesc k_panel = {
    (uint32_t)sizeof(Z2zPanelDesc), Z2Z_PLUGIN_API_VERSION,
    "hello_panel", "Hello Tool Test Panel", Z2Z_PANEL_FLAG_DOCKABLE,
    420.0f, 500.0f, render_test_panel, 0
};
static const Z2zPanelDesc k_popup = {
    (uint32_t)sizeof(Z2zPanelDesc), Z2Z_PLUGIN_API_VERSION,
    "hello_popup", "Hello Tool Popup", Z2Z_PANEL_FLAG_POPUP,
    380.0f, 180.0f, render_popup_panel, 0
};

Z2Z_PLUGIN_EXPORT const Z2zPluginInfo* Z2Z_CALL z2z_plugin_query(void) {
    return &k_info;
}

Z2Z_PLUGIN_EXPORT int Z2Z_CALL z2z_plugin_init(const Z2zHostApi* host) {
    if (!host || host->struct_size < sizeof(Z2zHostApi) ||
        host->api_version != Z2Z_PLUGIN_API_VERSION)
        return Z2Z_PLUGIN_ERROR;
    if (!host->register_menu_item || !host->register_panel ||
        !host->register_event_listener || !host->open_panel ||
        !host->close_panel || !host->get_runtime_state || !host->log)
        return Z2Z_PLUGIN_UNSUPPORTED;

    g_host = host;
    if (host->register_menu_item(&k_tool_item) != Z2Z_PLUGIN_OK) return Z2Z_PLUGIN_ERROR;
    if (host->register_menu_item(&k_top_open) != Z2Z_PLUGIN_OK) return Z2Z_PLUGIN_ERROR;
    if (host->register_menu_item(&k_top_separator) != Z2Z_PLUGIN_OK) return Z2Z_PLUGIN_ERROR;
    if (host->register_menu_item(&k_top_log) != Z2Z_PLUGIN_OK) return Z2Z_PLUGIN_ERROR;
    if (host->register_panel(&k_panel) != Z2Z_PLUGIN_OK) return Z2Z_PLUGIN_ERROR;
    if (host->register_panel(&k_popup) != Z2Z_PLUGIN_OK) return Z2Z_PLUGIN_ERROR;
    if (host->register_event_listener(Z2Z_EVENT_SCENE_CHANGED, on_event, 0) != Z2Z_PLUGIN_OK)
        return Z2Z_PLUGIN_ERROR;

    host->log(Z2Z_LOG_INFO, "hello_tool", "Hello Tool 1.0.0 initialized.");
    return Z2Z_PLUGIN_OK;
}

Z2Z_PLUGIN_EXPORT void Z2Z_CALL z2z_plugin_shutdown(void) {
    if (g_host && g_host->log)
        g_host->log(Z2Z_LOG_INFO, "hello_tool", "Hello Tool shutdown.");
    g_host = 0;
}
