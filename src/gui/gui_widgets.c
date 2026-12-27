#define _POSIX_C_SOURCE 200809L

#include "gui_widgets.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void copy_jstr(const fly_json_t *v, char *dst, size_t cap) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!v || v->kind != FLY_JSON_STRING || !v->as.string.ptr) return;
    size_t n = v->as.string.len;
    if (n >= cap) n = cap - 1;
    memcpy(dst, v->as.string.ptr, n);
    dst[n] = '\0';
}

static fly_widget_kind_t parse_kind(const char *t) {
    if (strcmp(t, "card") == 0) return FLY_W_CARD;
    if (strcmp(t, "row") == 0) return FLY_W_ROW;
    if (strcmp(t, "col") == 0) return FLY_W_COL;
    if (strcmp(t, "tabs") == 0) return FLY_W_TABS;
    if (strcmp(t, "heading") == 0) return FLY_W_HEADING;
    if (strcmp(t, "text") == 0) return FLY_W_TEXT;
    if (strcmp(t, "badge") == 0) return FLY_W_BADGE;
    if (strcmp(t, "button") == 0) return FLY_W_BUTTON;
    if (strcmp(t, "toggle") == 0) return FLY_W_TOGGLE;
    if (strcmp(t, "checkbox") == 0) return FLY_W_CHECKBOX;
    if (strcmp(t, "slider") == 0) return FLY_W_SLIDER;
    if (strcmp(t, "choice") == 0 || strcmp(t, "choice_group") == 0 || strcmp(t, "select") == 0) return FLY_W_CHOICE;
    if (strcmp(t, "sparkline") == 0) return FLY_W_SPARKLINE;
    return FLY_W_UNKNOWN;
}

static void flat_push(fly_widget_tree_t *tree, fly_widget_node_t *node) {
    if (tree->flat_count == tree->flat_cap) {
        size_t ncap = (tree->flat_cap == 0) ? 16 : tree->flat_cap * 2;
        fly_widget_node_t **nf = (fly_widget_node_t **)realloc(tree->flat, ncap * sizeof(*nf));
        if (!nf) return;
        tree->flat = nf;
        tree->flat_cap = ncap;
    }
    tree->flat[tree->flat_count++] = node;
}

static void node_free(fly_widget_node_t *n) {
    if (!n) return;
    for (size_t i = 0; i < n->option_count; i++) free(n->options[i]);
    free(n->options);
    free(n->vals);
    for (size_t i = 0; i < n->child_count; i++) node_free(n->children[i]);
    free(n->children);
    free(n);
}

void fly_widget_tree_free(void *ptr) {
    fly_widget_tree_t *t = (fly_widget_tree_t *)ptr;
    if (!t) return;
    node_free(t->root);
    free(t->flat);
    free(t->raw_json);
    free(t);
}

