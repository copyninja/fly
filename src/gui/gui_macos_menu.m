#import "gui_macos_menu.h"

#import <Cocoa/Cocoa.h>

@interface FlyMenuTarget : NSObject
@property (nonatomic, assign) fly_menu_callback_t callback;
@property (nonatomic, assign) void *ctx;
- (void)dispatchMenuItem:(NSMenuItem *)sender;
@end

static bool is_sdl_handled_shortcut(fly_menu_action_t action) {
    switch (action) {
        case FLY_MENU_NEW_SESSION:
        case FLY_MENU_CUT:
        case FLY_MENU_COPY:
        case FLY_MENU_PASTE:
        case FLY_MENU_SELECT_ALL:
        case FLY_MENU_FIND_IN_SESSION:
        case FLY_MENU_SEARCH_SESSIONS:
        case FLY_MENU_COMMAND_PALETTE:
        case FLY_MENU_TOGGLE_SIDEBAR:
        case FLY_MENU_TOGGLE_DRAWER:
        case FLY_MENU_MAXIMIZE_DRAWER:
        case FLY_MENU_MAXIMIZE_PANE:
        case FLY_MENU_HOT_RELOAD:
        case FLY_MENU_PANE_1:
        case FLY_MENU_PANE_2:
        case FLY_MENU_PANE_3:
        case FLY_MENU_PANE_4:
            return true;
        default:
            return false;
    }
}

@implementation FlyMenuTarget
- (void)dispatchMenuItem:(NSMenuItem *)sender {
    /*
     * SDL3 Cocoa_DispatchEvent() sends SDL_EVENT_KEY_DOWN before [super sendEvent:]
     * runs [NSMenu performKeyEquivalent:], so shortcuts already handled in SDL_EVENT_KEY_DOWN
     * would otherwise fire twice (e.g. Cmd+V pasting API keys back-to-back).
     */
    NSEvent *ev = [NSApp currentEvent];
    if (ev != nil && ev.type == NSEventTypeKeyDown &&
        is_sdl_handled_shortcut((fly_menu_action_t)sender.tag)) {
        return;
    }
    if (self.callback != NULL) {
        self.callback((fly_menu_action_t)sender.tag, self.ctx);
    }
}
@end

static FlyMenuTarget *g_menu_target = nil;

static NSMenuItem *add_action(NSMenu *menu, NSString *title, NSString *key,
                              NSEventModifierFlags mods, fly_menu_action_t action) {
    NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:title
                                                  action:@selector(dispatchMenuItem:)
                                           keyEquivalent:(key ? key : @"")];
    item.target = g_menu_target;
    item.tag = (NSInteger)action;
    if (key != nil && key.length > 0) {
        item.keyEquivalentModifierMask = mods;
    }
    [menu addItem:item];
    return item;
}

static NSMenuItem *add_std(NSMenu *menu, NSString *title, SEL sel,
                           NSString *key, NSEventModifierFlags mods) {
    NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:title
                                                  action:sel
                                           keyEquivalent:(key ? key : @"")];
    if (key != nil && key.length > 0) {
        item.keyEquivalentModifierMask = mods;
    }
    [menu addItem:item];
    return item;
}

static NSMenu *add_submenu(NSMenu *parent, NSString *title) {
    NSMenuItem *holder = [[NSMenuItem alloc] initWithTitle:title action:nil keyEquivalent:@""];
    NSMenu *sub = [[NSMenu alloc] initWithTitle:title];
    holder.submenu = sub;
    [parent addItem:holder];
    return sub;
}

