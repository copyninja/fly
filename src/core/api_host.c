#include "fly/api.h"
#include "fly/runtime.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    fly_event_kind_t     kind;
    fly_event_handler_fn fn;
    void                *user_ctx;
    char                *owner;
} handler_entry_t;

struct fly_host_ext_state {
    handler_entry_t     *handlers;
    size_t               handlers_len;
    fly_agent_tool_t    *tools;
    char               **tool_owners;
    size_t               tools_len;
    fly_command_def_t   *commands;
    char               **cmd_owners;
    size_t               commands_len;
    fly_flag_def_t      *flags;
    char               **flag_owners;
    size_t               flags_len;
    fly_ui_widget_def_t *ui_widgets;
    char               **ui_owners;
    size_t               ui_widgets_len;
    char                *current_owner;
    fly_runtime_t       *runtime; /* optional; bound during session init */
};

static char *dup_owner(const fly_host_ext_state_t *st) {
    return (st && st->current_owner && st->current_owner[0]) ? fly_heap_strdup(st->current_owner) : nullptr;
}

static bool owner_eq(const char *a, const char *b) {
    return (a != nullptr && b != nullptr && strcmp(a, b) == 0);
}

static fly_status_t host_on(fly_api_t *api, fly_event_kind_t kind, fly_event_handler_fn fn, void *user_ctx) {
    if (api == nullptr || fn == nullptr || kind >= FLY_EV_COUNT) return FLY_ERR_INVALID_ARG;
    fly_host_ext_state_t *st = (fly_host_ext_state_t *)api->host_ctx;
    handler_entry_t *g = realloc(st->handlers, (st->handlers_len + 1) * sizeof(handler_entry_t));
    if (g == nullptr) return FLY_ERR_NO_MEMORY;
    st->handlers = g;
    st->handlers[st->handlers_len++] = (handler_entry_t){
        .kind = kind, .fn = fn, .user_ctx = user_ctx, .owner = dup_owner(st)
    };
    return FLY_OK;
}

static fly_status_t host_register_tool(fly_api_t *api, const fly_agent_tool_t *tool) {
    if (api == nullptr || tool == nullptr || tool->name == nullptr || tool->execute == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }
    fly_host_ext_state_t *st = (fly_host_ext_state_t *)api->host_ctx;
    fly_agent_tool_t *g = realloc(st->tools, (st->tools_len + 1) * sizeof(fly_agent_tool_t));
    char **og = realloc(st->tool_owners, (st->tools_len + 1) * sizeof(char *));
    if (g == nullptr || og == nullptr) {
        if (g != nullptr) st->tools = g;
        if (og != nullptr) st->tool_owners = og;
        return FLY_ERR_NO_MEMORY;
    }
    st->tools = g;
    st->tool_owners = og;

    fly_agent_tool_t copy = *tool;
    copy.name = fly_heap_strdup(tool->name);
    copy.label = fly_heap_strdup(tool->label != nullptr ? tool->label : tool->name);
    copy.description = fly_heap_strdup(tool->description != nullptr ? tool->description : "");
    copy.parameters_json = fly_heap_strdup(tool->parameters_json != nullptr ? tool->parameters_json : "{\"type\":\"object\"}");
    st->tools[st->tools_len] = copy;
    st->tool_owners[st->tools_len] = dup_owner(st);
    st->tools_len++;
    return FLY_OK;
}

static fly_status_t host_register_command(fly_api_t *api, const fly_command_def_t *cmd) {
    if (api == nullptr || cmd == nullptr || cmd->name == nullptr || cmd->handler == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }
    fly_host_ext_state_t *st = (fly_host_ext_state_t *)api->host_ctx;
    fly_command_def_t *g = realloc(st->commands, (st->commands_len + 1) * sizeof(fly_command_def_t));
    char **og = realloc(st->cmd_owners, (st->commands_len + 1) * sizeof(char *));
    if (g == nullptr || og == nullptr) {
        if (g != nullptr) st->commands = g;
        if (og != nullptr) st->cmd_owners = og;
        return FLY_ERR_NO_MEMORY;
    }
    st->commands = g;
    st->cmd_owners = og;
    fly_command_def_t copy = *cmd;
    copy.name = fly_heap_strdup(cmd->name);
    copy.description = fly_heap_strdup(cmd->description != nullptr ? cmd->description : "");
    st->commands[st->commands_len] = copy;
    st->cmd_owners[st->commands_len] = dup_owner(st);
    st->commands_len++;
    return FLY_OK;
}