static fly_widget_node_t *parse_node(fly_widget_tree_t *tree, const fly_json_t *j, int depth, char *err_buf, size_t err_size) {
    if (depth > 16) {
        if (err_buf && err_size) snprintf(err_buf, err_size, "widget nesting exceeds depth 16");
        return nullptr;
    }
    if (!j || j->kind != FLY_JSON_OBJECT) {
        if (err_buf && err_size) snprintf(err_buf, err_size, "widget node must be a JSON object");
        return nullptr;
    }
    char type_buf[32] = { 0 };
    copy_jstr(fly_json_obj_get(j, "type"), type_buf, sizeof(type_buf));
    fly_widget_kind_t kind = parse_kind(type_buf);
    if (!type_buf[0] && j->as.object.len == 1 && j->as.object.items[0].val->kind == FLY_JSON_OBJECT) {
        /* Tolerate single-key wrapper like {"card": {"title": ..., "components": [...]}} emitted by LLMs. */
        const char *k = j->as.object.items[0].key;
        size_t kl = j->as.object.items[0].key_len;
        if (kl < sizeof(type_buf)) {
            memcpy(type_buf, k, kl);
            type_buf[kl] = '\0';
            fly_widget_kind_t wk = parse_kind(type_buf);
            if (wk != FLY_W_UNKNOWN) {
                kind = wk;
                j = j->as.object.items[0].val;
            }
        }
    }
    if (kind == FLY_W_UNKNOWN) {
        if (err_buf && err_size) snprintf(err_buf, err_size, "unknown widget type '%s'", type_buf);
        return nullptr;
    }

    fly_widget_node_t *n = (fly_widget_node_t *)calloc(1, sizeof(*n));
    if (!n) return nullptr;
    n->uid = tree->next_uid++;
    n->kind = kind;
    copy_jstr(fly_json_obj_get(j, "id"), n->id, sizeof(n->id));
    copy_jstr(fly_json_obj_get(j, "label"), n->label, sizeof(n->label));
    if (n->label[0] == '\0') copy_jstr(fly_json_obj_get(j, "text"), n->label, sizeof(n->label));
    if (n->label[0] == '\0') copy_jstr(fly_json_obj_get(j, "title"), n->label, sizeof(n->label));
    copy_jstr(fly_json_obj_get(j, "action"), n->action, sizeof(n->action));
    const fly_json_t *jsub = fly_json_obj_get(j, "submit");
    if (jsub && jsub->kind == FLY_JSON_BOOL) n->submit = jsub->as.boolean;
    copy_jstr(fly_json_obj_get(j, "tone"), n->tone, sizeof(n->tone));

    const fly_json_t *jv = fly_json_obj_get(j, "value");
    if (!jv) jv = fly_json_obj_get(j, "checked");
    if (!jv) jv = fly_json_obj_get(j, "default");
    if (jv) {
        if (jv->kind == FLY_JSON_BOOL) n->bool_val = jv->as.boolean;
        else if (jv->kind == FLY_JSON_NUMBER) {
            n->num_val = jv->as.number;
            n->int_val = (int)jv->as.number;
        }
    }
    const fly_json_t *jmin = fly_json_obj_get(j, "min");
    const fly_json_t *jmax = fly_json_obj_get(j, "max");
    const fly_json_t *jstep = fly_json_obj_get(j, "step");
    n->min_val = (jmin && jmin->kind == FLY_JSON_NUMBER) ? jmin->as.number : 0.0;
    n->max_val = (jmax && jmax->kind == FLY_JSON_NUMBER) ? jmax->as.number : 1.0;
    n->step_val = (jstep && jstep->kind == FLY_JSON_NUMBER && jstep->as.number > 0.0) ? jstep->as.number : 0.0;
    if (kind == FLY_W_SLIDER) {
        if (n->max_val <= n->min_val) n->max_val = n->min_val + 1.0;
        if (n->num_val < n->min_val) n->num_val = n->min_val;
        if (n->num_val > n->max_val) n->num_val = n->max_val;
    }

    const fly_json_t *jopts = fly_json_obj_get(j, "options");
    if (jopts && jopts->kind == FLY_JSON_ARRAY && jopts->as.array.len > 0) {
        n->option_count = jopts->as.array.len;
        n->options = (char **)calloc(n->option_count, sizeof(char *));
        for (size_t i = 0; i < n->option_count; i++) {
            char obuf[128] = { 0 };
            copy_jstr(jopts->as.array.items[i], obuf, sizeof(obuf));
            n->options[i] = strdup(obuf);
        }
        if (jv && jv->kind == FLY_JSON_STRING) {
            char sel[128] = { 0 };
            copy_jstr(jv, sel, sizeof(sel));
            for (size_t i = 0; i < n->option_count; i++) {
                if (strcmp(n->options[i], sel) == 0) { n->int_val = (int)i; break; }
            }
        }
        if (n->int_val < 0 || (size_t)n->int_val >= n->option_count) n->int_val = 0;
    }

    const fly_json_t *jvals = fly_json_obj_get(j, "values");
    if (jvals && jvals->kind == FLY_JSON_ARRAY && jvals->as.array.len > 0) {
        n->val_count = jvals->as.array.len;
        n->vals = (float *)calloc(n->val_count, sizeof(float));
        for (size_t i = 0; i < n->val_count; i++) {
            if (jvals->as.array.items[i]->kind == FLY_JSON_NUMBER) {
                n->vals[i] = (float)jvals->as.array.items[i]->as.number;
            }
        }
    }

    const fly_json_t *jch = fly_json_obj_get(j, "children");
    if (!jch) jch = fly_json_obj_get(j, "components");
    if (!jch) jch = fly_json_obj_get(j, "items");
    if (!jch) jch = fly_json_obj_get(j, "elements");
    if (jch && jch->kind == FLY_JSON_ARRAY && jch->as.array.len > 0) {
        n->children = (fly_widget_node_t **)calloc(jch->as.array.len, sizeof(fly_widget_node_t *));
        for (size_t i = 0; i < jch->as.array.len; i++) {
            fly_widget_node_t *child = parse_node(tree, jch->as.array.items[i], depth + 1, err_buf, err_size);
            if (!child) {
                node_free(n);
                return nullptr;
            }
            n->children[n->child_count++] = child;
        }
    }

    flat_push(tree, n);
    return n;
}

