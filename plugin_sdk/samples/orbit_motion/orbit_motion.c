/* ZToZ v0.5.0 5.0-B pure C component sample.
 * Build with build_sample.bat: MSVC /TC /W4 /utf-8 /MT /LD -> orbit_motion.dll.
 * Registers:
 *   - orbit_pulse (BEHAVIOR): runtime 3D float/rotation/scale overlay.
 *   - scanline_tint (VISUAL): managed HLSL pixel function body.
 */
#include "../../../src/plugin_api.h"

static const Z2zPluginInfo k_info = {
    (uint32_t)sizeof(Z2zPluginInfo), Z2Z_PLUGIN_API_VERSION,
    "com.z2z.orbit_motion", "Orbit Motion", "1.0.0", "ZToZ",
    "Runtime 3D motion + managed HLSL scanline sample",
    0
};

static const Z2zHostApi* g_host = 0;
static int g_tick_logged = 0;

#define PROP_FLOAT_DESC(pid, plabel, lo, hi, def, pfmt) \
    { (uint32_t)sizeof(Z2zPropDesc), Z2Z_PLUGIN_API_VERSION, (pid), (plabel), \
      Z2Z_PROP_FLOAT, (float)(lo), (float)(hi), (float)(def), \
      0, 0, 0, {0.0f, 0.0f, 0.0f, 0.0f}, 0, (pfmt), 0, 0 }
#define PROP_BOOL_DESC(pid, plabel, def) \
    { (uint32_t)sizeof(Z2zPropDesc), Z2Z_PLUGIN_API_VERSION, (pid), (plabel), \
      Z2Z_PROP_BOOL, 0.0f, 0.0f, 0.0f, 0, 0, (def), {0.0f, 0.0f, 0.0f, 0.0f}, 0, 0, 0, 0 }
#define PROP_COLOR4_DESC(pid, plabel, r, g, b, a) \
    { (uint32_t)sizeof(Z2zPropDesc), Z2Z_PLUGIN_API_VERSION, (pid), (plabel), \
      Z2Z_PROP_COLOR4, 0.0f, 0.0f, 0.0f, 0, 0, 0, {(r), (g), (b), (a)}, 0, 0, 0, 0 }

static const Z2zPropDesc k_orbit_props[] = {
    PROP_FLOAT_DESC("speed", "速度", 0.05f, 4.0f, 1.0f, "%.2f"),
    PROP_FLOAT_DESC("amplitude", "振幅", 0.0f, 5.0f, 0.5f, "%.2f"),
    PROP_FLOAT_DESC("yaw_speed", "Y 轴自转速度", -360.0f, 360.0f, 30.0f, "%.1f"),
    PROP_FLOAT_DESC("audio_gain", "音频律动强度", 0.0f, 2.0f, 1.0f, "%.2f"),
    PROP_BOOL_DESC("reverse", "反向", 0)
};

static const Z2zPropDesc k_scan_props[] = {
    PROP_COLOR4_DESC("tint", "扫描线颜色", 0.40f, 1.00f, 0.60f, 1.00f),
    PROP_FLOAT_DESC("intensity", "强度", 0.0f, 1.0f, 0.35f, "%.2f"),
    PROP_FLOAT_DESC("density", "密度", 1.0f, 200.0f, 32.0f, "%.1f")
};

static float sin_approx(float x) {
    const float two_pi = 6.28318530718f;
    const float pi = 3.14159265359f;
    const float k = (float)(int)(x / two_pi);
    x -= k * two_pi;
    if (x > pi) x -= two_pi;
    if (x < -pi) x += two_pi;
    const float x2 = x * x;
    return x * (1.0f - x2 * (0.16666667f - x2 * (0.0083333338f - x2 * 0.0001984127f)));
}

static void Z2Z_CALL orbit_on_tick(void* comp_inst, const Z2zPropReader* props,
                                   Z2zLayerRuntimeTransform* rt) {
    float speed = 1.0f;
    float amplitude = 0.5f;
    float yaw_speed = 30.0f;
    float audio_gain = 1.0f;
    int reverse = 0;
    (void)comp_inst;
    if (!rt) return;
    if (props) {
        if (props->get_float) {
            props->get_float(props, "speed", &speed);
            props->get_float(props, "amplitude", &amplitude);
            props->get_float(props, "yaw_speed", &yaw_speed);
            props->get_float(props, "audio_gain", &audio_gain);
        }
        if (props->get_bool) props->get_bool(props, "reverse", &reverse);
    }
    const float t = (float)rt->time_sec;
    const float dir = reverse ? -1.0f : 1.0f;
    const float wobble = sin_approx(t * speed * 6.28318530718f) * amplitude * dir;
    rt->pos_3d[1] += wobble;
    rt->rot_3d_deg[1] += yaw_speed * t * dir;
    const float pulse = 1.0f + rt->audio_level * audio_gain * 0.12f;
    rt->scale_3d[0] *= pulse;
    rt->scale_3d[1] *= pulse;
    rt->scale_3d[2] *= pulse;

    if (!g_tick_logged) {
        g_tick_logged = 1;
        if (g_host && g_host->log)
            g_host->log(Z2Z_LOG_INFO, "orbit_motion",
                        "orbit_pulse on_tick running (base layer transform untouched)");
    }
}