static fly_status_t host_register_flag(fly_api_t *api, const fly_flag_def_t *flag) {
    if (api == nullptr || flag == nullptr || flag->name == nullptr) return FLY_ERR_INVALID_ARG;
    fly_host_ext_state_t *st = (fly_host_ext_state_t *)api->host_ctx;
    fly_flag_def_t *g = realloc(st->flags, (st->flags_len + 1) * sizeof(fly_flag_def_t));
    char **og = realloc(st->flag_owners, (st->flags_len + 1) * sizeof(char *));
    if (g == nullptr || og == nullptr) {
        if (g != nullptr) st->flags = g;
        if (og != nullptr) st->flag_owners = og;
        return FLY_ERR_NO_MEMORY;
    }
    st->flags = g;
    st->flag_owners = og;
    fly_flag_def_t copy = *flag;
    copy.name = fly_heap_strdup(flag->name);
    copy.description = fly_heap_strdup(flag->description != nullptr ? flag->description : "");
    copy.default_str = flag->default_str != nullptr ? fly_heap_strdup(flag->default_str) : nullptr;
    st->flags[st->flags_len] = copy;
    st->flag_owners[st->flags_len] = dup_owner(st);
    st->flags_len++;
    return FLY_OK;
}

static fly_status_t host_register_ui_widget(fly_api_t *api, const fly_ui_widget_def_t *widget) {
    if (api == nullptr || widget == nullptr || widget->name == nullptr || widget->render_json == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }
    fly_host_ext_state_t *st = (fly_host_ext_state_t *)api->host_ctx;
    fly_ui_widget_def_t *g = realloc(st->ui_widgets, (st->ui_widgets_len + 1) * sizeof(fly_ui_widget_def_t));
    char **og = realloc(st->ui_owners, (st->ui_widgets_len + 1) * sizeof(char *));
    if (g == nullptr || og == nullptr) {
        if (g != nullptr) st->ui_widgets = g;
        if (og != nullptr) st->ui_owners = og;
        return FLY_ERR_NO_MEMORY;
    }
    st->ui_widgets = g;
    st->ui_owners = og;
    fly_ui_widget_def_t copy = *widget;
    copy.name = fly_heap_strdup(widget->name);
    copy.title = fly_heap_strdup(widget->title != nullptr ? widget->title : widget->name);
    copy.description = fly_heap_strdup(widget->description != nullptr ? widget->description : "");
    st->ui_widgets[st->ui_widgets_len] = copy;
    st->ui_owners[st->ui_widgets_len] = dup_owner(st);
    st->ui_widgets_len++;
    return FLY_OK;
}

static fly_status_t host_append_entry(fly_api_t *api, const char *custom_type, const char *text_body, const char *payload_json) {
    fly_host_ext_state_t *st = (fly_host_ext_state_t *)api->host_ctx;
    if (st->runtime == nullptr || st->runtime->store == nullptr) return FLY_ERR_UNSUPPORTED;
    fly_entry_record_t e = {};
    snprintf(e.session_id, sizeof(e.session_id), "%s", st->runtime->session.id);
    snprintf(e.parent_id, sizeof(e.parent_id), "%s", st->runtime->last_entry_id);
    e.kind = FLY_ENTRY_CUSTOM;
    e.custom_type = custom_type != nullptr ? fly_heap_strdup(custom_type) : nullptr;
    e.text_body = text_body != nullptr ? fly_heap_strdup(text_body) : nullptr;
    e.payload = payload_json != nullptr ? fly_heap_strdup(payload_json) : nullptr;
    fly_status_t rs = fly_store_entry_append(st->runtime->store, &e);
    if (rs == FLY_OK) {
        snprintf(st->runtime->last_entry_id, sizeof(st->runtime->last_entry_id), "%s", e.id);
    }
    fly_entry_record_free(&e);
    return rs;
}

static fly_status_t host_set_session_name(fly_api_t *api, const char *name) {
    fly_host_ext_state_t *st = (fly_host_ext_state_t *)api->host_ctx;
    if (st->runtime == nullptr || st->runtime->store == nullptr || name == nullptr) return FLY_ERR_INVALID_ARG;
    fly_status_t rs = fly_store_session_set_name(st->runtime->store, st->runtime->session.id, name);
    if (rs == FLY_OK) snprintf(st->runtime->session.name, sizeof(st->runtime->session.name), "%s", name);
    return rs;
}

