#include "gui_usage.h"

#include <time.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* USD per million tokens, from the providers' price pages on 2026-12-28 (Gemini 3.6 and 3.8 Flash: the price from 2027-01-01).
 * shortcut: standard short-prompt prices; very long prompts, fast and batch modes cost differently. Update when prices change. */
static const struct { const char *id; double in, out, cache_read, cache_write; } k_prices[] = {
    { "claude-fable-5-2", 8, 40, 0.2, 10 },
    { "claude-mythos-5-2", 8, 40, 0.2, 10 },
    { "claude-fable-5-1", 10, 50, 0.25, 12.5 },
    { "claude-mythos-5-1", 10, 50, 0.25, 12.5 },
    { "claude-fable-5", 10, 50, 1, 12.5 },
    { "claude-mythos-5", 10, 50, 1, 12.5 },
    { "claude-opus-5-6", 4, 20, 0.2, 5 },
    { "claude-opus-5-5", 4, 20, 0.2, 5 },
    { "claude-opus-5", 5, 25, 0.5, 6.25 },
    { "claude-opus-4-8", 5, 25, 0.5, 6.25 },
    { "claude-opus-4-7", 5, 25, 0.5, 6.25 },
    { "claude-opus-4-6", 5, 25, 0.5, 6.25 },
    { "claude-opus-4-5", 5, 25, 0.5, 6.25 },
    { "claude-opus-4-1", 15, 75, 1.5, 18.75 },
    { "claude-opus-4", 15, 75, 1.5, 18.75 },
    { "claude-sonnet-5-6", 2, 10, 0.1, 2.5 },
    { "claude-sonnet-5-5", 2, 10, 0.1, 2.5 },
    { "claude-sonnet-5", 2, 10, 0.2, 2.5 },
    { "claude-sonnet-4-6", 3, 15, 0.3, 3.75 },
    { "claude-sonnet-4-5", 3, 15, 0.3, 3.75 },
    { "claude-sonnet-4", 3, 15, 0.3, 3.75 },
    { "claude-haiku-5-5", 0.1, 0.5, 0.01, 0.125 },
    { "claude-haiku-4-5", 1, 5, 0.1, 1.25 },
    { "gpt-6-3-astra", 8, 40, 0.4, 10 },
    { "gpt-6-2-astra", 8, 40, 0.4, 10 },
    { "gpt-6-astra", 10, 50, 1, 12.5 },
    { "gpt-6-2-sol", 2, 10, 0.1, 2.5 },
    { "gpt-6-1-sol", 2, 10, 0.1, 2.5 },
    { "gpt-6-sol", 2, 10, 0.2, 2.5 },
    { "gpt-6-1-terra", 1, 5, 0.05, 1.25 },
    { "gpt-6-luna", 0.1, 0.5, 0.01, 0.125 },
    { "gpt-5-6-sol", 5, 30, 0.5, 6.25 },
    { "gpt-5-6-terra", 2, 12, 0.2, 2.5 },
    { "gpt-5-6-luna", 0.2, 1.2, 0.02, 0.25 },
    { "gpt-5-5", 5, 30, 0.5, 5 },
    { "gpt-5-5-pro", 30, 180, 30, 30 },
    { "gpt-5-4", 2.5, 15, 0.25, 2.5 },
    { "gpt-5-4-pro", 30, 180, 30, 30 },
    { "gpt-5-4-mini", 0.75, 4.5, 0.075, 0.75 },
    { "gpt-5-4-nano", 0.2, 1.25, 0.02, 0.2 },
    { "gpt-5-2", 1.75, 14, 0.175, 1.75 },
    { "gpt-5-2-pro", 21, 168, 21, 21 },
    { "gpt-5-1", 1.25, 10, 0.125, 1.25 },
    { "gpt-4-1", 2, 8, 0.5, 2 },
    { "gpt-4-1-mini", 0.4, 1.6, 0.1, 0.4 },
    { "gpt-4o", 2.5, 10, 1.25, 2.5 },
    { "gpt-4o-mini", 0.15, 0.6, 0.075, 0.15 },
    { "gemini-4-carbon", 4, 20, 0.2, 4 },
    { "gemini-4-neon", 3, 15, 0.15, 3 },
    { "gemini-helium", 1.5, 7.5, 0.075, 1.5 },
    { "gemini-4-hydrogen", 1.5, 7.5, 0.075, 1.5 },
    { "gemini-3-8-flash", 1.5, 7.5, 0.15, 1.5 },
    { "gemini-3-6-flash", 1.5, 7.5, 0.15, 1.5 },
    { "gemini-3-5-flash-lite", 0.3, 2.5, 0.03, 0.3 },
    { "gemini-3-1-flash-lite", 0.25, 1.5, 0.025, 0.25 },
    { "gemini-3-1-pro-preview", 2, 12, 0.2, 2 },
    { "gemini-3-flash-preview", 0.5, 3, 0.05, 0.5 },
    { "gemini-2-5-flash-lite", 0.1, 0.4, 0.01, 0.1 },
};