fly_widget_tree_t *fly_widget_parse(const char *json, size_t len, char *err_buf, size_t err_size) {
    if (!json || len == 0) {
        if (err_buf && err_size) snprintf(err_buf, err_size, "empty widget JSON");
        return nullptr;
    }
    fly_arena_t arena;
    fly_arena_init(&arena, 8192);
    fly_json_t *dom = nullptr;
    if (fly_json_parse(&arena, json, len, &dom, err_buf, err_size) != FLY_OK || !dom) {
        fly_arena_destroy(&arena);
        return nullptr;
    }

    fly_widget_tree_t *tree = (fly_widget_tree_t *)calloc(1, sizeof(*tree));
    if (!tree) {
        fly_arena_destroy(&arena);
        return nullptr;
    }
    tree->next_uid = 1;
    tree->raw_json = (char *)malloc(len + 1);
    if (tree->raw_json) {
        memcpy(tree->raw_json, json, len);
        tree->raw_json[len] = '\0';
    }
    copy_jstr(fly_json_obj_get(dom, "title"), tree->title, sizeof(tree->title));
    tree->root = parse_node(tree, dom, 0, err_buf, err_size);
    fly_arena_destroy(&arena);
    if (!tree->root) {
        fly_widget_tree_free(tree);
        return nullptr;
    }
    if (tree->title[0] == '\0' && tree->root->label[0] != '\0') {
        snprintf(tree->title, sizeof(tree->title), "%s", tree->root->label);
    }
    if (tree->title[0] == '\0') snprintf(tree->title, sizeof(tree->title), "Interactive Widget");
    return tree;
}

void fly_widget_slider_set_norm(fly_widget_node_t *node, float norm) {
    if (!node || node->kind != FLY_W_SLIDER) return;
    if (norm < 0.0f) norm = 0.0f;
    if (norm > 1.0f) norm = 1.0f;
    double v = node->min_val + (double)norm * (node->max_val - node->min_val);
    if (node->step_val > 0.0) {
        v = node->min_val + round((v - node->min_val) / node->step_val) * node->step_val;
    }
    if (v < node->min_val) v = node->min_val;
    if (v > node->max_val) v = node->max_val;
    node->num_val = v;
}

