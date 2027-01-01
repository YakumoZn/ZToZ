/* ZToZ v0.5.0 5.0-C1 pure C custom source sample.
 * Registers color_bars (VIDEO, 640x360) and a tool menu item that exercises
 * update_menu_item + show_confirm_dialog.
 */
#include "../../../src/plugin_api.h"
#include <stdlib.h>

#define COLORBARS_W 640
#define COLORBARS_H 360

static const Z2zPluginInfo k_info = {
    (uint32_t)sizeof(Z2zPluginInfo), Z2Z_PLUGIN_API_VERSION,
    "com.z2z.custom_source", "Custom Source Sample", "1.0.0", "ZToZ",
    "Scrolling color bars custom source + dynamic menu/confirm demo",
    Z2Z_PLUGIN_CAP_CUSTOM_SOURCE | Z2Z_PLUGIN_CAP_MENU_ENTRY
};

#define PROP_FLOAT_DESC(pid, plabel, lo, hi, def, pfmt) \
    { (uint32_t)sizeof(Z2zPropDesc), Z2Z_PLUGIN_API_VERSION, (pid), (plabel), \
      Z2Z_PROP_FLOAT, (float)(lo), (float)(hi), (float)(def), \
      0, 0, 0, {0.0f, 0.0f, 0.0f, 0.0f}, 0, (pfmt), 0, 0 }

static const Z2zPropDesc k_props[] = {
    PROP_FLOAT_DESC("speed", "滚动速度", 0.0f, 4.0f, 1.0f, "%.2f"),
    PROP_FLOAT_DESC("hue", "色调", 0.0f, 360.0f, 0.0f, "%.0f")
};

typedef struct SourceInst {
    void* source_handle;
    uint8_t* pixels;
    float last_hue;
} SourceInst;

static const Z2zHostApi* g_host = 0;
static int g_menu_toggled = 0;

static void hue_rgb(float h, float* r, float* g, float* b) {
    const int sector = (int)(h / 60.0f);
    const float f = h / 60.0f - (float)sector;
    const float q = 1.0f - f;
    switch (sector % 6) {
    case 0: *r = 1.0f; *g = f; *b = 0.0f; break;
    case 1: *r = q; *g = 1.0f; *b = 0.0f; break;
    case 2: *r = 0.0f; *g = 1.0f; *b = f; break;
    case 3: *r = 0.0f; *g = q; *b = 1.0f; break;
    case 4: *r = f; *g = 0.0f; *b = 1.0f; break;
    default: *r = 1.0f; *g = 0.0f; *b = q; break;
    }
}

static void* Z2Z_CALL colorbars_create(void* source_handle, void* user_data) {
    SourceInst* inst = (SourceInst*)malloc(sizeof(SourceInst));
    (void)user_data;
    if (!inst) return 0;
    inst->source_handle = source_handle;
    inst->last_hue = 0.0f;
    inst->pixels = (uint8_t*)malloc((size_t)COLORBARS_W * COLORBARS_H * 4u);
    if (!inst->pixels) {
        free(inst);
        return 0;
    }
    return inst;
}

static void Z2Z_CALL colorbars_destroy(void* source_inst) {
    SourceInst* inst = (SourceInst*)source_inst;
    if (!inst) return;
    free(inst->pixels);
    free(inst);
}