/* The id may have a provider in front and a date or "latest" behind. Anything else is another model, maybe at another price. */
static bool price_match(const char *model, const char *id) {
    char m[160];
    snprintf(m, sizeof(m), "%s", model);
    for (char *p = m; *p; p++) *p = *p == '.' ? '-' : (char)tolower((unsigned char)*p);
    const char *at = strstr(m, id);
    if (!at || (at > m && isalnum((unsigned char)at[-1]))) return false;
    const char *rest = at + strlen(id);
    size_t d = *rest == '-' ? strspn(rest + 1, "0123456789") : 0;
    return *rest == '\0' || *rest == '@' || strcmp(rest, "-latest") == 0 || (d >= 4 && rest[1 + d] == '\0');
}

bool fly_usage_cost(const char *model, const fly_usage_t *u, double *out) {
    *out = u->cost.total;
    if (*out > 0.0) return true;
    for (size_t i = 0; model && i < sizeof(k_prices) / sizeof(k_prices[0]); i++) {
        if (!price_match(model, k_prices[i].id)) continue;
        *out = ((double)u->input * k_prices[i].in + (double)u->output * k_prices[i].out +
                (double)u->cache_read * k_prices[i].cache_read + (double)u->cache_write * k_prices[i].cache_write) / 1000000.0;
        return true;
    }
    return false;
}

/* Known single-request long-prompt pricing cliffs (SumiDB non-linear pricing boundaries). */
bool fly_usage_cliff(const char *model, uint64_t prompt_tokens, uint64_t *out_cliff, double *out_mult, bool *out_crossed) {
    if (out_cliff) *out_cliff = 0;
    if (out_mult) *out_mult = 1.0;
    if (out_crossed) *out_crossed = false;
    if (!model || !model[0] || prompt_tokens == 0) return false;
    char m[160];
    snprintf(m, sizeof(m), "%s", model);
    for (char *p = m; *p; p++) *p = *p == '.' ? '-' : (char)tolower((unsigned char)*p);
    uint64_t cliff = 0;
    double mult = 2.0;
    if (strstr(m, "gpt-6") != nullptr || strstr(m, "gpt-5-6") != nullptr ||
        strstr(m, "gpt-5-5") != nullptr || strstr(m, "gpt-5-4") != nullptr) {
        cliff = 272000u;
    } else if (strstr(m, "claude-") != nullptr && strstr(m, "haiku") == nullptr) {
        cliff = 200000u;
    } else if (strstr(m, "gemini-") != nullptr && strstr(m, "pro") != nullptr) {
        cliff = 200000u;
    }
    if (cliff == 0 || prompt_tokens < (cliff * 85u) / 100u) return false;
    if (out_cliff) *out_cliff = cliff;
    if (out_mult) *out_mult = mult;
    if (out_crossed) *out_crossed = (prompt_tokens > cliff);
    return true;
}

static bool stat_cost(const fly_usage_model_stat_t *s, double *out) {
    fly_usage_t u = { .input = s->in_tokens, .output = s->out_tokens, .cache_read = s->cache_read, .cache_write = s->cache_write, .cost.total = s->reported_cost };
    return fly_usage_cost(s->model, &u, out);
}

#define FLY_USAGE_MODEL_LIMIT 64u
#define FLY_USAGE_CHART_BARS  8u

static double cost_today(fly_store_t *store) {
    time_t now = time(nullptr);
    struct tm t;
    localtime_r(&now, &t);
    t.tm_hour = t.tm_min = t.tm_sec = 0;
    t.tm_isdst = -1;
    fly_usage_model_stat_t *stats = nullptr;
    size_t n = 0;
    double sum = 0.0, c;
    if (fly_store_usage_by_model(store, (uint64_t)mktime(&t) * 1000u, FLY_USAGE_MODEL_LIMIT, &stats, &n) != FLY_OK) return 0.0;
    for (size_t i = 0; i < n; i++) if (stat_cost(&stats[i], &c)) sum += c;
    free(stats);
    return sum;
}

