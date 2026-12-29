#ifndef FLY_GUI_USAGE_H
#define FLY_GUI_USAGE_H

#include "fly/ai.h"
#include "fly/store.h"
#include "gui_viz.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* USD: what the provider reported, else an estimate from the price table. False = no price known for this model. */
bool fly_usage_cost(const char *model, const fly_usage_t *u, double *out);

/* True when a single-request prompt is approaching (>=85%) or over a model's long-prompt pricing cliff. */
bool fly_usage_cliff(const char *model, uint64_t prompt_tokens, uint64_t *out_cliff, double *out_mult, bool *out_crossed);

/* Build a native bar chart (FLY_BLK_CHART) of SQLite token usage grouped by model. */
fly_viz_chart_t *fly_usage_build_model_chart(fly_store_t *store, char *out_summary, size_t summary_cap);

/* Build a daily token trend sparkline (FLY_CHART_SPARKLINE) and return the estimated cost since midnight. */
fly_viz_chart_t *fly_usage_build_daily_sparkline(fly_store_t *store, double *out_today_cost);

/* Build a visual session branch/fork DAG (FLY_BLK_GRAPH) from SQLite sessions. */
fly_viz_graph_t *fly_tree_build_session_dag(fly_store_t *store, const char *active_session_id,
                                            char *out_summary, size_t summary_cap);

bool fly_usage_self_test(void);

#endif /* FLY_GUI_USAGE_H */
