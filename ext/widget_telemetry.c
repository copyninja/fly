#include "fly/module.h"

#include <string.h>

/*
 * Example FLY_MOD_UI compile-time extension.
 * Add `widget_telemetry ext/widget_telemetry.c` to fly.modules and rebuild
 * to surface this interactive native widget inside Cmd+K -> "UI Widget: Telemetry".
 */
static fly_status_t telemetry_render_json(const char *args, void *user_ctx, fly_buf_t *out_json) {
    (void)args;
    (void)user_ctx;
    const char *spec =
        "{"
        "  \"type\":\"card\","
        "  \"title\":\"FLY_MOD_UI Telemetry (compile-time C23 extension)\","
        "  \"children\":["
        "    {\"type\":\"row\",\"children\":["
        "      {\"type\":\"badge\",\"label\":\"ABI v1\",\"tone\":\"accent\"},"
        "      {\"type\":\"badge\",\"label\":\"SQLite WAL + FTS5\",\"tone\":\"green\"},"
        "      {\"type\":\"badge\",\"label\":\"Mbed TLS 3.6.5 LTS\",\"tone\":\"amber\"}"
        "    ]},"
        "    {\"type\":\"sparkline\",\"label\":\"RPC Boot Latency Trend (ms)\",\"values\":[178,142,96,44,18,6.1,4.8,4.39]},"
        "    {\"type\":\"button\",\"id\":\"refresh\",\"label\":\"Refresh Telemetry\",\"action\":\"telemetry_refresh\",\"tone\":\"accent\"}"
        "  ]"
        "}";
    return fly_buf_append(out_json, spec, strlen(spec));
}

static fly_status_t telemetry_init(fly_api_t *api, void **out_state) {
    *out_state = nullptr;
    if (api->register_ui_widget == nullptr) return FLY_OK;
    fly_ui_widget_def_t def = {
        .name = "telemetry",
        .title = "Telemetry",
        .description = "Live fly runtime telemetry card (example FLY_MOD_UI widget)",
        .render_json = telemetry_render_json,
    };
    return api->register_ui_widget(api, &def);
}

static void telemetry_shutdown(fly_api_t *api, void *state) {
    (void)api;
    (void)state;
}

FLY_EXPORT_MODULE(widget_telemetry) = {
    .abi_version = FLY_ABI_VERSION,
    .name = "widget-telemetry",
    .version = "0.1.0",
    .kind_flags = FLY_MOD_UI,
    .priority = 60,
    .description = "Example FLY_MOD_UI compile-time native widget extension",
    .init = telemetry_init,
    .shutdown = telemetry_shutdown,
};