fly_viz_chart_t *fly_usage_build_model_chart(fly_store_t *store, char *out_summary, size_t summary_cap) {
    if (out_summary && summary_cap > 0) out_summary[0] = '\0';
    if (!store) return nullptr;

    fly_usage_model_stat_t *stats = nullptr;
    size_t count = 0;
    if (fly_store_usage_by_model(store, 0, FLY_USAGE_MODEL_LIMIT, &stats, &count) != FLY_OK || count == 0) {
        free(stats);
        if (out_summary) snprintf(out_summary, summary_cap, "No token usage recorded yet.");
        return nullptr;
    }

    size_t n = count < FLY_USAGE_CHART_BARS ? count : FLY_USAGE_CHART_BARS;
    fly_viz_chart_t *c = calloc(1, sizeof(*c));
    if (!c) { free(stats); return nullptr; }
    c->kind = FLY_CHART_BAR;
    snprintf(c->title, sizeof(c->title), count > FLY_USAGE_CHART_BARS ? "Token Usage by Model (top 8)" : "Token Usage by Model");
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
    size_t unpriced = 0;
    for (size_t i = 0; i < count; i++) {
        uint64_t tot = stats[i].total_tokens > 0 ? stats[i].total_tokens : (stats[i].in_tokens + stats[i].out_tokens);
        double est = 0.0;
        if (!stat_cost(&stats[i], &est)) unpriced++;
        grand_tok += tot;
        grand_turns += stats[i].turns;
        grand_cost += est;
        if (i < n) {
            c->series[0].ys[i] = (float)((double)tot / 1000.0);
            char lbl[24];
            snprintf(lbl, sizeof(lbl), "%.18s", stats[i].model);
            c->x_labels[i] = strdup(lbl);
        }
    }
    if (out_summary) {
        snprintf(out_summary, summary_cap,
                 "Recorded across **%zu** model(s), **%llu** turn(s): **%.1fk** tokens (est. **$%.3f** total).",
                 count, (unsigned long long)grand_turns, (double)grand_tok / 1000.0, grand_cost);
        size_t sl = strlen(out_summary);
        if (unpriced > 0) snprintf(out_summary + sl, summary_cap - sl, " No price known for %zu of them, so not counted.", unpriced);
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
    if (out_today_cost) *out_today_cost = cost_today(store);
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
    fly_usage_t mu = { .input = 1000000, .output = 1000000, .cache_read = 1000000, .cache_write = 1000000 };
    double c1 = 0.0, c2 = 0.0, c3 = 0.0;
    bool price_ok = fly_usage_cost("claude-sonnet-4-5-20250929", &mu, &c1) && fabs(c1 - 22.05) < 0.001 &&
                    fly_usage_cost("anthropic/claude-opus-5.6", &mu, &c2) && fabs(c2 - 29.2) < 0.001 &&
                    fly_usage_cost("gpt-5.4-mini", &mu, &c3) && fabs(c3 - 6.075) < 0.001 &&
                    !fly_usage_cost("claude-opus-5-7", &mu, &c3) && !fly_usage_cost("claude-sonnet-4-5-2025foo", &mu, &c3) &&
                    !fly_usage_cost("gpt-6-sol-pro", &mu, &c3) && !fly_usage_cost("llama3.2", &mu, &c3);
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
        /* Today's cost adds up entries by model, leaving out models without a price. */
        fly_entry_record_t e = { .kind = FLY_ENTRY_MESSAGE, .role = FLY_ROLE_ASSISTANT, .usage = { .input = 1000000, .total_tokens = 1000000 }, .text_body = (char *)"x" };
        snprintf(e.session_id, sizeof(e.session_id), "root-1");
        e.ts_ms = (uint64_t)time(nullptr) * 1000u;
        snprintf(e.id, sizeof(e.id), "e1");
        e.model = (char *)"claude-opus-5-6";
        chart_ok = chart_ok && fly_store_entry_append(s, &e) == FLY_OK;
        snprintf(e.id, sizeof(e.id), "e2");
        e.model = (char *)"mystery";
        chart_ok = chart_ok && fly_store_entry_append(s, &e) == FLY_OK && fabs(cost_today(s) - 4.0) < 0.001;
        fly_store_close(s);
    }
    uint64_t cliff = 0;
    double cmult = 1.0;
    bool crossed = false;
    bool cliff_ok = !fly_usage_cliff("gpt-5.4", 100000u, &cliff, &cmult, &crossed) &&
                    fly_usage_cliff("gpt-5.4", 240000u, &cliff, &cmult, &crossed) && cliff == 272000u && !crossed &&
                    fly_usage_cliff("gpt-5.4", 272001u, &cliff, &cmult, &crossed) && crossed &&
                    fly_usage_cliff("claude-opus-4-6", 205000u, &cliff, &cmult, &crossed) && cliff == 200000u && crossed;
    return price_ok && dag_ok && chart_ok && cliff_ok;
}