static const char *host_get_session_name(const fly_api_t *api) {
    const fly_host_ext_state_t *st = (const fly_host_ext_state_t *)api->host_ctx;
    return st->runtime != nullptr ? st->runtime->session.name : "";
}

static const char *host_get_cwd(const fly_api_t *api) {
    const fly_host_ext_state_t *st = (const fly_host_ext_state_t *)api->host_ctx;
    return st->runtime != nullptr ? st->runtime->cwd : ".";
}

static const fly_toml_doc_t *host_get_config(const fly_api_t *api) {
    const fly_host_ext_state_t *st = (const fly_host_ext_state_t *)api->host_ctx;
    return st->runtime != nullptr ? &st->runtime->config : nullptr;
}

fly_host_ext_state_t *fly_host_ext_create(void) {
    return calloc(1, sizeof(fly_host_ext_state_t));
}

void fly_host_ext_destroy(fly_host_ext_state_t *st) {
    if (st == nullptr) return;
    for (size_t i = 0; i < st->handlers_len; ++i) free(st->handlers[i].owner);
    free(st->handlers);
    for (size_t i = 0; i < st->tools_len; ++i) {
        free((void *)st->tools[i].name);
        free((void *)st->tools[i].label);
        free((void *)st->tools[i].description);
        free((void *)st->tools[i].parameters_json);
        if (st->tool_owners) free(st->tool_owners[i]);
    }
    free(st->tools);
    free(st->tool_owners);
    for (size_t i = 0; i < st->commands_len; ++i) {
        free((void *)st->commands[i].name);
        free((void *)st->commands[i].description);
        if (st->cmd_owners) free(st->cmd_owners[i]);
    }
    free(st->commands);
    free(st->cmd_owners);
    for (size_t i = 0; i < st->flags_len; ++i) {
        free((void *)st->flags[i].name);
        free((void *)st->flags[i].description);
        free((void *)st->flags[i].default_str);
        if (st->flag_owners) free(st->flag_owners[i]);
    }
    free(st->flags);
    free(st->flag_owners);
    for (size_t i = 0; i < st->ui_widgets_len; ++i) {
        free((void *)st->ui_widgets[i].name);
        free((void *)st->ui_widgets[i].title);
        free((void *)st->ui_widgets[i].description);
        if (st->ui_owners) free(st->ui_owners[i]);
    }
    free(st->ui_widgets);
    free(st->ui_owners);
    free(st->current_owner);
    free(st);
}

void fly_host_ext_set_owner(fly_host_ext_state_t *st, const char *owner) {
    if (st == nullptr) return;
    free(st->current_owner);
    st->current_owner = (owner != nullptr && owner[0] != '\0') ? fly_heap_strdup(owner) : nullptr;
}

void fly_host_ext_unregister_owner(fly_host_ext_state_t *st, const char *owner) {
    if (st == nullptr || owner == nullptr || owner[0] == '\0') return;
    size_t w = 0;
    for (size_t i = 0; i < st->handlers_len; ++i) {
        if (owner_eq(st->handlers[i].owner, owner)) {
            free(st->handlers[i].owner);
        } else {
            st->handlers[w++] = st->handlers[i];
        }
    }
    st->handlers_len = w;

    w = 0;
    for (size_t i = 0; i < st->tools_len; ++i) {
        if (st->tool_owners && owner_eq(st->tool_owners[i], owner)) {
            free((void *)st->tools[i].name);
            free((void *)st->tools[i].label);
            free((void *)st->tools[i].description);
            free((void *)st->tools[i].parameters_json);
            free(st->tool_owners[i]);
        } else {
            st->tools[w] = st->tools[i];
            if (st->tool_owners) st->tool_owners[w] = st->tool_owners[i];
            w++;
        }
    }
    st->tools_len = w;

    w = 0;
    for (size_t i = 0; i < st->commands_len; ++i) {
        if (st->cmd_owners && owner_eq(st->cmd_owners[i], owner)) {
            free((void *)st->commands[i].name);
            free((void *)st->commands[i].description);
            free(st->cmd_owners[i]);
        } else {
            st->commands[w] = st->commands[i];
            if (st->cmd_owners) st->cmd_owners[w] = st->cmd_owners[i];
            w++;
        }
    }
    st->commands_len = w;

    w = 0;
    for (size_t i = 0; i < st->flags_len; ++i) {
        if (st->flag_owners && owner_eq(st->flag_owners[i], owner)) {
            free((void *)st->flags[i].name);
            free((void *)st->flags[i].description);
            free((void *)st->flags[i].default_str);
            free(st->flag_owners[i]);
        } else {
            st->flags[w] = st->flags[i];
            if (st->flag_owners) st->flag_owners[w] = st->flag_owners[i];
            w++;
        }
    }
    st->flags_len = w;

    w = 0;
    for (size_t i = 0; i < st->ui_widgets_len; ++i) {
        if (st->ui_owners && owner_eq(st->ui_owners[i], owner)) {
            free((void *)st->ui_widgets[i].name);
            free((void *)st->ui_widgets[i].title);
            free((void *)st->ui_widgets[i].description);
            free(st->ui_owners[i]);
        } else {
            st->ui_widgets[w] = st->ui_widgets[i];
            if (st->ui_owners) st->ui_owners[w] = st->ui_owners[i];
            w++;
        }
    }
    st->ui_widgets_len = w;
}