fly_status_t fly_widget_build_action_json(const fly_widget_tree_t *tree,
                                          const char *action_name,
                                          fly_buf_t *out) {
    if (!tree || !out) return FLY_ERR_INVALID_ARG;
    (void)fly_buf_append_cstr(out, "{\"type\":\"widget_action\",\"action\":");
    (void)fly_json_write_escaped_string(out, action_name ? action_name : "submit",
                                        action_name ? strlen(action_name) : 6);
    (void)fly_buf_append_cstr(out, ",\"values\":{");
    bool first = true;
    for (size_t i = 0; i < tree->flat_count; i++) {
        const fly_widget_node_t *n = tree->flat[i];
        if (n->id[0] == '\0') continue;
        if (n->kind != FLY_W_TOGGLE && n->kind != FLY_W_CHECKBOX &&
            n->kind != FLY_W_SLIDER && n->kind != FLY_W_CHOICE && n->kind != FLY_W_TABS) {
            continue;
        }
        if (!first) (void)fly_buf_append_ch(out, ',');
        first = false;
        (void)fly_json_write_escaped_string(out, n->id, strlen(n->id));
        (void)fly_buf_append_ch(out, ':');
        if (n->kind == FLY_W_TOGGLE || n->kind == FLY_W_CHECKBOX) {
            (void)fly_buf_append_cstr(out, n->bool_val ? "true" : "false");
        } else if (n->kind == FLY_W_SLIDER) {
            char nb[48];
            snprintf(nb, sizeof(nb), "%.4g", n->num_val);
            (void)fly_buf_append_cstr(out, nb);
        } else if ((n->kind == FLY_W_CHOICE || n->kind == FLY_W_TABS) &&
                   n->option_count > 0 && n->int_val >= 0 && (size_t)n->int_val < n->option_count) {
            const char *opt = n->options[n->int_val];
            (void)fly_json_write_escaped_string(out, opt, strlen(opt));
        } else {
            char ib[24];
            snprintf(ib, sizeof(ib), "%d", n->int_val);
            (void)fly_buf_append_cstr(out, ib);
        }
    }
    (void)fly_buf_append_cstr(out, "}}");
    return FLY_OK;
}

const char *fly_widget_demo_json(void) {
    return
        "{"
        "  \"type\":\"card\","
        "  \"title\":\"Agent & Indic Workspace Controls (fly-ui JSON -> Clay)\","
        "  \"children\":["
        "    {\"type\":\"tabs\",\"id\":\"active_tab\",\"options\":[\"Controls\",\"Indic Sample\"],\"children\":["
        "      {\"type\":\"col\",\"children\":["
        "        {\"type\":\"row\",\"children\":["
        "          {\"type\":\"toggle\",\"id\":\"lazy_tls\",\"label\":\"Lazy TLS CA load\",\"value\":true},"
        "          {\"type\":\"toggle\",\"id\":\"wal_mode\",\"label\":\"SQLite WAL + FTS5\",\"value\":true},"
        "          {\"type\":\"checkbox\",\"id\":\"indic_wrap\",\"label\":\"Indic cluster wrap\",\"value\":true}"
        "        ]},"
        "        {\"type\":\"slider\",\"id\":\"temperature\",\"label\":\"Temperature\",\"min\":0.0,\"max\":1.0,\"step\":0.05,\"value\":0.35},"
        "        {\"type\":\"slider\",\"id\":\"max_tokens\",\"label\":\"Max Tokens\",\"min\":512,\"max\":8192,\"step\":256,\"value\":4096},"
        "        {\"type\":\"choice\",\"id\":\"theme\",\"label\":\"Accent Palette\",\"options\":[\"Cobalt\",\"Emerald\",\"Amber\",\"Rose\"],\"value\":\"Emerald\"},"
        "        {\"type\":\"sparkline\",\"label\":\"Local Widget FPS / Token Trend\",\"values\":[18,24,21,32,38,34,44,49,47,56]},"
        "        {\"type\":\"row\",\"children\":["
        "          {\"type\":\"button\",\"id\":\"apply_btn\",\"label\":\"Apply Settings\",\"action\":\"apply_settings\",\"tone\":\"accent\"},"
        "          {\"type\":\"badge\",\"label\":\"Zero JS | Sandboxed C23\",\"tone\":\"green\"}"
        "        ]}"
        "      ]},"
        "      {\"type\":\"col\",\"children\":["
        "        {\"type\":\"heading\",\"label\":\"Complex Indic Scripts Inside Declarative Widgets\"},"
        "        {\"type\":\"text\",\"label\":\"ಕನ್ನಡ: ಸಂಯುಕ್ತಾಕ್ಷರ — ಕ್ಷ, ಜ್ಞ, ಸ್ತ್ರೀ, ಪ್ರಸಾದ್, ಒತ್ತಕ್ಷರ\"},"
        "        {\"type\":\"text\",\"label\":\"देवनागरी: संयुक्ताक्षर — क्ष, ज्ञ, श्री, प्रणाम, हिन्दी व्याकरण\"},"
        "        {\"type\":\"button\",\"label\":\"Send Widget Action\",\"action\":\"send_indic_ping\",\"tone\":\"green\"}"
        "      ]}"
        "    ]}"
        "  ]"
        "}";
}

