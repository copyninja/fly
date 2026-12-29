#include "gui_internal.h"
#include "gui_syntax.h"
#include "gui_tour.h"
#include "gui_usage.h"

#include <stdio.h>
#include <time.h>

bool gui_xray_load_turn(gui_app_t *app, size_t rev_idx, fly_trace_turn_t *out, size_t *out_total, bool *out_from_db) {
    if (out) memset(out, 0, sizeof(*out));
    if (out_total) *out_total = 0;
    if (out_from_db) *out_from_db = false;
    if (!app) return false;

    if (app->remote_conn != nullptr) {
        if (app->rem_xray_cache == nullptr ||
            strcmp(app->rem_xray_sid, app->remote_state.session_id) != 0 ||
            app->rem_xray_idx != app->xray_turn_idx) {
            fly_trace_turn_record_t *recs = nullptr;
            size_t rcnt = 0;
            if (fly_remote_trace_list(app->remote_conn, app->remote_state.session_id, 40u, &recs, &rcnt, nullptr, 0)) {
                app->rem_xray_total = rcnt;
                size_t want = (rcnt > 0 && app->xray_turn_idx >= rcnt) ? (rcnt - 1u) : app->xray_turn_idx;
                if (!app->rem_xray_cache) app->rem_xray_cache = calloc(1, sizeof(*app->rem_xray_cache));
                if (app->rem_xray_cache) {
                    fly_trace_turn_free(app->rem_xray_cache);
                    memset(app->rem_xray_cache, 0, sizeof(*app->rem_xray_cache));
                    if (rcnt > 0 && !fly_remote_trace_get(app->remote_conn, recs[want].id, app->rem_xray_cache, nullptr, 0)) {
                        app->rem_xray_total = 0;
                    }
                }
                snprintf(app->rem_xray_sid, sizeof(app->rem_xray_sid), "%s", app->remote_state.session_id);
                app->rem_xray_idx = want;
            }
            free(recs);
        }
        if (out_total) *out_total = app->rem_xray_total;
        if (out && app->rem_xray_cache && app->rem_xray_cache->db_id > 0 &&
            app->rem_xray_total > 0 && rev_idx < app->rem_xray_total) {
            *out = *app->rem_xray_cache;
            for (size_t i = 0; i < out->span_count; i++) {
                if (app->rem_xray_cache->spans[i].payload) {
                    out->spans[i].payload = strdup(app->rem_xray_cache->spans[i].payload);
                }
            }
            if (out_from_db) *out_from_db = true;
            return true;
        }
        return false;
    }

    if (app->rt && app->rt->store && !app->rt->opts.no_session && app->rt->session.id[0]) {
        bool has_active = false;
        fly_trace_turn_t *active = calloc(1, sizeof(*active));
        if (active && fly_trace_snapshot_session_active(app->rt->session.id, active)) {
            has_active = true;
        }
        fly_trace_turn_record_t *recs = nullptr;
        size_t db_cnt = 0;
        (void)fly_store_trace_list(app->rt->store, app->rt->session.id, 100u, &recs, &db_cnt);
        size_t total = (has_active ? 1u : 0u) + db_cnt;
        if (total > 0) {
            if (out_total) *out_total = total;
            bool ok = false;
            if (out && rev_idx < total) {
                if (has_active && rev_idx == 0) {
                    *out = *active;
                    active->span_count = 0;
                    if (out_from_db) *out_from_db = false;
                    ok = true;
                } else {
                    size_t db_idx = rev_idx - (has_active ? 1u : 0u);
                    if (db_idx < db_cnt && fly_store_trace_load(app->rt->store, recs[db_idx].id, out) == FLY_OK) {
                        if (out_from_db) *out_from_db = true;
                        ok = true;
                    }
                }
            }
            free(recs);
            if (active) { fly_trace_turn_free(active); free(active); }
            return ok;
        }
        free(recs);
        if (active) { fly_trace_turn_free(active); free(active); }
    }

    size_t mem_cnt = fly_trace_turn_count();
    if (out_total) *out_total = mem_cnt;
    if (out && rev_idx < mem_cnt) {
        return fly_trace_snapshot_turn(rev_idx, out);
    }
    return false;
}