void fly_macos_menu_install(fly_menu_callback_t cb, void *ctx) {
    @autoreleasepool {
        if (NSApp == nil) return;

        g_menu_target = [[FlyMenuTarget alloc] init];
        g_menu_target.callback = cb;
        g_menu_target.ctx = ctx;

        const NSEventModifierFlags cmd = NSEventModifierFlagCommand;
        const NSEventModifierFlags opt = NSEventModifierFlagOption;
        const NSEventModifierFlags shift = NSEventModifierFlagShift;
        const NSEventModifierFlags ctrl = NSEventModifierFlagControl;

        NSMenu *mainMenu = [[NSMenu alloc] initWithTitle:@"MainMenu"];

        /* --- App Menu (fly) --- */
        NSMenu *appMenu = add_submenu(mainMenu, @"fly");
        add_std(appMenu, @"About fly", @selector(orderFrontStandardAboutPanel:), @"", 0);
        [appMenu addItem:[NSMenuItem separatorItem]];
        add_action(appMenu, @"Settings…", @",", cmd, FLY_MENU_SETTINGS);
        [appMenu addItem:[NSMenuItem separatorItem]];
        NSMenu *servicesMenu = add_submenu(appMenu, @"Services");
        [NSApp setServicesMenu:servicesMenu];
        [appMenu addItem:[NSMenuItem separatorItem]];
        add_std(appMenu, @"Hide fly", @selector(hide:), @"h", cmd);
        add_std(appMenu, @"Hide Others", @selector(hideOtherApplications:), @"h", cmd | opt);
        add_std(appMenu, @"Show All", @selector(unhideAllApplications:), @"", 0);
        [appMenu addItem:[NSMenuItem separatorItem]];
        add_std(appMenu, @"Quit fly", @selector(terminate:), @"q", cmd);

        /* --- File Menu --- */
        NSMenu *fileMenu = add_submenu(mainMenu, @"File");
        add_action(fileMenu, @"New Session", @"n", cmd, FLY_MENU_NEW_SESSION);
        add_action(fileMenu, @"Fork Session", @"", 0, FLY_MENU_FORK_SESSION);
        [fileMenu addItem:[NSMenuItem separatorItem]];
        add_action(fileMenu, @"Open Workspace Folder…", @"", 0, FLY_MENU_OPEN_WORKSPACE);
        add_action(fileMenu, @"Export Session…", @"e", cmd, FLY_MENU_EXPORT);
        [fileMenu addItem:[NSMenuItem separatorItem]];
        add_std(fileMenu, @"Close Window", @selector(performClose:), @"w", cmd);

        /* --- Edit Menu --- */
        NSMenu *editMenu = add_submenu(mainMenu, @"Edit");
        add_action(editMenu, @"Cut", @"x", cmd, FLY_MENU_CUT);
        add_action(editMenu, @"Copy", @"c", cmd, FLY_MENU_COPY);
        add_action(editMenu, @"Paste", @"v", cmd, FLY_MENU_PASTE);
        add_action(editMenu, @"Select All", @"a", cmd, FLY_MENU_SELECT_ALL);
        [editMenu addItem:[NSMenuItem separatorItem]];
        add_action(editMenu, @"Find in Session…", @"f", cmd | shift, FLY_MENU_FIND_IN_SESSION);
        add_action(editMenu, @"Search All Sessions…", @"f", cmd, FLY_MENU_SEARCH_SESSIONS);
        [editMenu addItem:[NSMenuItem separatorItem]];
        add_action(editMenu, @"Clear Stream", @"", 0, FLY_MENU_CLEAR_STREAM);

        /* --- View Menu --- */
        NSMenu *viewMenu = add_submenu(mainMenu, @"View");
        add_action(viewMenu, @"Command Palette…", @"k", cmd, FLY_MENU_COMMAND_PALETTE);
        [viewMenu addItem:[NSMenuItem separatorItem]];
        add_action(viewMenu, @"Toggle Outline", @"b", cmd, FLY_MENU_TOGGLE_SIDEBAR);
        add_action(viewMenu, @"Toggle Artifact Drawer", @"b", cmd | opt, FLY_MENU_TOGGLE_DRAWER);
        add_action(viewMenu, @"Maximize / Restore Drawer", @"b", cmd | opt | shift, FLY_MENU_MAXIMIZE_DRAWER);
        add_action(viewMenu, @"Workspace Changes", @"", 0, FLY_MENU_CHANGES);
        add_action(viewMenu, @"Favorites", @"", 0, FLY_MENU_FAVORITES);
        add_action(viewMenu, @"Session Branch Tree", @"", 0, FLY_MENU_TREE);
        add_action(viewMenu, @"Debug Logs", @"", 0, FLY_MENU_DEBUG_LOGS);
        add_action(viewMenu, @"Hot Reload & Rebuild", @"r", cmd | shift, FLY_MENU_HOT_RELOAD);
        [viewMenu addItem:[NSMenuItem separatorItem]];
        add_action(viewMenu, @"Toggle 2×2 Split", @"", 0, FLY_MENU_TOGGLE_SPLIT);
        add_action(viewMenu, @"Maximize / Restore Active Pane", @"\r", cmd | shift, FLY_MENU_MAXIMIZE_PANE);
        [viewMenu addItem:[NSMenuItem separatorItem]];
        NSMenu *themeMenu = add_submenu(viewMenu, @"Theme");
        add_action(themeMenu, @"System", @"", 0, FLY_MENU_THEME_SYSTEM);
        add_action(themeMenu, @"Dark", @"", 0, FLY_MENU_THEME_DARK);
        add_action(themeMenu, @"Light", @"", 0, FLY_MENU_THEME_LIGHT);
        NSMenu *vibeMenu = add_submenu(viewMenu, @"Visual Vibe");
        add_action(vibeMenu, @"Crisp", @"", 0, FLY_MENU_VIBE_CRISP);
        add_action(vibeMenu, @"Warm", @"", 0, FLY_MENU_VIBE_WARM);
        [viewMenu addItem:[NSMenuItem separatorItem]];
        add_std(viewMenu, @"Enter Full Screen", @selector(toggleFullScreen:), @"f", cmd | ctrl);

        /* --- Session Menu --- */
        NSMenu *sessionMenu = add_submenu(mainMenu, @"Session");
        add_action(sessionMenu, @"Switch Model…", @"", 0, FLY_MENU_MODELS);
        add_action(sessionMenu, @"Compact Context", @"", 0, FLY_MENU_COMPACT);
        add_action(sessionMenu, @"Auto-Title Session", @"", 0, FLY_MENU_TITLE);
        add_action(sessionMenu, @"Usage & Cost Stats", @"", 0, FLY_MENU_STATS);
        [sessionMenu addItem:[NSMenuItem separatorItem]];
        add_action(sessionMenu, @"Active Plan", @"", 0, FLY_MENU_PLAN);
        add_action(sessionMenu, @"Cross-Session Memory", @"", 0, FLY_MENU_MEMORY);
        add_action(sessionMenu, @"Connected MCP Servers", @"", 0, FLY_MENU_MCP);
        add_action(sessionMenu, @"Connected LSP Servers", @"", 0, FLY_MENU_LSP);
        add_action(sessionMenu, @"Guardrails", @"", 0, FLY_MENU_GUARDRAILS);
        [sessionMenu addItem:[NSMenuItem separatorItem]];
        add_action(sessionMenu, @"Delete Current Session", @"", 0, FLY_MENU_DELETE_SESSION);

        /* --- Window Menu --- */
        NSMenu *windowMenu = add_submenu(mainMenu, @"Window");
        add_std(windowMenu, @"Minimize", @selector(performMiniaturize:), @"m", cmd);
        add_std(windowMenu, @"Zoom", @selector(performZoom:), @"", 0);
        [windowMenu addItem:[NSMenuItem separatorItem]];
        add_action(windowMenu, @"Pane 1", @"1", cmd, FLY_MENU_PANE_1);
        add_action(windowMenu, @"Pane 2", @"2", cmd, FLY_MENU_PANE_2);
        add_action(windowMenu, @"Pane 3", @"3", cmd, FLY_MENU_PANE_3);
        add_action(windowMenu, @"Pane 4", @"4", cmd, FLY_MENU_PANE_4);
        [windowMenu addItem:[NSMenuItem separatorItem]];
        add_std(windowMenu, @"Bring All to Front", @selector(arrangeInFront:), @"", 0);
        [NSApp setWindowsMenu:windowMenu];

        /* --- Help Menu --- */
        NSMenu *helpMenu = add_submenu(mainMenu, @"Help");
        add_action(helpMenu, @"fly Quick Reference", @"", 0, FLY_MENU_HELP);
        add_action(helpMenu, @"Interactive Tour", @"", 0, FLY_MENU_TOUR);
        add_action(helpMenu, @"Self-Extend & Rebuild Guide", @"", 0, FLY_MENU_EXTEND_DEMO);
        [helpMenu addItem:[NSMenuItem separatorItem]];
        add_action(helpMenu, @"Browse Embedded Docs", @"", 0, FLY_MENU_DOCS);
        [NSApp setHelpMenu:helpMenu];

        [NSApp setMainMenu:mainMenu];
    }
}