bool fly_widget_self_test(void) {
    char err[128] = { 0 };
    const char *demo = fly_widget_demo_json();
    fly_widget_tree_t *t = fly_widget_parse(demo, strlen(demo), err, sizeof(err));
    if (!t) {
        fprintf(stderr, "[widget] demo parse failed: %s\n", err);
        return false;
    }

    /* Find slider & toggle and mutate state */
    fly_widget_node_t *temp = nullptr, *lazy = nullptr;
    for (size_t i = 0; i < t->flat_count; i++) {
        if (strcmp(t->flat[i]->id, "temperature") == 0) temp = t->flat[i];
        if (strcmp(t->flat[i]->id, "lazy_tls") == 0) lazy = t->flat[i];
    }
    if (!temp || !lazy) { fly_widget_tree_free(t); return false; }
    fly_widget_slider_set_norm(temp, 0.72f);
    lazy->bool_val = false;

    fly_buf_t out;
    fly_buf_init(&out);
    fly_status_t st = fly_widget_build_action_json(t, "apply_settings", &out);
    bool ok = (st == FLY_OK && out.data &&
               strstr(out.data, "\"action\":\"apply_settings\"") != nullptr &&
               strstr(out.data, "\"lazy_tls\":false") != nullptr &&
               strstr(out.data, "\"temperature\":0.7") != nullptr);
    fly_buf_free(&out);
    fly_widget_tree_free(t);
    if (!ok) { fprintf(stderr, "[widget] action JSON mismatch\n"); return false; }

    /* Malformed / unknown widget must reject safely */
    fly_widget_tree_t *bad = fly_widget_parse("{\"type\":\"eval_js\"}", 19, err, sizeof(err));
    if (bad != nullptr) { fly_widget_tree_free(bad); return false; }

    /* Tolerate real-world LLM shorthand: {"card":{"title":...,"components":[...]}} */
    const char *llm_shape =
        "{\"card\":{\"title\":\"Model Controls\",\"components\":["
        "{\"id\":\"stream\",\"type\":\"toggle\",\"label\":\"Stream\",\"value\":true},"
        "{\"id\":\"temp\",\"type\":\"slider\",\"label\":\"Temp\",\"min\":0,\"max\":1,\"step\":0.1,\"value\":0.7},"
        "{\"id\":\"mode\",\"type\":\"choice\",\"label\":\"Mode\",\"options\":[\"Fast\",\"Accurate\"],\"value\":\"Fast\"},"
        "{\"id\":\"apply\",\"type\":\"button\",\"label\":\"Apply\",\"action\":\"apply\",\"submit\":true}]}}";
    fly_widget_tree_t *lt = fly_widget_parse(llm_shape, strlen(llm_shape), err, sizeof(err));
    if (!lt) { fprintf(stderr, "[widget] llm_shape failed: %s\n", err); return false; }
    fly_widget_tree_free(lt);
    return true;
}