void gui_draw_drawer_panel(gui_app_t *app, const gui_theme_t *th, float body_h) {
    const Clay_Color bg = th->bg, sidebar_bg = th->sidebar_bg, card = th->card, card_hi = th->card_hi;
    const Clay_Color err_bg = th->err_bg, border = th->border, accent = th->accent, accent_bg = th->accent_bg;
    const Clay_Color green = th->green, amber = th->amber, red = th->red, text_hi = th->text_hi, text_dim = th->text_dim;
    (void)bg; (void)sidebar_bg; (void)card; (void)card_hi; (void)err_bg; (void)border;
    (void)accent; (void)accent_bg; (void)green; (void)amber; (void)red; (void)text_hi; (void)text_dim;
            /* --- G4: Pinned Split Artifact Drawer (+ Interactive Tour Panel) --- */
            if (app->show_drawer) {
                float eff_w = 0.0f;
                gui_effective_panel_widths(app, nullptr, &eff_w, nullptr);
                float d_inner_w = (eff_w > 60.0f) ? (eff_w - 24.0f) : 220.0f;
                CLAY({
                    .id = CLAY_ID("ArtifactDrawer"),
                    .layout = {
                        .layoutDirection = CLAY_TOP_TO_BOTTOM,
                        .sizing = { CLAY_SIZING_FIXED(eff_w), CLAY_SIZING_FIXED(body_h) },
                        .padding = { 8, 8, 6, 6 },
                        .childGap = 6,
                    },
                    .backgroundColor = sidebar_bg,
                    .clip = { .horizontal = true, .vertical = true, .childOffset = Clay_GetScrollOffset() },
                }) {
                    if (app->drawer_mode == 7) {
                        /* --- X-ray turn trace inspector (order: B Decisions -> C Wire -> A Perf/Cost) --- */
                        size_t tcnt = 0;
                        bool from_db = false;
                        fly_trace_turn_t *tr = calloc(1, sizeof(*tr));
                        bool loaded = tr && gui_xray_load_turn(app, app->xray_turn_idx, tr, &tcnt, &from_db);
                        if (!loaded && tcnt > 0 && app->xray_turn_idx >= tcnt) {
                            app->xray_turn_idx = tcnt - 1u;
                            loaded = tr && gui_xray_load_turn(app, app->xray_turn_idx, tr, &tcnt, &from_db);
                        }
                        bool wire_on = fly_trace_capture_wire();
                        CLAY({
                            .layout = {
                                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                .childGap = 6,
                            },
                        }) {
                            CLAY_TEXT(CLAY_STRING("X-ray"),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 18, .textColor = text_hi }));
                            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                            CLAY({
                                .id = CLAY_ID("XrayModeBtn"),
                                .layout = { .padding = { 8, 8, 4, 4 } },
                                .backgroundColor = wire_on ? accent_bg : (Clay_Hovered() ? card_hi : card),
                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) {
                                CLAY_TEXT(str_arena_cstr(&app->sarena, wire_on ? "Full wire" : "Meta only"),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = wire_on ? accent : text_dim }));
                            }
                            CLAY({
                                .id = CLAY_ID("XrayCopyBtn"),
                                .layout = { .padding = { 8, 8, 4, 4 } },
                                .backgroundColor = Clay_Hovered() ? card_hi : card,
                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) {
                                CLAY_TEXT(CLAY_STRING("Copy"),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = accent }));
                            }
                            CLAY({
                                .id = CLAY_ID("XrayCloseBtn"),
                                .layout = { .padding = { 8, 8, 4, 4 } },
                                .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) {
                                emit_ui_icon(app, FLY_ICON_CLOSE, 12.0f, text_dim);
                            }
                        }
                        if (!loaded) {
                            free(tr);
                            CLAY({ .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .padding = { 8, 8, 12, 12 }, .childGap = 6 } }) {
                                CLAY_TEXT(CLAY_STRING("No turns captured yet."),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 13, .textColor = text_hi }));
                                const char *hint = "Send a prompt to inspect decisions & safety, wire payloads (opt-in via Full wire / /xray full), and timings/cost.";
                                emit_wrapped_text(app, hint, strlen(hint), FLY_FONT_UI, 12, d_inner_w - 16.0f, text_dim);
                            }
                        } else {
                            /* Turn selector row */
                            if (tcnt > 1) {
                                CLAY({
                                    .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 6, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                                }) {
                                    CLAY({
                                        .id = CLAY_ID("XrayPrevBtn"),
                                        .layout = { .padding = { 8, 8, 3, 3 } },
                                        .backgroundColor = Clay_Hovered() ? card_hi : card,
                                        .cornerRadius = CLAY_CORNER_RADIUS(5),
                                    }) {
                                        CLAY_TEXT(CLAY_STRING("< Older"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = text_dim }));
                                    }
                                    char nav[48];
                                    snprintf(nav, sizeof(nav), "Turn #%llu (%zu/%zu)", (unsigned long long)tr->seq, app->xray_turn_idx + 1u, tcnt);
                                    CLAY_TEXT(str_arena_cstr(&app->sarena, nav),
                                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = text_hi }));
                                    CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                                    CLAY({
                                        .id = CLAY_ID("XrayNextBtn"),
                                        .layout = { .padding = { 8, 8, 3, 3 } },
                                        .backgroundColor = Clay_Hovered() ? card_hi : card,
                                        .cornerRadius = CLAY_CORNER_RADIUS(5),
                                    }) {
                                        CLAY_TEXT(CLAY_STRING("Newer >"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = text_dim }));
                                    }
                                }
                            }
                            uint64_t end_us = tr->active ? fly_trace_now_us() : tr->end_us;
                            uint64_t wall_us = end_us > tr->start_us ? end_us - tr->start_us : 0;
                            fly_usage_t tot_u = {};
                            uint64_t dec_us = 0, wire_us = 0;
                            size_t cnt_b = 0, cnt_c = 0, cnt_a = 0, blocked_n = 0;
                            for (size_t i = 0; i < tr->span_count; i++) {
                                const fly_trace_span_t *sp = &tr->spans[i];
                                uint64_t dur = sp->end_us > sp->start_us ? sp->end_us - sp->start_us : 0;
                                if (sp->cat == FLY_TRACE_CAT_DECISION) { cnt_b++; dec_us += dur; if (sp->status == FLY_TRACE_BLOCKED) blocked_n++; }
                                else if (sp->cat == FLY_TRACE_CAT_WIRE) { cnt_c++; wire_us += dur; }
                                else { cnt_a++; }
                                tot_u.input += sp->in_tok;
                                tot_u.output += sp->out_tok;
                                tot_u.cache_read += sp->cache_read;
                                tot_u.cache_write += sp->cache_write;
                            }
                            double est_cost = tr->cost_total;
                            bool has_cost = est_cost > 0.0 || fly_usage_cost(tr->model, &tot_u, &est_cost);
                            char sum_line[224];
                            if (has_cost) {
                                snprintf(sum_line, sizeof(sum_line), "%s · %s · %.0f ms · $%.4f",
                                         tr->model[0] ? tr->model : "model",
                                         tr->active ? "live" : (from_db ? "saved" : "done"),
                                         (double)wall_us / 1000.0, est_cost);
                            } else {
                                snprintf(sum_line, sizeof(sum_line), "%s · %s · %.0f ms",
                                         tr->model[0] ? tr->model : "model",
                                         tr->active ? "live" : (from_db ? "saved" : "done"),
                                         (double)wall_us / 1000.0);
                            }
                            CLAY({
                                .layout = {
                                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                    .padding = { 10, 10, 8, 8 },
                                    .childGap = 6,
                                },
                                .backgroundColor = card,
                                .cornerRadius = CLAY_CORNER_RADIUS(8),
                            }) {
                                CLAY_TEXT(str_arena_cstr(&app->sarena, sum_line),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = text_hi }));
                                /* Compact waterfall bar strip (decisions / wire / other) */
                                uint64_t denom = wall_us > 0 ? wall_us : 1u;
                                uint64_t b_w = dec_us > denom ? denom : dec_us;
                                uint64_t c_w = wire_us > denom - b_w ? denom - b_w : wire_us;
                                float bar_total = d_inner_w - 20.0f;
                                if (bar_total < 80.0f) bar_total = 80.0f;
                                float wb = (float)((double)b_w / (double)denom) * bar_total;
                                float wc = (float)((double)c_w / (double)denom) * bar_total;
                                float wr = bar_total - wb - wc;
                                if (wr < 0.0f) wr = 0.0f;
                                CLAY({
                                    .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .sizing = { CLAY_SIZING_FIXED(bar_total), CLAY_SIZING_FIXED(8) } },
                                    .cornerRadius = CLAY_CORNER_RADIUS(4),
                                    .backgroundColor = bg,
                                }) {
                                    if (wb >= 1.0f) CLAY({ .layout = { .sizing = { CLAY_SIZING_FIXED(wb), CLAY_SIZING_FIXED(8) } }, .backgroundColor = amber }) {}
                                    if (wc >= 1.0f) CLAY({ .layout = { .sizing = { CLAY_SIZING_FIXED(wc), CLAY_SIZING_FIXED(8) } }, .backgroundColor = accent }) {}
                                    if (wr >= 1.0f) CLAY({ .layout = { .sizing = { CLAY_SIZING_FIXED(wr), CLAY_SIZING_FIXED(8) } }, .backgroundColor = green }) {}
                                }
                                char leg[192];
                                if (tr->prompt_hash[0]) {
                                    snprintf(leg, sizeof(leg), "TTFT %.0f ms · Dec %.0f ms%s · Wire %.0f ms · prompt %.8s",
                                             (double)tr->ttft_us / 1000.0, (double)dec_us / 1000.0,
                                             blocked_n > 0 ? " (blocked)" : "", (double)wire_us / 1000.0,
                                             tr->prompt_hash);
                                } else {
                                    snprintf(leg, sizeof(leg), "TTFT %.0f ms · Decisions %.0f ms%s · Wire %.0f ms",
                                             (double)tr->ttft_us / 1000.0, (double)dec_us / 1000.0,
                                             blocked_n > 0 ? " (blocked)" : "", (double)wire_us / 1000.0);
                                }
                                CLAY_TEXT(str_arena_cstr(&app->sarena, leg),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = text_dim }));
                                if (tr->dropped_spans > 0) {
                                    char drop_msg[64];
                                    snprintf(drop_msg, sizeof(drop_msg), "Warning: %u spans dropped (> %zu cap)",
                                             tr->dropped_spans, FLY_TRACE_SPAN_CAP);
                                    CLAY_TEXT(str_arena_cstr(&app->sarena, drop_msg),
                                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = amber }));
                                }
                            }

                            /* Section order: B (Decisions & Safety), C (Wire Payloads), A (Performance & Cost) */
                            static const char *const k_sec_lbl[3] = { "1. Decisions & Safety", "2. Wire Payloads", "3. Performance & Cost" };
                            static const fly_trace_cat_t k_sec_cat[3] = { FLY_TRACE_CAT_DECISION, FLY_TRACE_CAT_WIRE, FLY_TRACE_CAT_PERF };
                            size_t sec_cnt[3] = { cnt_b, cnt_c, cnt_a };
                            uint8_t mask = app->xray_sections ? app->xray_sections : 0x01u;
                            for (int sec = 0; sec < 3; sec++) {
                                bool open = (mask & (1u << sec)) != 0;
                                char hdr[64];
                                snprintf(hdr, sizeof(hdr), "%s %s (%zu)", open ? "▾" : "▸", k_sec_lbl[sec], sec_cnt[sec]);
                                CLAY({
                                    .id = CLAY_IDI("XraySec", (uint32_t)sec),
                                    .layout = {
                                        .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                        .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                        .padding = { 8, 8, 6, 6 },
                                        .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                    },
                                    .backgroundColor = Clay_Hovered() ? card_hi : card,
                                    .cornerRadius = CLAY_CORNER_RADIUS(6),
                                }) {
                                    CLAY_TEXT(str_arena_cstr(&app->sarena, hdr),
                                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 12, .textColor = open ? text_hi : text_dim }));
                                }
                                if (!open) continue;
                                if (sec == 1 && !tr->wire_captured && sec_cnt[1] > 0) {
                                    CLAY({ .layout = { .padding = { 8, 8, 2, 2 } } }) {
                                        CLAY_TEXT(CLAY_STRING("Metadata only — click 'Full wire' or run /xray full for redacted request JSON."),
                                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 11, .textColor = text_dim }));
                                    }
                                }
                                if (sec == 2) {
                                    uint64_t max_prompt = 0;
                                    for (size_t i = 0; i < tr->span_count; i++) {
                                        const fly_trace_span_t *sp = &tr->spans[i];
                                        if (sp->cat != FLY_TRACE_CAT_PERF) continue;
                                        uint64_t pt = sp->in_tok + sp->cache_read + sp->cache_write;
                                        if (pt > max_prompt) max_prompt = pt;
                                    }
                                    uint64_t cliff = 0;
                                    double cmult = 1.0;
                                    bool crossed = false;
                                    bool show_cliff = fly_usage_cliff(tr->model, max_prompt, &cliff, &cmult, &crossed);
                                    char psum[192];
                                    snprintf(psum, sizeof(psum), "Total: in=%llu · cache_read=%llu · cache_write=%llu · out=%llu%s",
                                             (unsigned long long)tot_u.input, (unsigned long long)tot_u.cache_read,
                                             (unsigned long long)tot_u.cache_write, (unsigned long long)tot_u.output,
                                             has_cost ? "" : " (no price known)");
                                    CLAY({
                                        .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 8, 8, 4, 4 }, .childGap = 3 },
                                    }) {
                                        emit_wrapped_text(app, str_arena_cstr(&app->sarena, psum).chars, strlen(psum), FLY_FONT_MONO, 11, d_inner_w - 16.0f, text_hi);
                                        if (show_cliff) {
                                            char cmsg[128];
                                            snprintf(cmsg, sizeof(cmsg), crossed
                                                     ? "Pricing cliff crossed: %llu > %llu tok (~%.0fx tier)"
                                                     : "Approaching pricing cliff: %llu / %llu tok (~%.0fx above)",
                                                     (unsigned long long)max_prompt, (unsigned long long)cliff, cmult);
                                            CLAY_TEXT(str_arena_cstr(&app->sarena, cmsg),
                                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = crossed ? red : amber }));
                                        }
                                    }
                                }
                                for (size_t i = 0; i < tr->span_count; i++) {
                                    const fly_trace_span_t *sp = &tr->spans[i];
                                    if (sp->cat != k_sec_cat[sec]) continue;
                                    uint64_t dur_us = sp->end_us > sp->start_us ? sp->end_us - sp->start_us : 0;
                                    Clay_Color scol = sp->status == FLY_TRACE_BLOCKED ? red : sp->status == FLY_TRACE_WARN ? amber : green;
                                    bool expanded = (app->xray_open_span == (int)i);
                                    char row_hdr[96];
                                    if (dur_us >= 1000u) snprintf(row_hdr, sizeof(row_hdr), "%s · %.1f ms", sp->title, (double)dur_us / 1000.0);
                                    else snprintf(row_hdr, sizeof(row_hdr), "%s", sp->title);
                                    CLAY({
                                        .id = CLAY_IDI("XraySpan", (uint32_t)i),
                                        .layout = {
                                            .layoutDirection = CLAY_TOP_TO_BOTTOM,
                                            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                            .padding = { 8, 8, 5, 5 },
                                            .childGap = 3,
                                        },
                                        .backgroundColor = Clay_Hovered() ? card_hi : bg,
                                        .cornerRadius = CLAY_CORNER_RADIUS(6),
                                        .border = { .color = sp->status == FLY_TRACE_BLOCKED ? red : border, .width = { 1, 1, 1, 1, 0 } },
                                    }) {
                                        CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 6, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } } }) {
                                            CLAY({ .layout = { .sizing = { CLAY_SIZING_FIXED(6), CLAY_SIZING_FIXED(6) } }, .backgroundColor = scol, .cornerRadius = CLAY_CORNER_RADIUS(3) }) {}
                                            CLAY_TEXT(str_arena_cstr(&app->sarena, row_hdr),
                                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = text_hi }));
                                            if (sp->payload) {
                                                CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                                                CLAY_TEXT(str_arena_cstr(&app->sarena, expanded ? "hide JSON" : "view JSON"),
                                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = accent }));
                                            }
                                        }
                                        if (sp->detail[0]) {
                                            Clay_String ds = str_arena_cstr(&app->sarena, sp->detail);
                                            emit_wrapped_text(app, ds.chars, (size_t)ds.length, FLY_FONT_MONO, 11, d_inner_w - 20.0f, text_dim);
                                        }
                                        if (expanded && sp->payload) {
                                            size_t pl = strlen(sp->payload);
                                            if (pl > 2400u) pl = 2400u;
                                            Clay_String ps = str_arena_put(&app->sarena, sp->payload, pl);
                                            emit_wrapped_text(app, ps.chars, (size_t)ps.length, FLY_FONT_MONO, 10, d_inner_w - 20.0f, text_hi);
                                            if (sp->payload_truncated || strlen(sp->payload) > 2400u) {
                                                CLAY_TEXT(CLAY_STRING("[payload preview truncated]"),
                                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = amber }));
                                            }
                                        }
                                    }
                                }
                            }
                            fly_trace_turn_free(tr);
                            free(tr);
                        }
                    } else if (app->drawer_mode == 4) {
                        /* --- Debug Logs slide-out panel (newest first) --- */
                        fly_log_entry_t logs[FLY_LOG_RING_CAP];
                        size_t lcnt = fly_log_snapshot(logs, FLY_LOG_RING_CAP);
                        size_t shown = 0;
                        CLAY({
                            .layout = {
                                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                .childGap = 6,
                            },
                        }) {
                            CLAY_TEXT(CLAY_STRING("Debug Logs"),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 18, .textColor = text_hi }));
                            char cb[24];
                            snprintf(cb, sizeof(cb), "(%zu)", lcnt);
                            CLAY_TEXT(str_arena_cstr(&app->sarena, cb),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                            CLAY({
                                .id = CLAY_ID("LogCopyBtn"),
                                .layout = { .padding = { 8, 8, 4, 4 } },
                                .backgroundColor = Clay_Hovered() ? card_hi : card,
                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) {
                                CLAY_TEXT(CLAY_STRING("Copy"),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = accent }));
                            }
                            CLAY({
                                .id = CLAY_ID("LogClearBtn"),
                                .layout = { .padding = { 8, 8, 4, 4 } },
                                .backgroundColor = Clay_Hovered() ? err_bg : card,
                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) {
                                CLAY_TEXT(CLAY_STRING("Clear"),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = red }));
                            }
                            CLAY({
                                .id = CLAY_ID("LogCloseBtn"),
                                .layout = { .padding = { 8, 8, 4, 4 } },
                                .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) {
                                emit_ui_icon(app, FLY_ICON_CLOSE, 12.0f, text_dim);
                            }
                        }
                        CLAY({
                            .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 6, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } },
                        }) {
                            static const char *const k_lf[3] = { "All", "Warn+", "Error" };
                            for (int f = 0; f < 3; f++) {
                                bool act = (app->log_filter == f);
                                CLAY({
                                    .id = CLAY_IDI("LogFilter", (uint32_t)f),
                                    .layout = { .padding = { 10, 10, 4, 4 } },
                                    .backgroundColor = act ? accent_bg : card,
                                    .cornerRadius = CLAY_CORNER_RADIUS(6),
                                }) {
                                    CLAY_TEXT(str_arena_cstr(&app->sarena, k_lf[f]),
                                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = act ? accent : text_dim }));
                                }
                            }
                        }
                        for (size_t i = 0; i < lcnt; i++) {
                            const fly_log_entry_t *le = &logs[i];
                            if (app->log_filter == 1 && le->level < FLY_LOG_WARN) continue;
                            if (app->log_filter == 2 && le->level < FLY_LOG_ERROR) continue;
                            shown++;
                            Clay_Color lc = (le->level == FLY_LOG_ERROR) ? red
                                          : (le->level == FLY_LOG_WARN)  ? amber
                                          : text_dim;
                            time_t sec = (time_t)(le->ts_ms / 1000u);
                            struct tm ltm;
                            localtime_r(&sec, &ltm);
                            char hdr[64];
                            snprintf(hdr, sizeof(hdr), "%02d:%02d:%02d %s [%s]",
                                     ltm.tm_hour, ltm.tm_min, ltm.tm_sec,
                                     fly_log_level_str(le->level), le->tag);
                            CLAY({
                                .layout = {
                                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                    .padding = { 10, 10, 7, 7 },
                                    .childGap = 3,
                                },
                                .backgroundColor = card,
                                .cornerRadius = CLAY_CORNER_RADIUS(7),
                            }) {
                                CLAY_TEXT(str_arena_cstr(&app->sarena, hdr),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = lc }));
                                emit_wrapped_text(app, le->msg, strlen(le->msg), FLY_FONT_MONO, 12, d_inner_w - 20.0f, text_hi);
                            }
                        }
                        if (shown == 0) {
                            CLAY_TEXT(CLAY_STRING("No log entries match this filter."),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = text_dim }));
                        }
                    } else if (app->drawer_mode == 6) {
                        /* --- Live Native Mini-Apps slide-out panel (FLY_MOD_UI) --- */
                        size_t app_cnt = fly_host_ui_widget_count(app->rt ? app->rt->ext_state : nullptr);
                        CLAY({
                            .layout = {
                                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                .childGap = 6,
                            },
                        }) {
                            CLAY_TEXT(CLAY_STRING("Mini-Apps"),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 16, .textColor = text_hi }));
                            char cb[24];
                            snprintf(cb, sizeof(cb), "(%zu)", app_cnt);
                            CLAY_TEXT(str_arena_cstr(&app->sarena, cb),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                            if (app->active_app_tree) {
                                CLAY({
                                    .id = CLAY_ID("MiniAppPinBtn"),
                                    .layout = { .padding = { 8, 8, 4, 4 } },
                                    .backgroundColor = Clay_Hovered() ? card_hi : card,
                                    .cornerRadius = CLAY_CORNER_RADIUS(6),
                                }) {
                                    CLAY_TEXT(CLAY_STRING("Inline"),
                                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                                }
                                CLAY({
                                    .id = CLAY_ID("MiniAppRefreshBtn"),
                                    .layout = { .padding = { 8, 8, 4, 4 } },
                                    .backgroundColor = Clay_Hovered() ? accent_bg : card,
                                    .cornerRadius = CLAY_CORNER_RADIUS(6),
                                }) {
                                    CLAY_TEXT(CLAY_STRING("Refresh"),
                                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = accent }));
                                }
                            }
                            CLAY({
                                .id = CLAY_ID("MiniAppCloseBtn"),
                                .layout = { .padding = { 8, 8, 4, 4 } },
                                .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) {
                                emit_ui_icon(app, FLY_ICON_CLOSE, 12.0f, text_dim);
                            }
                        }
                        if (app_cnt > 0) {
                            CLAY({
                                .layout = {
                                    .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                    .childGap = 6,
                                },
                            }) {
                                for (size_t ai = 0; ai < app_cnt && ai < 8; ai++) {
                                    const fly_ui_widget_def_t *wd = fly_host_ui_widget_at(app->rt->ext_state, ai);
                                    if (!wd || !wd->name) continue;
                                    bool act = (strcmp(app->active_app_name, wd->name) == 0);
                                    CLAY({
                                        .id = CLAY_IDI("MiniAppTab", (uint32_t)ai),
                                        .layout = { .padding = { 10, 10, 4, 4 } },
                                        .backgroundColor = act ? accent_bg : card,
                                        .cornerRadius = CLAY_CORNER_RADIUS(6),
                                    }) {
                                        CLAY_TEXT(str_arena_cstr(&app->sarena, wd->title ? wd->title : wd->name),
                                                  CLAY_TEXT_CONFIG({ .fontId = act ? FLY_FONT_UI_BOLD : FLY_FONT_UI, .fontSize = 12, .textColor = act ? accent : text_dim }));
                                    }
                                }
                            }
                        }
                        if (app->active_app_tree && app->active_app_tree->root) {
                            CLAY({
                                .layout = {
                                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                    .padding = { 12, 12, 12, 12 },
                                    .childGap = 8,
                                },
                                .backgroundColor = card,
                                .cornerRadius = CLAY_CORNER_RADIUS(10),
                            }) {
                                emit_widget_node(app, 9000u, app->active_app_tree->root, d_inner_w - 24.0f);
                            }
                            if (app->active_app_tree->last_action_json[0]) {
                                emit_wrapped_text(app, app->active_app_tree->last_action_json,
                                                  strlen(app->active_app_tree->last_action_json),
                                                  FLY_FONT_MONO, 12, d_inner_w, text_dim);
                            }
                        } else {
                            emit_wrapped_text(app, "No mini-app loaded. Run /app repo-pulse, or ask fly to build a new FLY_MOD_UI mini-app in ext/mini_<name>.c and hot-load it with /hot.",
                                              134, FLY_FONT_UI, 12, d_inner_w, text_dim);
                        }
                    } else if (app->drawer_mode == 5) {
                        /* --- Context Breakdown Inspector slide-out panel --- */
                        const fly_context_stats_t cs = app->ctx_stats;
                        bool have_cs = (app->rt != nullptr);
                        uint64_t win = (have_cs && cs.context_window > 0) ? (uint64_t)cs.context_window : 200000u;
                        uint64_t tot = have_cs ? cs.total_tokens : 0u;
                        double pct = win > 0 ? ((double)tot * 100.0 / (double)win) : 0.0;

                        CLAY({
                            .layout = {
                                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                .childGap = 6,
                            },
                        }) {
                            CLAY_TEXT(CLAY_STRING("Context Inspector"),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 16, .textColor = text_hi }));
                            char pct_b[32];
                            snprintf(pct_b, sizeof(pct_b), "%.1f%%", pct);
                            CLAY_TEXT(str_arena_cstr(&app->sarena, pct_b),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = pct >= 85.0 ? red : (pct >= 65.0 ? amber : accent) }));
                            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                            CLAY({
                                .id = CLAY_ID("CtxCompactBtn"),
                                .layout = { .padding = { 10, 10, 4, 4 } },
                                .backgroundColor = Clay_Hovered() ? accent_bg : card,
                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) {
                                CLAY_TEXT(CLAY_STRING("Compact"),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = accent }));
                            }
                            CLAY({
                                .id = CLAY_ID("CtxCloseBtn"),
                                .layout = { .padding = { 8, 8, 4, 4 } },
                                .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) {
                                emit_ui_icon(app, FLY_ICON_CLOSE, 12.0f, text_dim);
                            }
                        }

                        char sum_b[128];
                        snprintf(sum_b, sizeof(sum_b), "%llu / %llu est. tokens  (%llu remaining)",
                                 (unsigned long long)tot,
                                 (unsigned long long)win,
                                 (unsigned long long)(win > tot ? (win - tot) : 0u));
                        CLAY_TEXT(str_arena_cstr(&app->sarena, sum_b),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));

                        struct ctx_bucket {
                            const char *label;
                            uint64_t    tokens;
                            Clay_Color  color;
                        };
                        const struct ctx_bucket buckets[7] = {
                            { "System prompt",  cs.system_tokens,      { 120, 142, 235, 255 } },
                            { "AGENTS.md docs", cs.project_doc_tokens, {  94, 178, 210, 255 } },
                            { "Plan & Memory",  cs.plan_memory_tokens, { 174, 138, 224, 255 } },
                            { "User turns",     cs.user_tokens,        accent },
                            { "Assistant",      cs.assistant_tokens,   green },
                            { "Tool outputs",   cs.tool_tokens,        amber },
                            { "Images",         cs.image_tokens,       red },
                        };

                        /* Combined overview bar against context window */
                        CLAY({
                            .layout = {
                                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                .sizing = { CLAY_SIZING_FIXED(d_inner_w), CLAY_SIZING_FIXED(12) },
                            },
                            .backgroundColor = card,
                            .cornerRadius = CLAY_CORNER_RADIUS(6),
                            .clip = { .horizontal = true },
                        }) {
                            for (int bi = 0; bi < 7; bi++) {
                                if (buckets[bi].tokens == 0) continue;
                                float bw = (float)((double)buckets[bi].tokens / (double)win) * d_inner_w;
                                if (bw < 2.0f) bw = 2.0f;
                                CLAY({
                                    .layout = { .sizing = { CLAY_SIZING_FIXED(bw), CLAY_SIZING_FIXED(12) } },
                                    .backgroundColor = buckets[bi].color,
                                }) {}
                            }
                        }

                        uint64_t denom = tot > 0 ? tot : 1u;
                        for (int bi = 0; bi < 7; bi++) {
                            double share = ((double)buckets[bi].tokens * 100.0) / (double)denom;
                            float bw = (float)((double)buckets[bi].tokens / (double)denom) * (d_inner_w - 20.0f);
                            if (buckets[bi].tokens > 0 && bw < 3.0f) bw = 3.0f;
                            char row_r[64];
                            snprintf(row_r, sizeof(row_r), "%llu  (%.1f%%)",
                                     (unsigned long long)buckets[bi].tokens, share);
                            CLAY({
                                .layout = {
                                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                    .padding = { 10, 10, 8, 8 },
                                    .childGap = 5,
                                },
                                .backgroundColor = card,
                                .cornerRadius = CLAY_CORNER_RADIUS(7),
                            }) {
                                CLAY({
                                    .layout = {
                                        .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                        .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                        .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                        .childGap = 6,
                                    },
                                }) {
                                    CLAY({
                                        .layout = { .sizing = { CLAY_SIZING_FIXED(8), CLAY_SIZING_FIXED(8) } },
                                        .backgroundColor = buckets[bi].color,
                                        .cornerRadius = CLAY_CORNER_RADIUS(4),
                                    }) {}
                                    CLAY_TEXT(str_arena_cstr(&app->sarena, buckets[bi].label),
                                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 12, .textColor = text_hi }));
                                    CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                                    CLAY_TEXT(str_arena_cstr(&app->sarena, row_r),
                                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                                }
                                CLAY({
                                    .layout = {
                                        .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                        .sizing = { CLAY_SIZING_FIXED(d_inner_w - 20.0f), CLAY_SIZING_FIXED(5) },
                                    },
                                    .backgroundColor = bg,
                                    .cornerRadius = CLAY_CORNER_RADIUS(3),
                                }) {
                                    if (bw > 0.0f) {
                                        CLAY({
                                            .layout = { .sizing = { CLAY_SIZING_FIXED(bw), CLAY_SIZING_FIXED(5) } },
                                            .backgroundColor = buckets[bi].color,
                                            .cornerRadius = CLAY_CORNER_RADIUS(3),
                                        }) {}
                                    }
                                }
                            }
                        }

                        if (pct >= 75.0) {
                            emit_wrapped_text(app, "Tip: Context is getting full. Click Compact above or run /compact to summarize older turns.",
                                              90, FLY_FONT_UI, 12, d_inner_w, amber);
                        } else {
                            emit_wrapped_text(app, "Tip: Tool outputs are usually the biggest slice. Use repo_map (/map) for compact symbol outlines.",
                                              96, FLY_FONT_UI, 12, d_inner_w, text_dim);
                        }
                    } else if (app->drawer_mode == 3) {
                        gui_draw_settings_page(app, th, d_inner_w);
                    } else if (app->drawer_mode == 1) {
                        size_t ttot = fly_tour_step_count();
                        size_t tdone = fly_tour_done_count(app->tour_done_mask);
                        float frac = ttot > 0 ? ((float)tdone / (float)ttot) : 0.0f;
                        char prog_txt[32];
                        snprintf(prog_txt, sizeof(prog_txt), "%zu / %zu", tdone, ttot);

                        CLAY({
                            .layout = {
                                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                .childGap = 6,
                            },
                        }) {
                            CLAY_TEXT(CLAY_STRING("Tour"),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 14, .textColor = accent }));
                            CLAY_TEXT(str_arena_cstr(&app->sarena, prog_txt),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                            CLAY({
                                .id = CLAY_ID("TourResetBtn"),
                                .layout = { .padding = { 7, 7, 4, 4 } },
                                .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                                .cornerRadius = CLAY_CORNER_RADIUS(5),
                            }) {
                                CLAY_TEXT(CLAY_STRING("Reset"),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                            }
                            CLAY({
                                .id = CLAY_ID("TourPinnedBtn"),
                                .layout = { .padding = { 7, 7, 4, 4 } },
                                .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                                .cornerRadius = CLAY_CORNER_RADIUS(5),
                            }) {
                                CLAY_TEXT(CLAY_STRING("Pinned"),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                            }
                            CLAY({
                                .id = CLAY_ID("TourCloseBtn"),
                                .layout = { .padding = { 6, 6, 5, 5 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                                .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                                .cornerRadius = CLAY_CORNER_RADIUS(5),
                            }) {
                                emit_ui_icon(app, FLY_ICON_CLOSE, 11.0f, text_dim);
                            }
                        }

                        /* Progress bar */
                        CLAY({
                            .layout = {
                                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                .sizing = { CLAY_SIZING_FIXED(d_inner_w), CLAY_SIZING_FIXED(5) },
                            },
                            .backgroundColor = card,
                            .cornerRadius = CLAY_CORNER_RADIUS(3),
                        }) {
                            if (frac > 0.0f) {
                                CLAY({
                                    .layout = { .sizing = { CLAY_SIZING_FIXED(d_inner_w * frac), CLAY_SIZING_FIXED(5) } },
                                    .backgroundColor = (tdone >= ttot) ? green : accent,
                                    .cornerRadius = CLAY_CORNER_RADIUS(3),
                                }) {}
                            }
                        }

                        for (size_t ti = 0; ti < ttot; ti++) {
                            const fly_tour_step_t *st = fly_tour_step_at(ti);
                            if (!st) continue;
                            bool active = (ti == app->tour_active_idx);
                            bool done = fly_tour_is_done(app->tour_done_mask, ti);
                            CLAY({
                                .id = CLAY_IDI("TourStepRow", (uint32_t)ti),
                                .layout = {
                                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                    .padding = { 10, 10, active ? 10 : 7, active ? 10 : 7 },
                                    .childGap = 6,
                                },
                                .backgroundColor = active ? card : (Clay_Hovered() ? card : (Clay_Color){ 0, 0, 0, 0 }),
                                .cornerRadius = CLAY_CORNER_RADIUS(8),
                            }) {
                                CLAY({
                                    .layout = {
                                        .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                        .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                        .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                        .childGap = 8,
                                    },
                                }) {
                                    emit_ui_icon(app, done ? FLY_ICON_CHECK : FLY_ICON_CIRCLE, 13.0f, done ? green : text_dim);
                                    CLAY_TEXT(str_arena_cstr(&app->sarena, st->title),
                                              CLAY_TEXT_CONFIG({ .fontId = active ? FLY_FONT_UI_BOLD : FLY_FONT_UI, .fontSize = 12, .textColor = active ? text_hi : (done ? text_dim : text_hi) }));
                                }
                                if (active) {
                                    emit_wrapped_text(app, st->summary, strlen(st->summary), FLY_FONT_UI, 12, d_inner_w - 20.0f, text_hi);
                                    if (st->hint && st->hint[0]) {
                                        emit_wrapped_text(app, st->hint, strlen(st->hint), FLY_FONT_UI, 12, d_inner_w - 20.0f, text_dim);
                                    }
                                    CLAY({
                                        .layout = {
                                            .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                            .childGap = 6,
                                            .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                        },
                                    }) {
                                        CLAY({
                                            .id = CLAY_ID("TourTryBtn"),
                                            .layout = { .padding = { 10, 10, 5, 5 } },
                                            .backgroundColor = accent_bg,
                                            .cornerRadius = CLAY_CORNER_RADIUS(6),
                                            .border = { .color = accent, .width = { 1, 1, 1, 1, 0 } },
                                        }) {
                                            CLAY_TEXT(str_arena_cstr(&app->sarena, st->btn_label),
                                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 12, .textColor = accent }));
                                        }
                                        if (ti + 1 < ttot) {
                                            CLAY({
                                                .id = CLAY_ID("TourNextBtn"),
                                                .layout = { .padding = { 9, 9, 5, 5 } },
                                                .backgroundColor = Clay_Hovered() ? card_hi : bg,
                                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                                                .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                                            }) {
                                                CLAY_TEXT(CLAY_STRING("Next"),
                                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    } else if (app->drawer_mode == 2) {
                        CLAY({
                            .layout = {
                                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                .childGap = 6,
                            },
                        }) {
                            CLAY_TEXT(CLAY_STRING("Workspace Changes"),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 14, .textColor = accent }));
                            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                            CLAY({
                                .id = CLAY_ID("WsRefreshBtn"),
                                .layout = { .padding = { 7, 7, 4, 4 } },
                                .backgroundColor = Clay_Hovered() ? card_hi : card,
                                .cornerRadius = CLAY_CORNER_RADIUS(5),
                            }) {
                                CLAY_TEXT(CLAY_STRING("Refresh"),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                            }
                            CLAY({
                                .id = CLAY_ID("TourCloseBtn"),
                                .layout = { .padding = { 6, 6, 5, 5 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                                .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                                .cornerRadius = CLAY_CORNER_RADIUS(5),
                            }) {
                                emit_ui_icon(app, FLY_ICON_CLOSE, 11.0f, text_dim);
                            }
                        }
                        CLAY_TEXT(str_arena_cstr(&app->sarena, app->changes_msg[0] ? app->changes_msg : "git diff"),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                        /* Active 2x2 parallel git worktrees (one-click Diff / Merge / Drop) */
                        bool any_wt = false;
                        for (int wi = 0; wi < 4; wi++) {
                            if (app->grid_wt_paths[wi][0]) { any_wt = true; break; }
                        }
                        if (any_wt) {
                            CLAY({
                                .layout = {
                                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                    .padding = { 8, 8, 7, 7 },
                                    .childGap = 5,
                                },
                                .backgroundColor = card,
                                .cornerRadius = CLAY_CORNER_RADIUS(7),
                            }) {
                                CLAY_TEXT(CLAY_STRING("2x2 Worktrees"),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 12, .textColor = accent }));
                                for (int wi = 0; wi < 4; wi++) {
                                    if (!app->grid_wt_paths[wi][0]) continue;
                                    char wlbl[96];
                                    snprintf(wlbl, sizeof(wlbl), "Pane %d · %s", wi + 1, app->grid_wt_branches[wi]);
                                    CLAY({
                                        .layout = {
                                            .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                            .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                            .childGap = 5,
                                        },
                                    }) {
                                        CLAY_TEXT(str_arena_cstr(&app->sarena, wlbl),
                                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_hi }));
                                        CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                                        CLAY({
                                            .id = CLAY_IDI("WtMergeBtn", (uint32_t)wi),
                                            .layout = { .padding = { 8, 8, 4, 4 } },
                                            .backgroundColor = Clay_Hovered() ? accent_bg : bg,
                                            .cornerRadius = CLAY_CORNER_RADIUS(4),
                                        }) {
                                            CLAY_TEXT(CLAY_STRING("Merge"),
                                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = accent }));
                                        }
                                        CLAY({
                                            .id = CLAY_IDI("WtDropBtn", (uint32_t)wi),
                                            .layout = { .padding = { 8, 8, 4, 4 } },
                                            .backgroundColor = Clay_Hovered() ? err_bg : bg,
                                            .cornerRadius = CLAY_CORNER_RADIUS(4),
                                        }) {
                                            CLAY_TEXT(CLAY_STRING("Drop"),
                                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = red }));
                                        }
                                    }
                                }
                            }
                        }
                        CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 6, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } } }) {
                            CLAY({
                                .id = CLAY_ID("WsTabUnstaged"),
                                .layout = { .padding = { 8, 8, 3, 3 } },
                                .backgroundColor = !app->git_show_staged ? accent_bg : card,
                                .cornerRadius = CLAY_CORNER_RADIUS(5),
                            }) {
                                CLAY_TEXT(CLAY_STRING("Unstaged"),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = !app->git_show_staged ? accent : text_dim }));
                            }
                            CLAY({
                                .id = CLAY_ID("WsTabStaged"),
                                .layout = { .padding = { 8, 8, 3, 3 } },
                                .backgroundColor = app->git_show_staged ? accent_bg : card,
                                .cornerRadius = CLAY_CORNER_RADIUS(5),
                            }) {
                                CLAY_TEXT(CLAY_STRING("Staged"),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = app->git_show_staged ? accent : text_dim }));
                            }
                            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                            if (app->git_changes.is_repo && (app->git_changes.unstaged_len > 0 || app->git_changes.untracked_count > 0)) {
                                CLAY({
                                    .id = CLAY_ID("WsStageAll"),
                                    .layout = { .padding = { 8, 8, 3, 3 } },
                                    .backgroundColor = Clay_Hovered() ? card_hi : card,
                                    .cornerRadius = CLAY_CORNER_RADIUS(5),
                                }) {
                                    CLAY_TEXT(CLAY_STRING("Stage All"),
                                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = accent }));
                                }
                            }
                        }
                        if (app->git_changes.is_repo) {
                            CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 6, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } } }) {
                                CLAY({
                                    .id = CLAY_ID("GitCommitInput"),
                                    .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(30) }, .padding = { 8, 8, 4, 4 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                                    .backgroundColor = bg, .cornerRadius = CLAY_CORNER_RADIUS(5),
                                    .border = { .color = (app->focus == FOCUS_GIT_COMMIT) ? accent : border, .width = { 1, 1, 1, 1, 0 } },
                                }) {
                                    CLAY_TEXT(str_arena_cstr(&app->sarena, app->git_commit_len ? app->git_commit_buf : "Commit message..."),
                                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 12, .textColor = app->git_commit_len ? text_hi : text_dim }));
                                }
                                CLAY({
                                    .id = CLAY_ID("GitCommitBtn"),
                                    .layout = { .padding = { 9, 9, 6, 6 } },
                                    .backgroundColor = (app->git_commit_len > 0 && app->git_changes.staged_len > 0) ? accent_bg : card,
                                    .cornerRadius = CLAY_CORNER_RADIUS(5),
                                }) {
                                    CLAY_TEXT(CLAY_STRING("Commit"),
                                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = (app->git_commit_len > 0 && app->git_changes.staged_len > 0) ? accent : text_dim }));
                                }
                            }
                        }
                        if (!app->git_show_staged && app->git_changes.untracked_count > 0) {
                            CLAY_TEXT(CLAY_STRING("New files"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                            for (size_t ui = 0; ui < app->git_changes.untracked_count && ui < 12; ui++) {
                                CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 6, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } } }) {
                                    char ul[64];
                                    snprintf(ul, sizeof(ul), "%.44s", app->git_changes.untracked[ui]);
                                    CLAY_TEXT(str_arena_cstr(&app->sarena, ul), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                                    CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                                    CLAY({
                                        .id = CLAY_IDI("WsUntrackedStage", (uint32_t)ui),
                                        .layout = { .padding = { 8, 8, 4, 4 } },
                                        .backgroundColor = Clay_Hovered() ? card_hi : card,
                                        .cornerRadius = CLAY_CORNER_RADIUS(4),
                                    }) { CLAY_TEXT(CLAY_STRING("Stage"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = accent })); }
                                }
                            }
                        }
                        {
                            const char *active_diff = app->git_show_staged ? app->git_changes.staged_diff : app->git_changes.unstaged_diff;
                            size_t active_len = app->git_show_staged ? app->git_changes.staged_len : app->git_changes.unstaged_len;
                            if (!active_diff || active_len == 0) {
                                CLAY_TEXT(str_arena_cstr(&app->sarena, app->git_show_staged ? "No staged changes." : "No unstaged diff hunks."),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 12, .textColor = text_dim }));
                            } else {
                                const char *cur = active_diff;
                                const char *end = active_diff + active_len;
                                uint32_t hglobal = 0, fidx = 0;
                                while (cur < end && hglobal < 48) {
                                    const char *next = strstr(cur + 1, "\ndiff --git ");
                                    const char *sec_end = next ? (next + 1) : end;
                                    size_t slen = (size_t)(sec_end - cur);
                                    char fpath[512] = "";
                                    (void)fly_diff_extract_path(cur, slen, fpath, sizeof(fpath));
                                    if (fpath[0]) {
                                        CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 6, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } } }) {
                                            CLAY_TEXT(str_arena_cstr(&app->sarena, fpath),
                                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = accent }));
                                            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                                            CLAY({
                                                .id = CLAY_IDI("WsFileStage", fidx),
                                                .layout = { .padding = { 8, 8, 4, 4 } },
                                                .backgroundColor = Clay_Hovered() ? card_hi : card,
                                                .cornerRadius = CLAY_CORNER_RADIUS(4),
                                            }) {
                                                CLAY_TEXT(str_arena_cstr(&app->sarena, app->git_show_staged ? "Unstage" : "Stage"),
                                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = app->git_show_staged ? text_dim : accent }));
                                            }
                                        }
                                    }
                                    fidx++;
                                    fly_diff_pair_t *pairs = nullptr;
                                    size_t pcount = 0;
                                    fly_diff_build_split(cur, slen, &pairs, &pcount);
                                    int cur_h = -1;
                                    for (size_t pi = 0; pi < pcount && hglobal < 48; pi++) {
                                        if (pairs[pi].is_hunk && pairs[pi].hunk_idx != cur_h) {
                                            cur_h = pairs[pi].hunk_idx;
                                            uint32_t idx = hglobal++;
                                            bool rev = (!app->git_show_staged && app->changes_hunk_state[idx] == 1);
                                            CLAY({
                                                .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 6, 6, 4, 4 }, .childGap = 6, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                                                .backgroundColor = card,
                                                .cornerRadius = CLAY_CORNER_RADIUS(5),
                                            }) {
                                                char hl[24];
                                                snprintf(hl, sizeof(hl), "Hunk #%d", cur_h + 1);
                                                CLAY_TEXT(str_arena_cstr(&app->sarena, hl),
                                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = rev ? green : text_hi }));
                                                CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                                                if (!app->git_show_staged && !rev && fpath[0]) {
                                                    CLAY({
                                                        .id = CLAY_IDI("WsRevertBtn", idx),
                                                        .layout = { .padding = { 8, 8, 4, 4 } },
                                                        .backgroundColor = Clay_Hovered() ? err_bg : bg,
                                                        .cornerRadius = CLAY_CORNER_RADIUS(4),
                                                    }) {
                                                        CLAY_TEXT(CLAY_STRING("Revert"),
                                                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = red }));
                                                    }
                                                } else if (rev) {
                                                    CLAY_TEXT(CLAY_STRING("Reverted"),
                                                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = green }));
                                                }
                                            }
                                        } else if (!pairs[pi].is_hunk && pi < 220) {
                                            /* A replaced line fills both sides. The text already starts with - or +. */
                                            if (pairs[pi].left_kind == FLY_DIFF_DEL && pairs[pi].left_len > 0) {
                                                CLAY_TEXT(str_arena_put(&app->sarena, pairs[pi].left_ptr, pairs[pi].left_len),
                                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = red }));
                                            }
                                            if (pairs[pi].right_kind == FLY_DIFF_ADD && pairs[pi].right_len > 0) {
                                                CLAY_TEXT(str_arena_put(&app->sarena, pairs[pi].right_ptr, pairs[pi].right_len),
                                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = green }));
                                            }
                                        }
                                    }
                                    if (pcount > 220) {
                                        CLAY_TEXT(CLAY_STRING("Long diff: some lines are not shown here."),
                                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 12, .textColor = text_dim }));
                                    }
                                    free(pairs);
                                    cur = sec_end;
                                }
                            }
                        }
                    } else {
                        const fly_ui_block_t *pblk = fly_blocks_find(&app->blocks, app->pinned_block_id);
                        CLAY({
                            .layout = {
                                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                .childGap = 6,
                            },
                        }) {
                            CLAY_TEXT(CLAY_STRING("Artifact Drawer"),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 14, .textColor = accent }));
                            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                            CLAY({
                                .id = CLAY_ID("DrawerTourBtn"),
                                .layout = { .padding = { 8, 8, 3, 3 } },
                                .backgroundColor = card,
                                .cornerRadius = CLAY_CORNER_RADIUS(5),
                                .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                            }) {
                                CLAY_TEXT(CLAY_STRING("Tour"),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                            }
                            if (pblk) {
                                CLAY({
                                    .id = CLAY_ID("UnpinBtn"),
                                    .layout = { .padding = { 8, 8, 3, 3 } },
                                    .backgroundColor = card,
                                    .cornerRadius = CLAY_CORNER_RADIUS(5),
                                    .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                                }) {
                                    CLAY_TEXT(CLAY_STRING("Unpin"),
                                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                                }
                            }
                        }
                        if (!pblk) {
                            emit_wrapped_text(app, "Click 'Pin' on any chart, DAG, table, widget, diff, or code block to dock it side-by-side here while you chat.",
                                              114, FLY_FONT_UI, 13, d_inner_w, text_dim);
                        } else {
                            CLAY_TEXT(str_arena_cstr(&app->sarena, pblk->title),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 13, .textColor = text_hi }));
                            if (pblk->kind == FLY_BLK_CHART && pblk->viz_data && g_blk_viz_tag_count < 64) {
                                fly_viz_tag_t *vt = &g_blk_viz_tags[g_blk_viz_tag_count++];
                                vt->kind = VIZ_BLOCK_CHART; vt->ptr = pblk->viz_data;
                                CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(260) } }, .custom = { .customData = vt } }) {}
                            } else if (pblk->kind == FLY_BLK_GRAPH && pblk->viz_data && g_blk_viz_tag_count < 64) {
                                fly_viz_tag_t *vt = &g_blk_viz_tags[g_blk_viz_tag_count++];
                                vt->kind = VIZ_BLOCK_GRAPH; vt->ptr = pblk->viz_data;
                                CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(300) } }, .backgroundColor = bg, .cornerRadius = CLAY_CORNER_RADIUS(7), .custom = { .customData = vt } }) {}
                            } else if ((pblk->kind == FLY_BLK_SVG || pblk->kind == FLY_BLK_IMAGE) && pblk->viz_data && g_blk_viz_tag_count < 64) {
                                float iw = pblk->img_w > 1.0f ? pblk->img_w : 160.0f;
                                float ih = pblk->img_h > 1.0f ? pblk->img_h : 160.0f;
                                float sc = (iw > 380.0f) ? (380.0f / iw) : 1.0f;
                                fly_viz_tag_t *vt = &g_blk_viz_tags[g_blk_viz_tag_count++];
                                vt->kind = VIZ_BLOB_IMAGE; vt->ptr = pblk->viz_data;
                                CLAY({
                                    .layout = { .padding = { 10, 10, 10, 10 } },
                                    .backgroundColor = bg,
                                    .cornerRadius = CLAY_CORNER_RADIUS(8),
                                    .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                                }) {
                                    CLAY({ .layout = { .sizing = { CLAY_SIZING_FIXED(iw * sc), CLAY_SIZING_FIXED(ih * sc) } }, .custom = { .customData = vt } }) {}
                                }
                            } else if (pblk->kind == FLY_BLK_WIDGET && pblk->viz_data) {
                                fly_widget_tree_t *wt = (fly_widget_tree_t *)pblk->viz_data;
                                emit_widget_node(app, pblk->id + 50000u, wt->root, d_inner_w);
                            } else if (pblk->kind == FLY_BLK_DIFF && pblk->text) {
                                emit_diff_lines(app, pblk->text, pblk->len, d_inner_w);
                            } else if (pblk->text) {
                                emit_wrapped_text(app, pblk->text, pblk->len, FLY_FONT_MONO, 12, d_inner_w, text_hi);
                            }
                        }
                    }
                }
            }
}