void fly_host_ext_bind_api(fly_api_t *api, fly_host_ext_state_t *st) {
    *api = (fly_api_t){
        .api_version = 1u,
        .host_ctx = st,
        .on = host_on,
        .register_tool = host_register_tool,
        .register_command = host_register_command,
        .register_flag = host_register_flag,
        .register_ui_widget = host_register_ui_widget,
        .append_entry = host_append_entry,
        .set_session_name = host_set_session_name,
        .get_session_name = host_get_session_name,
        .get_cwd = host_get_cwd,
        .get_config = host_get_config,
    };
}

void fly_host_ext_bind_runtime(fly_host_ext_state_t *st, void *runtime_ptr) {
    if (st != nullptr) st->runtime = (fly_runtime_t *)runtime_ptr;
}

fly_status_t fly_host_dispatch(fly_host_ext_state_t *st, fly_event_kind_t kind, void *event_data) {
    if (st == nullptr) return FLY_OK;
    for (size_t i = 0; i < st->handlers_len; ++i) {
        if (st->handlers[i].kind != kind) continue;
        fly_status_t rs = st->handlers[i].fn(kind, event_data, st->handlers[i].user_ctx);
        if (rs != FLY_OK) return rs;
    }
    return FLY_OK;
}

size_t fly_host_tool_count(const fly_host_ext_state_t *st) {
    return st != nullptr ? st->tools_len : 0;
}

const fly_agent_tool_t *fly_host_tool_at(const fly_host_ext_state_t *st, size_t idx) {
    if (st == nullptr || idx >= st->tools_len) return nullptr;
    return &st->tools[idx];
}

const fly_command_def_t *fly_host_find_command(const fly_host_ext_state_t *st, const char *name) {
    if (st == nullptr || name == nullptr) return nullptr;
    for (size_t i = 0; i < st->commands_len; ++i) {
        if (strcmp(st->commands[i].name, name) == 0) return &st->commands[i];
    }
    return nullptr;
}

size_t fly_host_command_count(const fly_host_ext_state_t *st) {
    return st != nullptr ? st->commands_len : 0;
}

const fly_command_def_t *fly_host_command_at(const fly_host_ext_state_t *st, size_t idx) {
    if (st == nullptr || idx >= st->commands_len) return nullptr;
    return &st->commands[idx];
}

size_t fly_host_ui_widget_count(const fly_host_ext_state_t *st) {
    return st != nullptr ? st->ui_widgets_len : 0;
}

const fly_ui_widget_def_t *fly_host_ui_widget_at(const fly_host_ext_state_t *st, size_t idx) {
    if (st == nullptr || idx >= st->ui_widgets_len) return nullptr;
    return &st->ui_widgets[idx];
}

const fly_ui_widget_def_t *fly_host_ui_widget_find(const fly_host_ext_state_t *st, const char *name) {
    if (st == nullptr || name == nullptr || !name[0]) return nullptr;
    for (size_t i = 0; i < st->ui_widgets_len; ++i) {
        if (st->ui_widgets[i].name != nullptr && strcmp(st->ui_widgets[i].name, name) == 0) {
            return &st->ui_widgets[i];
        }
    }
    return nullptr;
}
