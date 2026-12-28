#include "gui_usage.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

bool fly_usage_price(const char *model, double *in_out, double *out_out) {
    if (!model) model = "";
    double in_pm = 0.0, out_pm = 0.0;
    bool known = true;
    if (strcasestr(model, "opus")) { in_pm = 15.0; out_pm = 75.0; }
    else if (strcasestr(model, "sonnet")) { in_pm = 3.0; out_pm = 15.0; }
    else if (strcasestr(model, "haiku")) { in_pm = 0.80; out_pm = 4.0; }
    else if (strcasestr(model, "gpt-4o-mini")) { in_pm = 0.15; out_pm = 0.60; }
    else if (strcasestr(model, "gpt-4o")) { in_pm = 2.50; out_pm = 10.0; }
    else if (strcasestr(model, "gpt-5") || strcasestr(model, "o3") || strcasestr(model, "o1")) { in_pm = 5.0; out_pm = 15.0; }
    else if (strcasestr(model, "gemini") && strcasestr(model, "flash")) { in_pm = 0.15; out_pm = 0.60; }
    else if (strcasestr(model, "gemini") && strcasestr(model, "pro")) { in_pm = 1.25; out_pm = 5.0; }
    else if (strcasestr(model, "llama") || strcasestr(model, "qwen") || strcasestr(model, "lfm")) { in_pm = 0.0; out_pm = 0.0; }
    else { in_pm = 1.0; out_pm = 3.0; known = false; }
    *in_out = in_pm;
    *out_out = out_pm;
    return known;
}

double fly_usage_estimate_cost(const char *model, uint64_t in_tokens, uint64_t out_tokens) {
    double in_pm, out_pm;
    (void)fly_usage_price(model, &in_pm, &out_pm);
    return ((double)in_tokens * in_pm + (double)out_tokens * out_pm) / 1000000.0;
}

fly_viz_chart_t *fly_usage_build_model_chart(fly_store_t *store, char *out_summary, size_t summary_cap) {
    if (out_summary && summary_cap > 0) out_summary[0] = '\0';
    if (!store) return nullptr;

    fly_usage_model_stat_t *stats = nullptr;
    size_t count = 0;
    if (fly_store_usage_by_model(store, 8, &stats, &count) != FLY_OK || count == 0) {
        free(stats);
        if (out_summary) snprintf(out_summary, summary_cap, "No token usage recorded yet.");
        return nullptr;
    }

    size_t n = count < 8 ? count : 8;
    fly_viz_chart_t *c = calloc(1, sizeof(*c));
    if (!c) { free(stats); return nullptr; }
    c->kind = FLY_CHART_BAR;
    snprintf(c->title, sizeof(c->title), "Token Usage by Model");
    snprintf(c->unit, sizeof(c->unit), "k");
    c->hover_series = -1;
    c->hover_index = -1;

    c->x_labels = calloc(n, sizeof(char *));
    c->x_label_count = n;
    c->series = calloc(1, sizeof(fly_chart_series_t));
    c->series_count = 1;
    snprintf(c->series[0].name, sizeof(c->series[0].name), "Tokens (k)");
    c->series[0].color = (fly_rgba_t){ 0.35f, 0.66f, 1.00f, 1.0f };
    c->series[0].ys = calloc(n, sizeof(float));
    c->series[0].count = n;

    uint64_t grand_tok = 0, grand_turns = 0;
    double grand_cost = 0.0;
    for (size_t i = 0; i < n; i++) {
        uint64_t tot = stats[i].total_tokens > 0 ? stats[i].total_tokens : (stats[i].in_tokens + stats[i].out_tokens);
        double est = stats[i].reported_cost > 0.0
                         ? stats[i].reported_cost
                         : fly_usage_estimate_cost(stats[i].model, stats[i].in_tokens, stats[i].out_tokens);
        grand_tok += tot;
        grand_turns += stats[i].turns;
        grand_cost += est;
        c->series[0].ys[i] = (float)((double)tot / 1000.0);
        char lbl[24];
        snprintf(lbl, sizeof(lbl), "%.18s", stats[i].model);
        c->x_labels[i] = strdup(lbl);
    }
    if (out_summary) {
        snprintf(out_summary, summary_cap,
                 "Recorded across **%zu** model(s), **%llu** turn(s): **%.1fk** tokens (est. **$%.3f** total).",
                 count, (unsigned long long)grand_turns, (double)grand_tok / 1000.0, grand_cost);
    }
    free(stats);
    return c;
}

