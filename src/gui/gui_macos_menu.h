#ifndef FLY_GUI_MACOS_MENU_H
#define FLY_GUI_MACOS_MENU_H

#include <stdint.h>

typedef enum : uint32_t {
    FLY_MENU_NONE = 0,
    /* App menu */
    FLY_MENU_SETTINGS,
    /* File menu */
    FLY_MENU_NEW_SESSION,
    FLY_MENU_FORK_SESSION,
    FLY_MENU_OPEN_WORKSPACE,
    FLY_MENU_EXPORT,
    /* Edit menu */
    FLY_MENU_CUT,
    FLY_MENU_COPY,
    FLY_MENU_PASTE,
    FLY_MENU_SELECT_ALL,
    FLY_MENU_FIND_IN_SESSION,
    FLY_MENU_SEARCH_SESSIONS,
    FLY_MENU_CLEAR_STREAM,
    /* View menu */
    FLY_MENU_COMMAND_PALETTE,
    FLY_MENU_TOGGLE_SIDEBAR,
    FLY_MENU_TOGGLE_DRAWER,
    FLY_MENU_MAXIMIZE_DRAWER,
    FLY_MENU_CHANGES,
    FLY_MENU_FAVORITES,
    FLY_MENU_TREE,
    FLY_MENU_TOGGLE_SPLIT,
    FLY_MENU_MAXIMIZE_PANE,
    FLY_MENU_THEME_SYSTEM,
    FLY_MENU_THEME_DARK,
    FLY_MENU_THEME_LIGHT,
    FLY_MENU_VIBE_CRISP,
    FLY_MENU_VIBE_WARM,
    FLY_MENU_DEBUG_LOGS,
    FLY_MENU_HOT_RELOAD,
    /* Session menu */
    FLY_MENU_MODELS,
    FLY_MENU_COMPACT,
    FLY_MENU_TITLE,
    FLY_MENU_STATS,
    FLY_MENU_PLAN,
    FLY_MENU_MEMORY,
    FLY_MENU_MCP,
    FLY_MENU_LSP,
    FLY_MENU_GUARDRAILS,
    FLY_MENU_DELETE_SESSION,
    /* Window menu */
    FLY_MENU_PANE_1,
    FLY_MENU_PANE_2,
    FLY_MENU_PANE_3,
    FLY_MENU_PANE_4,
    /* Help menu */
    FLY_MENU_HELP,
    FLY_MENU_TOUR,
    FLY_MENU_EXTEND_DEMO,
    FLY_MENU_DOCS,
} fly_menu_action_t;

typedef void (*fly_menu_callback_t)(fly_menu_action_t action, void *ctx);

/* Installs the standard macOS NSMenu bar after SDL_CreateWindow(). No-op on non-macOS. */
void fly_macos_menu_install(fly_menu_callback_t cb, void *ctx);

#endif /* FLY_GUI_MACOS_MENU_H */