static void Z2Z_CALL colorbars_tick(void* source_inst, const Z2zPropReader* props,
                                    double time_sec, float dt_sec) {
    SourceInst* inst = (SourceInst*)source_inst;
    float speed = 1.0f;
    float hue = 0.0f;
    float palette[6][3];
    int i;
    (void)dt_sec;
    if (!inst || !inst->pixels || !g_host || !g_host->source_submit_video) return;
    if (props && props->get_float) {
        props->get_float(props, "speed", &speed);
        props->get_float(props, "hue", &hue);
    }
    if (speed < 0.0f) speed = 0.0f;
    for (i = 0; i < 6; ++i) {
        float h = hue + (float)i * 60.0f;
        while (h >= 360.0f) h -= 360.0f;
        while (h < 0.0f) h += 360.0f;
        hue_rgb(h, &palette[i][0], &palette[i][1], &palette[i][2]);
    }
    const int offset = (int)((time_sec * (double)speed * 180.0)) % COLORBARS_W;
    for (int y = 0; y < COLORBARS_H; ++y) {
        uint8_t* row = inst->pixels + (size_t)y * COLORBARS_W * 4u;
        for (int x = 0; x < COLORBARS_W; ++x) {
            const int bar = (((x + offset) * 6) / COLORBARS_W) % 6;
            row[x * 4 + 0] = (uint8_t)(palette[bar][2] * 255.0f + 0.5f);
            row[x * 4 + 1] = (uint8_t)(palette[bar][1] * 255.0f + 0.5f);
            row[x * 4 + 2] = (uint8_t)(palette[bar][0] * 255.0f + 0.5f);
            row[x * 4 + 3] = 255u;
        }
    }
    g_host->source_submit_video(inst->source_handle, inst->pixels,
                                COLORBARS_W, COLORBARS_H, COLORBARS_W * 4);
}

static void Z2Z_CALL on_confirm(int confirmed, void* user_data) {
    (void)user_data;
    if (g_host && g_host->log)
        g_host->log(Z2Z_LOG_INFO, "custom_source",
                    confirmed ? "show_confirm_dialog confirmed" : "show_confirm_dialog cancelled");
}

static void Z2Z_CALL on_menu(void* user_data, const char* item_id) {
    (void)user_data;
    (void)item_id;
    if (!g_host) return;
    g_menu_toggled = !g_menu_toggled;
    if (g_host->update_menu_item) {
        g_host->update_menu_item("toggle",
                                 g_menu_toggled ? "彩条测试源：已切换" : "彩条测试源：切换/弹窗",
                                 1);
    }
    if (g_host->show_confirm_dialog) {
        g_host->show_confirm_dialog("彩条测试源", "这是 show_confirm_dialog 宿主验证弹窗。",
                                    "确定", "取消", on_confirm, 0);
    }
}

static const Z2zSourceDesc k_source = {
    (uint32_t)sizeof(Z2zSourceDesc), Z2Z_PLUGIN_API_VERSION,
    "color_bars", "彩条测试源", Z2Z_SOURCE_CAP_VIDEO, COLORBARS_W, COLORBARS_H,
    k_props, (uint32_t)(sizeof(k_props) / sizeof(k_props[0])),
    colorbars_create, colorbars_destroy, 0, colorbars_tick, 0
};

static const Z2zMenuItemDesc k_menu = {
    (uint32_t)sizeof(Z2zMenuItemDesc), Z2Z_PLUGIN_API_VERSION,
    "toggle", "彩条测试源：切换/弹窗", Z2Z_MENU_TOOLS, 0, on_menu, 0
};

Z2Z_PLUGIN_EXPORT const Z2zPluginInfo* Z2Z_CALL z2z_plugin_query(void) {
    return &k_info;
}

Z2Z_PLUGIN_EXPORT int Z2Z_CALL z2z_plugin_init(const Z2zHostApi* host) {
    if (!host || host->struct_size < sizeof(Z2zHostApi) ||
        host->api_version != Z2Z_PLUGIN_API_VERSION)
        return Z2Z_PLUGIN_ERROR;
    if (!host->register_source || !host->source_submit_video ||
        !host->register_menu_item || !host->update_menu_item || !host->show_confirm_dialog)
        return Z2Z_PLUGIN_UNSUPPORTED;
    g_host = host;
    if (host->register_source(&k_source) != Z2Z_PLUGIN_OK) return Z2Z_PLUGIN_ERROR;
    if (host->register_menu_item(&k_menu) != Z2Z_PLUGIN_OK) return Z2Z_PLUGIN_ERROR;
    if (host->log)
        host->log(Z2Z_LOG_INFO, "custom_source",
                  "Custom Source Sample 1.0.0 initialized (color_bars).");
    return Z2Z_PLUGIN_OK;
}

Z2Z_PLUGIN_EXPORT void Z2Z_CALL z2z_plugin_shutdown(void) {
    g_host = 0;
}