static void Z2Z_CALL scanline_prepare(void* comp_inst, const Z2zPropReader* props,
                                      const Z2zLayerRuntimeTransform* rt, float out_params[16]) {
    float tint[4] = { 0.40f, 1.00f, 0.60f, 1.00f };
    float intensity = 0.35f;
    float density = 32.0f;
    int i;
    (void)comp_inst;
    (void)rt;
    for (i = 0; i < 16; ++i) out_params[i] = 0.0f;
    if (props) {
        if (props->get_color4) props->get_color4(props, "tint", tint);
        if (props->get_float) {
            props->get_float(props, "intensity", &intensity);
            props->get_float(props, "density", &density);
        }
    }
    out_params[0] = tint[0];
    out_params[1] = tint[1];
    out_params[2] = tint[2];
    out_params[3] = tint[3];
    out_params[4] = intensity;
    out_params[5] = density;
}

static const char kScanlineHLSL[] =
    "float4 z2z_plugin_ps(float2 uv, float4 src, float2 tex_size, float time_sec,\n"
    "                     float4 p0, float4 p1, float4 p2, float4 p3) {\n"
    "    float intensity = saturate(p1.x);\n"
    "    float density = max(p1.y, 0.001);\n"
    "    float scanline = 0.5 + 0.5 * sin(uv.y * tex_size.y * density + time_sec * 4.0);\n"
    "    float3 tinted = lerp(src.rgb, src.rgb * p0.rgb, intensity);\n"
    "    tinted *= 1.0 - 0.35 * intensity * scanline;\n"
    "    return float4(tinted, src.a);\n"
    "}\n";

static const Z2zComponentDesc k_components[] = {
    {
        (uint32_t)sizeof(Z2zComponentDesc), Z2Z_PLUGIN_API_VERSION,
        "orbit_pulse", "3D 悬浮与旋转", Z2Z_COMPONENT_CATEGORY_BEHAVIOR,
        k_orbit_props, (uint32_t)(sizeof(k_orbit_props) / sizeof(k_orbit_props[0])),
        0, 0, 0, orbit_on_tick, 0, 0, 0, 0
    },
    {
        (uint32_t)sizeof(Z2zComponentDesc), Z2Z_PLUGIN_API_VERSION,
        "scanline_tint", "扫描线着色", Z2Z_COMPONENT_CATEGORY_VISUAL,
        k_scan_props, (uint32_t)(sizeof(k_scan_props) / sizeof(k_scan_props[0])),
        0, 0, 0, 0, 0, kScanlineHLSL, scanline_prepare, 0
    }
};

Z2Z_PLUGIN_EXPORT const Z2zPluginInfo* Z2Z_CALL z2z_plugin_query(void) {
    return &k_info;
}

Z2Z_PLUGIN_EXPORT int Z2Z_CALL z2z_plugin_init(const Z2zHostApi* host) {
    unsigned i;
    if (!host || host->struct_size < sizeof(Z2zHostApi) ||
        host->api_version != Z2Z_PLUGIN_API_VERSION)
        return Z2Z_PLUGIN_ERROR;
    if (!host->register_component) return Z2Z_PLUGIN_UNSUPPORTED;
    g_host = host;
    for (i = 0; i < (unsigned)(sizeof(k_components) / sizeof(k_components[0])); ++i) {
        if (host->register_component(&k_components[i]) != Z2Z_PLUGIN_OK)
            return Z2Z_PLUGIN_ERROR;
    }
    if (host->log)
        host->log(Z2Z_LOG_INFO, "orbit_motion",
                  "Orbit Motion 1.0.0 initialized (2 components).");
    return Z2Z_PLUGIN_OK;
}

Z2Z_PLUGIN_EXPORT void Z2Z_CALL z2z_plugin_shutdown(void) {
    g_host = 0;
}
