#ifndef FLY_GUI_USAGE_H
#define FLY_GUI_USAGE_H

#include "fly/store.h"
#include "gui_viz.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Estimate USD cost from model name + token counts when provider omits cost. */
/* USD per million tokens. False = not in the table, so the numbers are a guess. */
bool fly_usage_price(const char *model, double *in_out, double *out_out);
double fly_usage_estimate_cost(const char *model, uint64_t in_tokens, uint64_t out_tokens);

/* Build a native bar chart (FLY_BLK_CHART) of SQLite token usage grouped by model. */
fly_viz_chart_t *fly_usage_build_model_chart(fly_store_t *store, char *out_summary, size_t summary_cap);

/* Build a daily token trend sparkline (FLY_CHART_SPARKLINE) and return latest-day spend. */
fly_viz_chart_t *fly_usage_build_daily_sparkline(fly_store_t *store, double *out_today_cost);

/* Build a visual session branch/fork DAG (FLY_BLK_GRAPH) from SQLite sessions. */
fly_viz_graph_t *fly_tree_build_session_dag(fly_store_t *store, const char *active_session_id,
                                            char *out_summary, size_t summary_cap);

bool fly_usage_self_test(void);

#endif /* FLY_GUI_USAGE_H */
