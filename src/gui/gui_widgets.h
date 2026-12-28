#ifndef FLY_GUI_WIDGETS_H
#define FLY_GUI_WIDGETS_H

#include "fly/base.h"
#include "fly/json.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum : uint8_t {
    FLY_W_UNKNOWN = 0,
    FLY_W_CARD,
    FLY_W_ROW,
    FLY_W_COL,
    FLY_W_TABS,
    FLY_W_HEADING,
    FLY_W_TEXT,
    FLY_W_BADGE,
    FLY_W_BUTTON,
    FLY_W_TOGGLE,
    FLY_W_CHECKBOX,
    FLY_W_SLIDER,
    FLY_W_CHOICE,
    FLY_W_SPARKLINE,
} fly_widget_kind_t;

typedef struct fly_widget_node fly_widget_node_t;

struct fly_widget_node {
    uint32_t           uid;         /* stable id inside tree for Clay & hit-testing */
    fly_widget_kind_t  kind;
    char               id[64];      /* optional state key emitted in widget_action */
    char               label[160];
    char               action[64];  /* for button */
    bool               submit;      /* true = send widget_action straight to agent loop */
    char               tone[24];    /* accent | green | amber | red | dim */
    /* Interactive state */
    bool               bool_val;    /* toggle / checkbox */
    double             num_val;     /* slider */
    double             min_val;
    double             max_val;
    double             step_val;
    int                int_val;     /* tabs / choice active index */
    /* Options (for tabs / choice) */
    char             **options;
    size_t             option_count;
    /* Sparkline data */
    float             *vals;
    size_t             val_count;
    /* Layout cache for interactive slider dragging */
    float              track_x;
    float              track_w;
    /* Children */
    fly_widget_node_t **children;
    size_t              child_count;
};

typedef struct fly_widget_tree {
    char               title[128];
    char              *raw_json;    /* verbatim JSON persisted to SQLite */
    fly_widget_node_t *root;
    uint32_t           next_uid;
    /* Indexed flat list of interactive nodes for fast hit-test & serialization */
    fly_widget_node_t **flat;
    size_t              flat_count;
    size_t              flat_cap;
    char                app_name[64];  /* owning FLY_MOD_UI mini-app name (for live in-place updates) */
    char                app_args[256];
    char                last_action_json[1024];
} fly_widget_tree_t;

/* Parse declarative JSON spec (e.g. from ```fly-ui fence or render_widget tool). */
fly_widget_tree_t *fly_widget_parse(const char *json, size_t len, char *err_buf, size_t err_size);
void               fly_widget_tree_free(void *ptr);

/* Serialize current state of all keyed interactive widgets + action name to JSON. */
fly_status_t       fly_widget_build_action_json(const fly_widget_tree_t *tree,
                                                const char *action_name,
                                                fly_buf_t *out);

/* Update slider value cleanly clamped & stepped from normalized 0..1 position. */
void               fly_widget_slider_set_norm(fly_widget_node_t *node, float norm);

/* Built-in demo widget JSON spec (exercises tabs, toggles, sliders, checkboxes, choices, sparkline, button). */
const char        *fly_widget_demo_json(void);

/* Headless unit self-test. */
bool               fly_widget_self_test(void);

#endif /* FLY_GUI_WIDGETS_H */