fly_viz_chart_t *fly_usage_build_daily_sparkline(fly_store_t *store, double *out_today_cost) {
    if (out_today_cost) *out_today_cost = 0.0;
    if (!store) return nullptr;
    fly_usage_day_stat_t *days = nullptr;
    size_t count = 0;
    if (fly_store_usage_daily(store, 14, &days, &count) != FLY_OK || count == 0) {
        free(days);
        return nullptr;
    }
    if (out_today_cost) *out_today_cost = days[count - 1u].reported_cost;
    float vals[14] = { 0 };
    size_t n = count < 14 ? count : 14;
    for (size_t i = 0; i < n; i++) vals[i] = (float)((double)days[i].total_tokens / 1000.0);
    free(days);
    return fly_viz_make_sparkline("Daily Tokens (14d)", vals, n, (fly_rgba_t){ 0.35f, 0.85f, 0.55f, 1.0f }, "k");
}

fly_viz_graph_t *fly_tree_build_session_dag(fly_store_t *store, const char *active_session_id,
                                            char *out_summary, size_t summary_cap) {
    if (out_summary && summary_cap > 0) out_summary[0] = '\0';
    if (!store) return nullptr;

    fly_session_record_t *list = nullptr;
    size_t count = 0;
    if (fly_store_session_list(store, 24, &list, &count) != FLY_OK || count == 0) {
        free(list);
        if (out_summary) snprintf(out_summary, summary_cap, "No sessions stored yet.");
        return nullptr;
    }

    size_t nlim = count < 20 ? count : 20;
    fly_viz_graph_t *g = calloc(1, sizeof(*g));
    if (!g) { free(list); return nullptr; }
    snprintf(g->title, sizeof(g->title), "Session Branches & Forks (%zu shown)", nlim);
    g->zoom = 1.0f;
    g->hover_node = -1;
    g->selected_node = -1;

    g->nodes = calloc(nlim, sizeof(fly_graph_node_t));
    g->node_count = nlim;
    for (size_t i = 0; i < nlim; i++) {
        fly_graph_node_t *nd = &g->nodes[i];
        snprintf(nd->id, sizeof(nd->id), "%.63s", list[i].id);
        if (list[i].name[0]) snprintf(nd->label, sizeof(nd->label), "%.22s", list[i].name);
        else snprintf(nd->label, sizeof(nd->label), "%.10s", list[i].id);
        snprintf(nd->subtitle, sizeof(nd->subtitle), "%.12s", list[i].parent_session_id[0] ? "fork" : "root");
        bool is_act = (active_session_id && strcmp(list[i].id, active_session_id) == 0);
        nd->accent = is_act
                         ? (fly_rgba_t){ 0.35f, 0.85f, 0.55f, 1.0f }
                         : (list[i].parent_session_id[0] ? (fly_rgba_t){ 0.92f, 0.68f, 0.32f, 1.0f }
                                                         : (fly_rgba_t){ 0.35f, 0.66f, 1.00f, 1.0f });
        nd->w = 148.0f;
        nd->h = 44.0f;
    }

    size_t forks = 0;
    g->edges = calloc(nlim, sizeof(fly_graph_edge_t));
    for (size_t i = 0; i < nlim; i++) {
        if (!list[i].parent_session_id[0]) continue;
        for (size_t j = 0; j < nlim; j++) {
            if (strcmp(list[j].id, list[i].parent_session_id) == 0) {
                g->edges[g->edge_count].from = (int)j;
                g->edges[g->edge_count].to = (int)i;
                snprintf(g->edges[g->edge_count].label, sizeof(g->edges[g->edge_count].label), "fork");
                g->edges[g->edge_count].color = (fly_rgba_t){ 0.92f, 0.68f, 0.32f, 0.85f };
                g->edge_count++;
                forks++;
                break;
            }
        }
    }
    fly_viz_graph_layout(g);
    if (out_summary) {
        snprintf(out_summary, summary_cap,
                 "Showing **%zu** recent session(s) and **%zu** fork link(s). Active session highlighted in green.",
                 nlim, forks);
    }
    free(list);
    return g;
}

bool fly_usage_self_test(void) {
    double c1 = fly_usage_estimate_cost("claude-sonnet-4-5", 1000000, 1000000);
    bool price_ok = (c1 > 17.9 && c1 < 18.1);
    bool chart_ok = false, dag_ok = false;
    fly_store_t *s = nullptr;
    if (fly_store_open(":memory:", &s) == FLY_OK) {
        fly_session_record_t s1, s2;
        (void)fly_store_session_create(s, "/tmp", "root-1", nullptr, &s1);
        (void)fly_store_session_create(s, "/tmp", "fork-1", "root-1", &s2);
        char sum[128] = "";
        fly_viz_graph_t *g = fly_tree_build_session_dag(s, "fork-1", sum, sizeof(sum));
        dag_ok = (g != nullptr && g->node_count == 2 && g->edge_count == 1);
        fly_viz_graph_free(g);
        fly_viz_chart_t *c = fly_usage_build_model_chart(s, sum, sizeof(sum));
        chart_ok = (c == nullptr && sum[0] != '\0');
        fly_store_close(s);
    }
    return price_ok && dag_ok && chart_ok;
}
