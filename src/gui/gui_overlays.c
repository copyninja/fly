#include "gui_internal.h"
#include "gui_syntax.h"

#include <math.h>
#include <stdio.h>

void gui_draw_overlays(gui_app_t *app, const gui_theme_t *th, float stream_inner_w) {
    const Clay_Color bg = th->bg, card = th->card, card_hi = th->card_hi, err_bg = th->err_bg;
    const Clay_Color border = th->border, accent = th->accent, accent_bg = th->accent_bg;
    const Clay_Color green = th->green, amber = th->amber, red = th->red, text_hi = th->text_hi, text_dim = th->text_dim;
    (void)bg; (void)card; (void)card_hi; (void)err_bg; (void)border;
    (void)accent; (void)accent_bg; (void)green; (void)amber; (void)red; (void)text_hi; (void)text_dim;

    /* --- Find-in-Session Floating Bar (Cmd+Shift+F or /find) --- */
    if (app->find.open) {
        char cnt_lbl[32];
        if (app->find.query_len == 0) snprintf(cnt_lbl, sizeof(cnt_lbl), "0 / 0");
        else if (app->find.match_count == 0) snprintf(cnt_lbl, sizeof(cnt_lbl), "no hits");
        else snprintf(cnt_lbl, sizeof(cnt_lbl), "%d / %zu", app->find.selected + 1, app->find.match_count);

        CLAY({
            .id = CLAY_ID("FindBar"),
            .layout = {
                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                .sizing = { CLAY_SIZING_FIXED(390), CLAY_SIZING_FIT(0) },
                .padding = { 10, 10, 8, 8 },
                .childGap = 6,
                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
            },
            .backgroundColor = card,
            .cornerRadius = CLAY_CORNER_RADIUS(10),
            .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
            .floating = {
                .attachTo = CLAY_ATTACH_TO_ROOT,
                .attachPoints = { .element = CLAY_ATTACH_POINT_RIGHT_TOP, .parent = CLAY_ATTACH_POINT_RIGHT_TOP },
                .offset = { -20, 58 },
                .zIndex = 95,
            },
        }) {
            CLAY({
                .id = CLAY_ID("FindInput"),
                .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(28) }, .padding = { 8, 8, 4, 4 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                .backgroundColor = bg,
                .cornerRadius = CLAY_CORNER_RADIUS(6),
                .border = { .color = (app->focus == FOCUS_FIND) ? accent : border, .width = { 1, 1, 1, 1, 0 } },
            }) {
                CLAY_TEXT(str_arena_cstr(&app->sarena, app->find.query_len ? app->find.query : "Find in session..."),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 12, .textColor = app->find.query_len ? text_hi : text_dim }));
            }
            CLAY_TEXT(str_arena_cstr(&app->sarena, cnt_lbl),
                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
            CLAY({
                .id = CLAY_ID("FindPrevBtn"),
                .layout = { .padding = { 7, 7, 7, 7 } },
                .backgroundColor = Clay_Hovered() ? card_hi : bg,
                .cornerRadius = CLAY_CORNER_RADIUS(4),
            }) { emit_ui_icon(app, FLY_ICON_CHEVRON_UP, 12.0f, text_dim); }
            CLAY({
                .id = CLAY_ID("FindNextBtn"),
                .layout = { .padding = { 7, 7, 7, 7 } },
                .backgroundColor = Clay_Hovered() ? card_hi : bg,
                .cornerRadius = CLAY_CORNER_RADIUS(4),
            }) { emit_ui_icon(app, FLY_ICON_CHEVRON_DOWN, 12.0f, text_dim); }
            CLAY({
                .id = CLAY_ID("FindCloseBtn"),
                .layout = { .padding = { 7, 7, 7, 7 } },
                .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                .cornerRadius = CLAY_CORNER_RADIUS(4),
            }) { emit_ui_icon(app, FLY_ICON_CLOSE, 12.0f, text_dim); }
        }
    }

        /* --- Remote SSH Directory Picker Modal (Option A: fs_list_dirs) --- */
        if (app->show_remote_dirs && app->remote_conn) {
            CLAY({
                .id = CLAY_ID("RemoteDirOverlay"),
                .layout = {
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    .sizing = { CLAY_SIZING_FIXED(540), CLAY_SIZING_FIT(0) },
                    .padding = { 18, 18, 16, 16 },
                    .childGap = 10,
                },
                .backgroundColor = card,
                .cornerRadius = CLAY_CORNER_RADIUS(12),
                .floating = {
                    .attachTo = CLAY_ATTACH_TO_ROOT,
                    .attachPoints = { .element = CLAY_ATTACH_POINT_CENTER_CENTER, .parent = CLAY_ATTACH_POINT_CENTER_CENTER },
                    .zIndex = 58,
                },
            }) {
                CLAY({
                    .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                }) {
                    CLAY_TEXT(CLAY_STRING("Remote Folder"),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 16, .textColor = text_hi }));
                    CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                    CLAY({
                        .id = CLAY_ID("RemDirClose"),
                        .layout = { .padding = { 8, 8, 4, 4 } },
                        .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                        .cornerRadius = CLAY_CORNER_RADIUS(6),
                    }) { emit_ui_icon(app, FLY_ICON_CLOSE, 12.0f, text_dim); }
                }
                CLAY({
                    .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                }) {
                    CLAY({
                        .id = CLAY_ID("RemDirUp"),
                        .layout = { .padding = { 10, 10, 6, 6 } },
                        .backgroundColor = Clay_Hovered() ? card_hi : bg,
                        .cornerRadius = CLAY_CORNER_RADIUS(6),
                    }) { CLAY_TEXT(CLAY_STRING("↑ Up"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = accent })); }
                    CLAY({
                        .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(30) }, .padding = { 10, 10, 0, 0 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                        .backgroundColor = bg,
                        .cornerRadius = CLAY_CORNER_RADIUS(6),
                    }) {
                        CLAY_TEXT(str_arena_cstr(&app->sarena, app->remote_dirs.path[0] ? app->remote_dirs.path : "~"),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_hi, .wrapMode = CLAY_TEXT_WRAP_NONE }));
                    }
                }
                if (app->remote_dirs_err[0]) {
                    CLAY_TEXT(str_arena_cstr(&app->sarena, app->remote_dirs_err),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 12, .textColor = red }));
                }
                CLAY({
                    .id = CLAY_ID("RemDirList"),
                    .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(260) }, .childGap = 2 },
                    .clip = { .vertical = true, .childOffset = Clay_GetScrollOffset() },
                }) {
                    if (app->remote_dirs.count == 0) {
                        CLAY({ .layout = { .padding = { 10, 10, 8, 8 } } }) {
                            CLAY_TEXT(str_arena_cstr(&app->sarena, app->remote_busy ? "Loading remote folders..." : "No subdirectories"),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 12, .textColor = text_dim }));
                        }
                    } else {
                        for (size_t di = 0; di < app->remote_dirs.count; di++) {
                            const fly_remote_dir_entry_t *de = &app->remote_dirs.dirs[di];
                            CLAY({
                                .id = CLAY_IDI("RemDirRow", (uint32_t)di),
                                .layout = {
                                    .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(28) },
                                    .padding = { 10, 10, 0, 0 },
                                    .childGap = 8,
                                    .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                },
                                .backgroundColor = Clay_Hovered() ? card_hi : bg,
                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) {
                                emit_ui_icon(app, FLY_ICON_FOLDER, 12.0f, de->is_git ? accent : text_dim);
                                CLAY_TEXT(str_arena_cstr(&app->sarena, de->name),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_hi, .wrapMode = CLAY_TEXT_WRAP_NONE }));
                                if (de->is_git) {
                                    CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                                    CLAY_TEXT(CLAY_STRING("git"),
                                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 10, .textColor = accent }));
                                }
                            }
                        }
                    }
                }
                CLAY({
                    .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 8, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                }) {
                    CLAY({
                        .id = CLAY_ID("RemDirHidden"),
                        .layout = { .padding = { 10, 10, 6, 6 } },
                        .backgroundColor = app->remote_dirs_hidden ? accent_bg : bg,
                        .cornerRadius = CLAY_CORNER_RADIUS(6),
                    }) {
                        CLAY_TEXT(str_arena_cstr(&app->sarena, app->remote_dirs_hidden ? "Hide dotfiles" : "Show dotfiles"),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 12, .textColor = app->remote_dirs_hidden ? accent : text_dim }));
                    }
                    CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                    CLAY({
                        .id = CLAY_ID("RemDirSelect"),
                        .layout = { .padding = { 14, 14, 7, 7 } },
                        .backgroundColor = accent_bg,
                        .cornerRadius = CLAY_CORNER_RADIUS(7),
                    }) {
                        CLAY_TEXT(CLAY_STRING("Use this folder"),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 13, .textColor = accent }));
                    }
                }
            }
        }

        /* --- Interactive /export Modal (format, directory picker, rename file) --- */
        if (app->show_export) {
            static const char *const k_fmts[4] = { "markdown (.md)", "html (.html)", "json (.json)", "word (.docx)" };
            static const char *const k_presets[4] = { "Launch dir", "~ (Home)", "Desktop", "Downloads" };
            char preview[820];
            if (strcmp(app->exp_dir, "/") == 0) snprintf(preview, sizeof(preview), "/%s", app->exp_name);
            else snprintf(preview, sizeof(preview), "%s/%s", app->exp_dir_len ? app->exp_dir : ".", app->exp_name);

            CLAY({
                .id = CLAY_ID("ExportOverlay"),
                .layout = {
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    .sizing = { CLAY_SIZING_FIXED(580), CLAY_SIZING_FIT(0) },
                    .padding = { 18, 18, 16, 16 },
                    .childGap = 10,
                },
                .backgroundColor = card,
                .cornerRadius = CLAY_CORNER_RADIUS(12),
                .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                .floating = {
                    .attachTo = CLAY_ATTACH_TO_ROOT,
                    .attachPoints = { .element = CLAY_ATTACH_POINT_CENTER_TOP, .parent = CLAY_ATTACH_POINT_CENTER_TOP },
                    .offset = { 0, 88 },
                    .zIndex = 115,
                },
            }) {
                CLAY_TEXT(CLAY_STRING("Export Session"),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 15, .textColor = accent }));

                CLAY_TEXT(CLAY_STRING("Format"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8 } }) {
                    for (int i = 0; i < 4; i++) {
                        bool act = (app->exp_fmt_idx == i);
                        CLAY({
                            .id = CLAY_IDI("ExpFmt", (uint32_t)i),
                            .layout = { .padding = { 10, 10, 5, 5 } },
                            .backgroundColor = act ? accent_bg : bg,
                            .cornerRadius = CLAY_CORNER_RADIUS(6),
                            .border = { .color = act ? accent : border, .width = { 1, 1, 1, 1, 0 } },
                        }) {
                            CLAY_TEXT(str_arena_cstr(&app->sarena, k_fmts[i]),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = act ? text_hi : text_dim }));
                        }
                    }
                }

                CLAY_TEXT(CLAY_STRING("Directory"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 8, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } } }) {
                    CLAY({
                        .id = CLAY_ID("ExpDir"),
                        .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(34) }, .padding = { 10, 10, 6, 6 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                        .backgroundColor = bg, .cornerRadius = CLAY_CORNER_RADIUS(6),
                        .border = { .color = (app->focus == FOCUS_EXP_DIR) ? accent : border, .width = { 1, 1, 1, 1, 0 } },
                        .clip = { .horizontal = true },
                    }) {
                        CLAY_TEXT(str_arena_cstr(&app->sarena, app->exp_dir_len ? app->exp_dir : "~/.fly/exports"),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = app->exp_dir_len ? text_hi : text_dim }));
                    }
                    CLAY({
                        .id = CLAY_ID("ExpBrowse"),
                        .layout = { .padding = { 12, 12, 8, 8 } },
                        .backgroundColor = Clay_Hovered() ? accent_bg : card_hi,
                        .cornerRadius = CLAY_CORNER_RADIUS(6),
                        .border = { .color = accent, .width = { 1, 1, 1, 1, 0 } },
                    }) {
                        CLAY_TEXT(CLAY_STRING("Browse..."),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 12, .textColor = text_hi }));
                    }
                }
                CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 6 } }) {
                    for (int i = 0; i < 4; i++) {
                        CLAY({
                            .id = CLAY_IDI("ExpPreset", (uint32_t)i),
                            .layout = { .padding = { 8, 8, 3, 3 } },
                            .backgroundColor = Clay_Hovered() ? card_hi : bg,
                            .cornerRadius = CLAY_CORNER_RADIUS(5),
                            .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                        }) {
                            CLAY_TEXT(str_arena_cstr(&app->sarena, k_presets[i]),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                        }
                    }
                }

                CLAY_TEXT(CLAY_STRING("File Name (rename)"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                CLAY({
                    .id = CLAY_ID("ExpName"),
                    .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(34) }, .padding = { 10, 10, 6, 6 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                    .backgroundColor = bg, .cornerRadius = CLAY_CORNER_RADIUS(6),
                    .border = { .color = (app->focus == FOCUS_EXP_NAME) ? accent : border, .width = { 1, 1, 1, 1, 0 } },
                    .clip = { .horizontal = true },
                }) {
                    CLAY_TEXT(str_arena_cstr(&app->sarena, app->exp_name_len ? app->exp_name : "session.md"),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = app->exp_name_len ? text_hi : text_dim }));
                }

                CLAY({
                    .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 6, 6 } },
                    .backgroundColor = bg, .cornerRadius = CLAY_CORNER_RADIUS(6),
                    .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                }) {
                    emit_wrapped_text(app, preview, strlen(preview), FLY_FONT_MONO, 12, 520.0f, text_hi);
                }

                CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8 } }) {
                    CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                    CLAY({
                        .id = CLAY_ID("ExpCancel"),
                        .layout = { .padding = { 14, 14, 7, 7 } },
                        .backgroundColor = bg, .cornerRadius = CLAY_CORNER_RADIUS(6),
                        .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                    }) { CLAY_TEXT(CLAY_STRING("Cancel"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_dim })); }
                    CLAY({
                        .id = CLAY_ID("ExpSave"),
                        .layout = { .padding = { 16, 16, 7, 7 } },
                        .backgroundColor = accent_bg, .cornerRadius = CLAY_CORNER_RADIUS(6),
                        .border = { .color = accent, .width = { 1, 1, 1, 1, 0 } },
                    }) { CLAY_TEXT(CLAY_STRING("Export"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 13, .textColor = text_hi })); }
                }
            }
        }

        /* --- #1 UX: Settings moved into main area via gui_draw_settings_page() --- */

        /* --- Sprint 3: @file Fuzzy Mention Popup (anchored above ComposerBox) --- */
        if (file_menu_active(app)) {
            char fq[128] = { 0 };
            (void)find_at_mention_start(app->input_buf, app->input_caret, fq, sizeof(fq));
            char fitems[12][128];
            int fcount = collect_at_files(app, fq, fitems, 12);
            if (fcount > 0) {
                if (app->file_pop_sel >= fcount) app->file_pop_sel = fcount - 1;
                if (app->file_pop_sel < 0) app->file_pop_sel = 0;
                float pop_w = fminf(540.0f, fmaxf(320.0f, stream_inner_w - 86.0f));
                CLAY({
                    .id = CLAY_ID("FilePopup"),
                    .layout = {
                        .layoutDirection = CLAY_TOP_TO_BOTTOM,
                        .sizing = { CLAY_SIZING_FIXED(pop_w), CLAY_SIZING_FIT(0) },
                        .padding = { 10, 10, 8, 8 },
                        .childGap = 3,
                    },
                    .backgroundColor = card,
                    .cornerRadius = CLAY_CORNER_RADIUS(10),
                    .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                    .floating = {
                        .attachTo = CLAY_ATTACH_TO_ELEMENT_WITH_ID,
                        .parentId = CLAY_ID("ComposerBox").id,
                        .attachPoints = { .element = CLAY_ATTACH_POINT_LEFT_BOTTOM, .parent = CLAY_ATTACH_POINT_LEFT_TOP },
                        .offset = { 0, -8 },
                        .zIndex = 96,
                    },
                }) {
                    CLAY_TEXT(CLAY_STRING("Workspace Files  ·  Tab/Enter insert  ·  Esc dismiss"),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                    for (int i = 0; i < fcount; i++) {
                        bool sel = (i == app->file_pop_sel);
                        CLAY({
                            .id = CLAY_IDI("FileRow", (uint32_t)i),
                            .layout = {
                                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                .padding = { 10, 10, 5, 5 },
                            },
                            .backgroundColor = sel ? accent_bg : (Clay_Hovered() ? card_hi : bg),
                            .cornerRadius = CLAY_CORNER_RADIUS(5),
                        }) {
                            CLAY_TEXT(str_arena_cstr(&app->sarena, fitems[i]),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = sel ? accent : text_hi }));
                        }
                    }
                }
            }
        }

        /* --- Tool approval: everything that will run, scrollable, and where it will run --- */
        if (app->show_approval) {
            float ow = fminf(FLY_APPROVAL_W, (float)app->win_w - 40.0f);
            float full_h = (float)app->approval_line_count * FLY_APPROVAL_LINE_H + 16.0f;
            float body_max = fmaxf(80.0f, (float)app->win_h * 0.45f);
            float body_h = fminf(full_h, body_max);
            CLAY({
                .id = CLAY_ID("ApprovalOverlay"),
                .layout = {
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    .sizing = { CLAY_SIZING_FIXED(ow), CLAY_SIZING_FIT(0) },
                    .padding = { 18, 18, 16, 16 },
                    .childGap = 10,
                },
                .backgroundColor = card,
                .cornerRadius = CLAY_CORNER_RADIUS(12),
                .border = { .color = amber, .width = { 1, 1, 1, 1, 0 } },
                .floating = {
                    .attachTo = CLAY_ATTACH_TO_ROOT,
                    .attachPoints = { .element = CLAY_ATTACH_POINT_CENTER_TOP, .parent = CLAY_ATTACH_POINT_CENTER_TOP },
                    .offset = { 0, 64 },
                    .zIndex = 130,
                },
            }) {
                char who[48] = "";
                if (app->approval_slot >= 4 && app->approval_slot < 4 + FLY_BG_MAX) {
                    const char *bsid = app->bg[app->approval_slot - 4].session_id;
                    const char *bname = nullptr;
                    for (size_t si = 0; si < app->session_count; si++) {
                        if (strcmp(app->sessions[si].id, bsid) == 0 && app->sessions[si].name[0]) {
                            bname = app->sessions[si].name;
                            break;
                        }
                    }
                    snprintf(who, sizeof(who), "%.24s: ", bname ? bname : (bsid[0] ? bsid : "Session"));
                } else if (app->approval_slot >= 0) {
                    snprintf(who, sizeof(who), "Pane %d: ", app->approval_slot + 1);
                }
                char ahdr[160];
                if (app->approval_unconfined) snprintf(ahdr, sizeof(ahdr), "%sRun again without the sandbox?", who);
                else if (strcmp(app->approval_tool, "bash") == 0) snprintf(ahdr, sizeof(ahdr), "%sRun this command?", who);
                else if (strcmp(app->approval_tool, "write") == 0) snprintf(ahdr, sizeof(ahdr), "%sWrite this file?", who);
                else if (strcmp(app->approval_tool, "edit") == 0) snprintf(ahdr, sizeof(ahdr), "%sMake this edit?", who);
                else snprintf(ahdr, sizeof(ahdr), "%sAllow %s?", who, app->approval_tool);
                CLAY_TEXT(str_arena_cstr(&app->sarena, ahdr),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 15, .textColor = text_hi }));
                char where[1100];
                snprintf(where, sizeof(where), "in %s", app->approval_cwd);
                emit_wrapped_text(app, where, strlen(where), FLY_FONT_MONO, 12, ow - 36.0f, text_dim);
                if (app->approval_unconfined) {
                    static const char note[] = "The sandbox blocked part of this command. It would start over from the beginning, with full access to your files and saved logins.";
                    CLAY({ .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM } }) { emit_wrapped_text(app, note, sizeof(note) - 1, FLY_FONT_UI, 13, ow - 36.0f, amber); }
                }
                CLAY({
                    .id = CLAY_ID("ApprovalBody"),
                    .layout = {
                        .layoutDirection = CLAY_TOP_TO_BOTTOM,
                        .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(body_h) },
                        .padding = { 10, 10, 8, 8 },
                    },
                    .backgroundColor = bg,
                    .cornerRadius = CLAY_CORNER_RADIUS(6),
                    .clip = { .vertical = true, .childOffset = Clay_GetScrollOffset() },
                }) {
                    /* Only lines in view become elements; a written file can be thousands of lines. */
                    size_t n = app->approval_line_count;
                    Clay_ScrollContainerData sc = Clay_GetScrollContainerData(CLAY_ID("ApprovalBody"));
                    float top = (sc.found && sc.scrollPosition) ? -sc.scrollPosition->y : 0.0f;
                    size_t first = top > 0.0f ? (size_t)(top / FLY_APPROVAL_LINE_H) : 0;
                    if (first > n) first = n;
                    size_t last = first + (size_t)(body_h / FLY_APPROVAL_LINE_H) + 2;
                    if (last > n) last = n;
                    bool is_edit = strcmp(app->approval_tool, "edit") == 0;
                    CLAY({ .layout = { .sizing = { CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED((float)first * FLY_APPROVAL_LINE_H) } } }) {}
                    for (size_t i = first; i < last; i++) {
                        const char *lp = app->approval_text + app->approval_lines[i].start;
                        size_t ll = app->approval_lines[i].end - app->approval_lines[i].start;
                        Clay_Color lc = (is_edit && ll > 0 && lp[0] == '+') ? green : ((is_edit && ll > 0 && lp[0] == '-') ? red : text_hi);
                        CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(FLY_APPROVAL_LINE_H) } } }) {
                            if (ll > 0) {
                                CLAY_TEXT(str_arena_put(&app->sarena, lp, ll),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = lc }));
                            }
                        }
                    }
                    CLAY({ .layout = { .sizing = { CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED((float)(n - last) * FLY_APPROVAL_LINE_H) } } }) {}
                }
                if (full_h > body_max) {
                    char more[64];
                    snprintf(more, sizeof(more), "%zu lines. Scroll to read all of it.", app->approval_line_count);
                    CLAY_TEXT(str_arena_cstr(&app->sarena, more),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 12, .textColor = amber }));
                }
                if (app->approval_can_exact || app->approval_can_tool || app->approval_prefix[0]) {
                    CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 8, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } } }) {
                        CLAY_TEXT(CLAY_STRING("Always allow in"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_dim }));
                        if (true) {
                            CLAY({
                                .id = CLAY_ID("ApproveScope"),
                                .layout = { .padding = { 10, 10, 6, 6 } },
                                .backgroundColor = Clay_Hovered() ? accent_bg : card_hi, .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) { CLAY_TEXT(app->approval_session_only ? CLAY_STRING("this session (click to change)") : CLAY_STRING("this project (click to change)"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_hi, .wrapMode = CLAY_TEXT_WRAP_NONE })); }
                        }
                    }
                    CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 8 } }) {
                        char plabel[96];
                        snprintf(plabel, sizeof(plabel), "Anything starting with: %s", app->approval_prefix);
                        if (app->approval_can_exact) {
                            CLAY({
                                .id = CLAY_ID("ApproveExact"),
                                .layout = { .padding = { 10, 10, 6, 6 } },
                                .backgroundColor = Clay_Hovered() ? accent_bg : card_hi, .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) { CLAY_TEXT(CLAY_STRING("This exact command"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_hi, .wrapMode = CLAY_TEXT_WRAP_NONE })); }
                        }
                        if (app->approval_prefix[0]) {
                            CLAY({
                                .id = CLAY_ID("ApprovePrefix"),
                                .layout = { .padding = { 10, 10, 6, 6 } },
                                .backgroundColor = Clay_Hovered() ? accent_bg : card_hi, .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) { CLAY_TEXT(str_arena_cstr(&app->sarena, plabel), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_hi, .wrapMode = CLAY_TEXT_WRAP_NONE })); }
                        }
                        if (app->approval_can_tool) {
                            CLAY({
                                .id = CLAY_ID("ApproveTool"),
                                .layout = { .padding = { 10, 10, 6, 6 } },
                                .backgroundColor = Clay_Hovered() ? accent_bg : card_hi, .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) { CLAY_TEXT(CLAY_STRING("This tool, with any input"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_hi, .wrapMode = CLAY_TEXT_WRAP_NONE })); }
                        }
                    }
                }
                CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 8 } }) {
                    CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                    CLAY({
                        .id = CLAY_ID("ApproveDeny"),
                        .layout = { .padding = { 14, 14, 8, 8 } },
                        .backgroundColor = Clay_Hovered() ? err_bg : card_hi, .cornerRadius = CLAY_CORNER_RADIUS(6),
                    }) { CLAY_TEXT(CLAY_STRING("Deny (Esc)"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 13, .textColor = text_hi })); }
                    CLAY({
                        .id = CLAY_ID("ApproveAllow"),
                        .layout = { .padding = { 14, 14, 8, 8 } },
                        .backgroundColor = accent_bg, .cornerRadius = CLAY_CORNER_RADIUS(6),
                        .border = { .color = accent, .width = { 1, 1, 1, 1, 0 } },
                    }) { CLAY_TEXT(CLAY_STRING("Allow (" FLY_MOD_LABEL "+Enter)"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 13, .textColor = accent })); }
                }
            }
        }

        /* --- Confirmation for actions with no undo --- */
        if (app->show_confirm) {
            CLAY({
                .id = CLAY_ID("ConfirmOverlay"),
                .layout = {
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    .sizing = { CLAY_SIZING_FIXED(420), CLAY_SIZING_FIT(0) },
                    .padding = { 18, 18, 16, 16 },
                    .childGap = 10,
                },
                .backgroundColor = card,
                .cornerRadius = CLAY_CORNER_RADIUS(12),
                .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                .floating = {
                    .attachTo = CLAY_ATTACH_TO_ROOT,
                    .attachPoints = { .element = CLAY_ATTACH_POINT_CENTER_CENTER, .parent = CLAY_ATTACH_POINT_CENTER_CENTER },
                    .zIndex = 140,
                },
            }) {
                CLAY_TEXT(str_arena_cstr(&app->sarena, app->confirm_title),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 15, .textColor = text_hi }));
                emit_wrapped_text(app, app->confirm_body, strlen(app->confirm_body), FLY_FONT_UI, 13, 384.0f, text_hi);
                CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 8 } }) {
                    CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                    CLAY({
                        .id = CLAY_ID("ConfirmCancel"),
                        .layout = { .padding = { 14, 14, 8, 8 } },
                        .backgroundColor = card_hi, .cornerRadius = CLAY_CORNER_RADIUS(6),
                    }) { CLAY_TEXT(CLAY_STRING("Cancel (Esc)"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_hi })); }
                    CLAY({
                        .id = CLAY_ID("ConfirmOk"),
                        .layout = { .padding = { 14, 14, 8, 8 } },
                        .backgroundColor = err_bg, .cornerRadius = CLAY_CORNER_RADIUS(6),
                    }) { CLAY_TEXT(str_arena_cstr(&app->sarena, app->confirm_ok), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 13, .textColor = red })); }
                }
            }
        }

        /* --- Undo toast --- */
        if (app->undo.kind != UNDO_NONE) {
            CLAY({
                .id = CLAY_ID("UndoToast"),
                .layout = {
                    .layoutDirection = CLAY_LEFT_TO_RIGHT,
                    .padding = { 14, 8, 8, 8 },
                    .childGap = 12,
                    .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                },
                .backgroundColor = card_hi,
                .cornerRadius = CLAY_CORNER_RADIUS(8),
                .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                .floating = {
                    .attachTo = CLAY_ATTACH_TO_ROOT,
                    .attachPoints = { .element = CLAY_ATTACH_POINT_CENTER_BOTTOM, .parent = CLAY_ATTACH_POINT_CENTER_BOTTOM },
                    .offset = { 0, -96 },
                    .zIndex = 90,
                },
            }) {
                CLAY_TEXT(str_arena_cstr(&app->sarena, app->undo.msg),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_hi }));
                CLAY({
                    .id = CLAY_ID("UndoBtn"),
                    .layout = { .padding = { 12, 12, 6, 6 } },
                    .backgroundColor = Clay_Hovered() ? accent_bg : card,
                    .cornerRadius = CLAY_CORNER_RADIUS(6),
                }) { CLAY_TEXT(CLAY_STRING("Undo"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 13, .textColor = accent })); }
            }
        }

        /* --- Slash Command Autocomplete Popup (anchored above ComposerBox) --- */
        if (slash_menu_active(app)) {
            slash_item_t sitems[FLY_SLASH_MAX];
            int scount = collect_slash_items(app->rt, app->input_buf, sitems, FLY_SLASH_MAX);
            if (scount > 0) {
                if (app->slash_sel >= scount) app->slash_sel = scount - 1;
                if (app->slash_sel < 0) app->slash_sel = 0;
                const int max_vis = 10;
                int win_start = 0;
                if (scount > max_vis) {
                    win_start = app->slash_sel - (max_vis - 1);
                    if (win_start < 0) win_start = 0;
                    if (win_start + max_vis > scount) win_start = scount - max_vis;
                }
                int win_end = (win_start + max_vis < scount) ? (win_start + max_vis) : scount;
                float pop_w = fminf(680.0f, fmaxf(380.0f, stream_inner_w - 86.0f));
                char shdr[96];
                snprintf(shdr, sizeof(shdr), "Slash Commands (%d)  ·  Up/Down  ·  Tab complete  ·  Enter run  ·  Esc dismiss", scount);

                CLAY({
                    .id = CLAY_ID("SlashPopup"),
                    .layout = {
                        .layoutDirection = CLAY_TOP_TO_BOTTOM,
                        .sizing = { CLAY_SIZING_FIXED(pop_w), CLAY_SIZING_FIT(0) },
                        .padding = { 10, 10, 8, 8 },
                        .childGap = 3,
                    },
                    .backgroundColor = card,
                    .cornerRadius = CLAY_CORNER_RADIUS(10),
                    .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                    .floating = {
                        .attachTo = CLAY_ATTACH_TO_ELEMENT_WITH_ID,
                        .parentId = CLAY_ID("ComposerBox").id,
                        .attachPoints = { .element = CLAY_ATTACH_POINT_LEFT_BOTTOM, .parent = CLAY_ATTACH_POINT_LEFT_TOP },
                        .offset = { 0, -8 },
                        .zIndex = 95,
                    },
                }) {
                    CLAY({ .layout = { .padding = { 6, 6, 2, 4 } } }) {
                        CLAY_TEXT(str_arena_cstr(&app->sarena, shdr),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                    }
                    for (int i = win_start; i < win_end; i++) {
                        bool sel = (i == app->slash_sel);
                        CLAY({
                            .id = CLAY_IDI("SlashRow", (uint32_t)i),
                            .layout = {
                                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                .padding = { 10, 10, 6, 6 },
                                .childGap = 12,
                                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                            },
                            .backgroundColor = sel ? accent_bg : (Clay_Hovered() ? card_hi : bg),
                            .cornerRadius = CLAY_CORNER_RADIUS(6),
                        }) {
                            CLAY({ .layout = { .sizing = { CLAY_SIZING_FIXED(215), CLAY_SIZING_FIT(0) } } }) {
                                CLAY_TEXT(str_arena_cstr(&app->sarena, sitems[i].usage),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = sel ? accent : text_hi }));
                            }
                            CLAY_TEXT(str_arena_cstr(&app->sarena, sitems[i].desc),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 12, .textColor = sel ? text_hi : text_dim }));
                            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                            CLAY_TEXT(str_arena_cstr(&app->sarena, sitems[i].badge),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = sel ? accent : text_dim }));
                        }
                    }
                }
            }
        }

        /* --- Right-Click Block Context Menu --- */
        if (app->show_ctx_menu && app->ctx_block_id != 0) {
            const fly_ui_block_t *cb = fly_blocks_find(&app->blocks, app->ctx_block_id);
            if (cb) {
                float cx = app->ctx_x;
                float cy = app->ctx_y;
                if (cx + 200.0f > (float)app->win_w) cx = fmaxf(8.0f, (float)app->win_w - 208.0f);
                if (cy + 300.0f > (float)app->win_h) cy = fmaxf(8.0f, (float)app->win_h - 308.0f);
                CLAY({
                    .id = CLAY_ID("ContextMenu"),
                    .layout = {
                        .layoutDirection = CLAY_TOP_TO_BOTTOM,
                        .sizing = { CLAY_SIZING_FIXED(196), CLAY_SIZING_FIT(0) },
                        .padding = { 6, 6, 6, 6 },
                        .childGap = 2,
                    },
                    .backgroundColor = card,
                    .cornerRadius = CLAY_CORNER_RADIUS(8),
                    .border = { .color = accent, .width = { 1, 1, 1, 1, 0 } },
                    .floating = {
                        .attachTo = CLAY_ATTACH_TO_ROOT,
                        .attachPoints = { .element = CLAY_ATTACH_POINT_LEFT_TOP, .parent = CLAY_ATTACH_POINT_LEFT_TOP },
                        .offset = { cx, cy },
                        .zIndex = 120,
                    },
                }) {
                    if (cb->text && cb->len > 0) {
                        CLAY({
                            .id = CLAY_ID("CtxCopy"),
                            .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 6, 6 } },
                            .backgroundColor = Clay_Hovered() ? accent_bg : card,
                            .cornerRadius = CLAY_CORNER_RADIUS(5),
                        }) {
                            emit_ui_icon(app, FLY_ICON_COPY, 12.0f, text_hi);
                            CLAY_TEXT(CLAY_STRING("Copy text"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_hi }));
                        }
                    }
                    if ((cb->text && cb->len > 0) || cb->kind == FLY_BLK_TABLE || cb->kind == FLY_BLK_CHART) {
                        CLAY({
                            .id = CLAY_ID("CtxSaveAs"),
                            .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 6, 6 } },
                            .backgroundColor = Clay_Hovered() ? accent_bg : card,
                            .cornerRadius = CLAY_CORNER_RADIUS(5),
                        }) {
                            emit_ui_icon(app, FLY_ICON_EXPORT, 12.0f, accent);
                            CLAY_TEXT(CLAY_STRING("Save As..."), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_hi }));
                        }
                    }
                    if (cb->text && cb->len > 0) {
                        CLAY({
                            .id = CLAY_ID("CtxFav"),
                            .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 6, 6 } },
                            .backgroundColor = Clay_Hovered() ? accent_bg : card,
                            .cornerRadius = CLAY_CORNER_RADIUS(5),
                        }) {
                            emit_ui_icon(app, cb->fav_id > 0 ? FLY_ICON_STAR_FILL : FLY_ICON_STAR, 12.0f, text_hi);
                            CLAY_TEXT(str_arena_cstr(&app->sarena, cb->fav_id > 0 ? "Unfavorite" : "Favorite"),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_hi }));
                        }
                    }
                    CLAY({
                        .id = CLAY_ID("CtxPin"),
                        .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 6, 6 } },
                        .backgroundColor = Clay_Hovered() ? accent_bg : card,
                        .cornerRadius = CLAY_CORNER_RADIUS(5),
                    }) {
                        emit_ui_icon(app, FLY_ICON_PIN, 12.0f, accent);
                        CLAY_TEXT(str_arena_cstr(&app->sarena, app->pinned_block_id == cb->id ? "Unpin drawer" : "Pin to drawer"),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_hi }));
                    }
                    if (cb->kind == FLY_BLK_TABLE && cb->viz_data) {
                        CLAY({
                            .id = CLAY_ID("CtxChart"),
                            .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 6, 6 } },
                            .backgroundColor = Clay_Hovered() ? accent_bg : card,
                            .cornerRadius = CLAY_CORNER_RADIUS(5),
                        }) {
                            emit_ui_icon(app, FLY_ICON_PLUS, 12.0f, text_hi);
                            CLAY_TEXT(CLAY_STRING("Render as chart"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_hi }));
                        }
                    }
                    if (cb->kind == FLY_BLK_USER && cb->text && cb->len > 0) {
                        CLAY({
                            .id = CLAY_ID("CtxEdit"),
                            .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 6, 6 } },
                            .backgroundColor = Clay_Hovered() ? accent_bg : card,
                            .cornerRadius = CLAY_CORNER_RADIUS(5),
                        }) {
                            CLAY_TEXT(CLAY_STRING("Edit prompt"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_hi }));
                        }
                        CLAY({
                            .id = CLAY_ID("CtxRewind"),
                            .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 6, 6 } },
                            .backgroundColor = Clay_Hovered() ? accent_bg : card,
                            .cornerRadius = CLAY_CORNER_RADIUS(5),
                        }) {
                            CLAY_TEXT(CLAY_STRING("Rewind here"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_hi }));
                        }
                        CLAY({
                            .id = CLAY_ID("CtxXray"),
                            .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 6, 6 } },
                            .backgroundColor = Clay_Hovered() ? accent_bg : card,
                            .cornerRadius = CLAY_CORNER_RADIUS(5),
                        }) {
                            CLAY_TEXT(CLAY_STRING("X-ray turn"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = accent }));
                        }
                    }
                    CLAY({
                        .id = CLAY_ID("CtxFork"),
                        .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 6, 6 } },
                        .backgroundColor = Clay_Hovered() ? accent_bg : card,
                        .cornerRadius = CLAY_CORNER_RADIUS(5),
                    }) {
                        emit_ui_icon(app, FLY_ICON_PLUS, 12.0f, accent);
                        CLAY_TEXT(CLAY_STRING("Fork from here"),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_hi }));
                    }
                    CLAY({
                        .id = CLAY_ID("CtxDelete"),
                        .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 6, 6 } },
                        .backgroundColor = Clay_Hovered() ? err_bg : card,
                        .cornerRadius = CLAY_CORNER_RADIUS(5),
                    }) {
                        emit_ui_icon(app, FLY_ICON_TRASH, 12.0f, red);
                        CLAY_TEXT(CLAY_STRING("Delete block"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = red }));
                    }
                }
            }
        }

        /* --- Session Right-Click Menu (Rename / Fork / Delete) --- */
        if (app->show_sess_ctx) {
            float mx0 = app->sess_ctx_x, my0 = app->sess_ctx_y;
            if (mx0 + 180.0f > (float)app->win_w) mx0 = (float)app->win_w - 186.0f;
            if (my0 + 130.0f > (float)app->win_h) my0 = (float)app->win_h - 136.0f;
            CLAY({
                .id = CLAY_ID("SessionCtxMenu"),
                .layout = {
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    .sizing = { CLAY_SIZING_FIXED(172), CLAY_SIZING_FIT(0) },
                    .padding = { 6, 6, 6, 6 },
                    .childGap = 2,
                },
                .backgroundColor = card,
                .cornerRadius = CLAY_CORNER_RADIUS(9),
                .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                .floating = {
                    .attachTo = CLAY_ATTACH_TO_ROOT,
                    .attachPoints = { .element = CLAY_ATTACH_POINT_LEFT_TOP, .parent = CLAY_ATTACH_POINT_LEFT_TOP },
                    .offset = { mx0, my0 },
                    .zIndex = 142,
                },
            }) {
                CLAY({
                    .id = CLAY_ID("SessCtxRename"),
                    .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 6, 6 } },
                    .backgroundColor = Clay_Hovered() ? card_hi : card,
                    .cornerRadius = CLAY_CORNER_RADIUS(5),
                }) { CLAY_TEXT(CLAY_STRING("Rename session"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_hi })); }
                CLAY({
                    .id = CLAY_ID("SessCtxFork"),
                    .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 6, 6 } },
                    .backgroundColor = Clay_Hovered() ? card_hi : card,
                    .cornerRadius = CLAY_CORNER_RADIUS(5),
                }) { CLAY_TEXT(CLAY_STRING("Fork session"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_hi })); }
                CLAY({
                    .id = CLAY_ID("SessCtxDelete"),
                    .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 6, 6 } },
                    .backgroundColor = Clay_Hovered() ? err_bg : card,
                    .cornerRadius = CLAY_CORNER_RADIUS(5),
                }) {
                    emit_ui_icon(app, FLY_ICON_TRASH, 12.0f, red);
                    CLAY_TEXT(CLAY_STRING("Delete session"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = red }));
                }
            }
        }

        /* --- Rename Session Modal --- */
        if (app->show_rename) {
            CLAY({
                .id = CLAY_ID("RenameOverlay"),
                .layout = {
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    .sizing = { CLAY_SIZING_FIXED(420), CLAY_SIZING_FIT(0) },
                    .padding = { 18, 18, 16, 16 },
                    .childGap = 12,
                },
                .backgroundColor = card,
                .cornerRadius = CLAY_CORNER_RADIUS(12),
                .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                .floating = {
                    .attachTo = CLAY_ATTACH_TO_ROOT,
                    .attachPoints = { .element = CLAY_ATTACH_POINT_CENTER_TOP, .parent = CLAY_ATTACH_POINT_CENTER_TOP },
                    .offset = { 0, 110 },
                    .zIndex = 145,
                },
            }) {
                CLAY_TEXT(CLAY_STRING("Rename Session"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 15, .textColor = text_hi }));
                CLAY({
                    .id = CLAY_ID("RenameInput"),
                    .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(34) }, .padding = { 10, 10, 6, 6 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                    .backgroundColor = bg,
                    .cornerRadius = CLAY_CORNER_RADIUS(6),
                    .border = { .color = accent, .width = { 1, 1, 1, 1, 0 } },
                    .clip = { .horizontal = true },
                }) {
                    CLAY_TEXT(str_arena_cstr(&app->sarena, app->rename_len ? app->rename_buf : "Session title..."),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = app->rename_len ? text_hi : text_dim }));
                }
                CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8 } }) {
                    CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                    CLAY({
                        .id = CLAY_ID("RenameCancel"),
                        .layout = { .padding = { 12, 12, 6, 6 } },
                        .backgroundColor = bg,
                        .cornerRadius = CLAY_CORNER_RADIUS(6),
                    }) { CLAY_TEXT(CLAY_STRING("Cancel"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 12, .textColor = text_dim })); }
                    CLAY({
                        .id = CLAY_ID("RenameSave"),
                        .layout = { .padding = { 14, 14, 6, 6 } },
                        .backgroundColor = accent_bg,
                        .cornerRadius = CLAY_CORNER_RADIUS(6),
                    }) { CLAY_TEXT(CLAY_STRING("Save"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 12, .textColor = accent })); }
                }
            }
        }

        /* --- G4: Cmd+K Command Palette Overlay --- */
        /* --- Provider & Model Picker Overlay (TopBar pill & /models) --- */
        if (app->show_models) {
            model_pick_item_t mitems[48];
            int mcount = collect_model_pick_items(app, mitems, 48);
            int mlim = mcount < 12 ? mcount : 12;
            if (app->models_sel >= mlim) app->models_sel = mlim > 0 ? mlim - 1 : 0;
            if (app->models_sel < 0) app->models_sel = 0;

            CLAY({
                .id = CLAY_ID("ModelsOverlay"),
                .layout = {
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    .sizing = { CLAY_SIZING_FIXED(540), CLAY_SIZING_FIT(0) },
                    .padding = { 14, 14, 14, 14 },
                    .childGap = 8,
                },
                .backgroundColor = card,
                .cornerRadius = CLAY_CORNER_RADIUS(12),
                .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                .floating = {
                    .attachTo = CLAY_ATTACH_TO_ROOT,
                    .attachPoints = { .element = CLAY_ATTACH_POINT_CENTER_TOP, .parent = CLAY_ATTACH_POINT_CENTER_TOP },
                    .offset = { 0, 84 },
                    .zIndex = 105,
                },
            }) {
                CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } } }) {
                    CLAY_TEXT(CLAY_STRING("Switch Provider / Model"),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 13, .textColor = accent }));
                    CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                    CLAY_TEXT(str_arena_cstr(&app->sarena, app->models_msg[0] ? app->models_msg : "Saved profiles + /v1/models"),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                    CLAY({
                        .id = CLAY_ID("ModelsRefreshBtn"),
                        .layout = { .padding = { 7, 7, 2, 2 } },
                        .backgroundColor = Clay_Hovered() ? accent_bg : bg,
                        .cornerRadius = CLAY_CORNER_RADIUS(4),
                    }) {
                        CLAY_TEXT(str_arena_cstr(&app->sarena, app->models_loading ? "..." : "Refresh"),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = accent }));
                    }
                }
                CLAY({
                    .id = CLAY_ID("ModelsInput"),
                    .layout = {
                        .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(36) },
                        .padding = { 12, 12, 7, 7 },
                        .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                    },
                    .backgroundColor = bg,
                    .cornerRadius = CLAY_CORNER_RADIUS(7),
                    .border = { .color = accent, .width = { 1, 1, 1, 1, 0 } },
                }) {
                    const char *ft = app->models_filter_len > 0 ? app->models_filter : "Filter saved profiles or fetched models...";
                    CLAY_TEXT(str_arena_cstr(&app->sarena, ft),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = app->models_filter_len > 0 ? text_hi : text_dim }));
                }
                if (mcount == 0) {
                    CLAY_TEXT(CLAY_STRING("No matches. Add profiles in /config or fetch /v1/models."),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                }
                for (int i = 0; i < mlim; i++) {
                    bool sel = (i == app->models_sel);
                    bool act = (strcmp(mitems[i].hint, "active") == 0);
                    CLAY({
                        .id = CLAY_IDI("ModelRow", (uint32_t)i),
                        .layout = {
                            .layoutDirection = CLAY_LEFT_TO_RIGHT,
                            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                            .padding = { 10, 10, 7, 7 },
                            .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                        },
                        .backgroundColor = sel ? accent_bg : (Clay_Hovered() ? card_hi : bg),
                        .cornerRadius = CLAY_CORNER_RADIUS(6),
                    }) {
                        CLAY_TEXT(str_arena_cstr(&app->sarena, mitems[i].label),
                                  CLAY_TEXT_CONFIG({ .fontId = act ? FLY_FONT_UI_BOLD : FLY_FONT_UI, .fontSize = 12, .textColor = sel ? text_hi : text_dim }));
                        CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                        CLAY_TEXT(str_arena_cstr(&app->sarena, mitems[i].hint),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = (act || mitems[i].is_profile) ? accent : text_dim }));
                    }
                }
            }
        }

        if (app->show_palette) {
            palette_item_t items[FLY_PALETTE_MAX];
            int pcount = collect_palette_items(app, items, FLY_PALETTE_MAX);
            if (app->palette_sel >= pcount) app->palette_sel = pcount > 0 ? pcount - 1 : 0;
            if (app->palette_sel < 0) app->palette_sel = 0;

            CLAY({
                .id = CLAY_ID("PaletteOverlay"),
                .layout = {
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    .sizing = { CLAY_SIZING_FIXED(540), CLAY_SIZING_FIT(0) },
                    .padding = { 14, 14, 14, 14 },
                    .childGap = 8,
                },
                .backgroundColor = card,
                .cornerRadius = CLAY_CORNER_RADIUS(12),
                .border = { .color = border, .width = { 1, 1, 1, 1, 0 } },
                .floating = {
                    .attachTo = CLAY_ATTACH_TO_ROOT,
                    .attachPoints = { .element = CLAY_ATTACH_POINT_CENTER_TOP, .parent = CLAY_ATTACH_POINT_CENTER_TOP },
                    .offset = { 0, 84 },
                    .zIndex = 100,
                },
            }) {
                const bool sess_mode = (strncasecmp(app->palette_buf, "session:", 8) == 0);
                const bool ws_mode = (strncasecmp(app->palette_buf, "ws:", 3) == 0);
                CLAY_TEXT(str_arena_cstr(&app->sarena, sess_mode ? "Sessions" : ws_mode ? "Workspaces" : strncasecmp(app->palette_buf, "history:", 8) == 0 ? "Prompt history" : "Commands and sessions"),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 13, .textColor = accent }));
                CLAY({
                    .id = CLAY_ID("PaletteInput"),
                    .layout = {
                        .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(38) },
                        .padding = { 12, 12, 8, 8 },
                        .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                    },
                    .backgroundColor = bg,
                    .cornerRadius = CLAY_CORNER_RADIUS(7),
                    .border = { .color = accent, .width = { 1, 1, 1, 1, 0 } },
                }) {
                    const char *pt = app->palette_len > 0 ? app->palette_buf : "Search commands and sessions";
                    CLAY_TEXT(str_arena_cstr(&app->sarena, pt),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 14, .textColor = app->palette_len > 0 ? text_hi : text_dim }));
                }
                if (pcount == 0) {
                    CLAY_TEXT(CLAY_STRING("No matches"),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_dim }));
                }
                for (int i = app->palette_top; i < pcount && i < app->palette_top + FLY_PALETTE_ROWS; i++) {
                    bool sel = (i == app->palette_sel);
                    bool has_sub = (items[i].sub[0] != '\0');
                    CLAY({
                        .id = CLAY_IDI("PaletteRow", (uint32_t)i),
                        .layout = {
                            .layoutDirection = has_sub ? CLAY_TOP_TO_BOTTOM : CLAY_LEFT_TO_RIGHT,
                            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                            .padding = { 10, 10, has_sub ? 6 : 7, has_sub ? 6 : 7 },
                            .childGap = has_sub ? 3 : 0,
                            .childAlignment = { .y = has_sub ? CLAY_ALIGN_Y_TOP : CLAY_ALIGN_Y_CENTER },
                        },
                        .backgroundColor = sel ? accent_bg : (Clay_Hovered() ? card_hi : bg),
                        .cornerRadius = CLAY_CORNER_RADIUS(6),
                    }) {
                        if (has_sub) {
                            CLAY({
                                .layout = {
                                    .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                    .childGap = 8,
                                    .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                },
                            }) {
                                CLAY_TEXT(str_arena_cstr(&app->sarena, items[i].label),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = sel ? text_hi : text_dim }));
                                CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                                CLAY_TEXT(str_arena_cstr(&app->sarena, items[i].hint),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = sel ? accent : text_dim, .wrapMode = CLAY_TEXT_WRAP_NONE }));
                            }
                            CLAY_TEXT(str_arena_cstr(&app->sarena, items[i].sub),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = text_dim, .wrapMode = CLAY_TEXT_WRAP_NONE }));
                        } else {
                            CLAY_TEXT(str_arena_cstr(&app->sarena, items[i].label),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = sel ? text_hi : text_dim }));
                            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                            CLAY_TEXT(str_arena_cstr(&app->sarena, items[i].hint),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = sel ? accent : text_dim }));
                        }
                    }
                }
                if (sess_mode && pcount > 0) {
                    CLAY_TEXT(CLAY_STRING("Right-click a session to rename, fork or delete it"),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 12, .textColor = text_dim }));
                }
                if (pcount > FLY_PALETTE_ROWS) {
                    char pos[48];
                    snprintf(pos, sizeof(pos), "%d of %d", app->palette_sel + 1, pcount);
                    CLAY_TEXT(str_arena_cstr(&app->sarena, pos),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 12, .textColor = text_dim }));
                }
            }
        }
}

void gui_draw_settings_page(gui_app_t *app, const gui_theme_t *th, float stream_inner_w) {
    (void)stream_inner_w;
    Clay_Color bg = th->bg, card = th->card, card_hi = th->card_hi, err_bg = th->err_bg;
    Clay_Color accent = th->accent, accent_bg = th->accent_bg;
    Clay_Color green = th->green, red = th->red, text_hi = th->text_hi, text_dim = th->text_dim;

    static const char *const k_tabs[5] = { "Models", "Visuals", "Tools", "MCP", "Remote" };
    static const char *const k_provs[3] = { "Anthropic", "OpenAI Chat", "Responses" };
    char masked[260];
    size_t mn = app->cfg_key_len < 255 ? app->cfg_key_len : 255;
    memset(masked, '*', mn);
    masked[mn] = '\0';
    bool has_saved = (app->rt->api_key && app->rt->api_key[0] != '\0');
    bool show_presets = (app->cfg_name_len == 0 || app->cfg_url_len == 0);

    CLAY({
        .id = CLAY_ID("SettingsPage"),
        .layout = {
            .layoutDirection = CLAY_TOP_TO_BOTTOM,
            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
            .padding = { 12, 12, 8, 20 },
            .childGap = 14,
        },
    }) {
        /* Header bar: Title + quiet actions (Test, Close, Save) */
        CLAY({
            .layout = {
                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                .childGap = 6,
                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
            },
        }) {
            CLAY_TEXT(CLAY_STRING("Settings"),
                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 20, .textColor = text_hi }));
            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
            if (app->cfg_tab == 0) CLAY({
                .id = CLAY_ID("CfgTestBtn"),
                .layout = { .padding = { 10, 10, 6, 6 } },
                .backgroundColor = (app->model_test_running || Clay_Hovered()) ? card : (Clay_Color){ 0, 0, 0, 0 },
                .cornerRadius = CLAY_CORNER_RADIUS(7),
            }) {
                CLAY_TEXT(str_arena_cstr(&app->sarena, app->model_test_running ? "Testing..." : "Test"),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = app->model_test_running ? text_dim : accent }));
            }
            CLAY({
                .id = CLAY_ID("CfgCancel"),
                .layout = { .padding = { 10, 10, 6, 6 } },
                .backgroundColor = Clay_Hovered() ? card : (Clay_Color){ 0, 0, 0, 0 },
                .cornerRadius = CLAY_CORNER_RADIUS(7),
            }) {
                CLAY_TEXT(CLAY_STRING("Close"),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_dim }));
            }
            if (app->cfg_tab == 0) CLAY({
                .id = CLAY_ID("CfgSave"),
                .layout = { .padding = { 14, 14, 6, 6 } },
                .backgroundColor = accent_bg,
                .cornerRadius = CLAY_CORNER_RADIUS(7),
            }) {
                CLAY_TEXT(CLAY_STRING("Save"),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 13, .textColor = accent }));
            }
        }

        /* Single-row segmented tab bar */
        CLAY({
            .layout = {
                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                .padding = { 3, 3, 3, 3 },
                .childGap = 2,
            },
            .backgroundColor = card,
            .cornerRadius = CLAY_CORNER_RADIUS(9),
        }) {
            for (int t = 0; t < 5; t++) {
                bool act = (app->cfg_tab == t);
                CLAY({
                    .id = CLAY_IDI("CfgTab", (uint32_t)t),
                    .layout = {
                        .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(30) },
                        .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER },
                    },
                    .backgroundColor = act ? accent_bg : (Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 }),
                    .cornerRadius = CLAY_CORNER_RADIUS(7),
                }) {
                    CLAY_TEXT(str_arena_cstr(&app->sarena, k_tabs[t]),
                              CLAY_TEXT_CONFIG({ .fontId = act ? FLY_FONT_UI_BOLD : FLY_FONT_UI, .fontSize = 13, .textColor = act ? accent : text_dim }));
                }
            }
        }

        if (app->cfg_tab == 0 && (app->model_test_running || app->model_test_msg[0] != '\0')) {
            Clay_Color tc = app->model_test_running ? text_dim : (app->model_test_ok ? green : red);
            Clay_Color tbg = app->model_test_running ? card : (app->model_test_ok ? accent_bg : err_bg);
            CLAY({
                .layout = {
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                    .padding = { 12, 12, 9, 9 },
                },
                .backgroundColor = tbg,
                .cornerRadius = CLAY_CORNER_RADIUS(8),
            }) {
                emit_wrapped_text(app,
                                  app->model_test_running ? "Sending test prompt (Reply with OK)..." : app->model_test_msg,
                                  app->model_test_running ? strlen("Sending test prompt (Reply with OK)...") : strlen(app->model_test_msg),
                                  FLY_FONT_MONO, 12, stream_inner_w - 28.0f, tc);
            }
        }

        if (app->cfg_tab == 0) {
            /* --- Models & Providers --- */
            CLAY({
                .layout = {
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                    .padding = { 16, 16, 14, 14 },
                    .childGap = 10,
                },
                .backgroundColor = card,
                .cornerRadius = CLAY_CORNER_RADIUS(12),
            }) {
                /* Saved Profiles header with quiet inline actions */
                CLAY({
                    .layout = {
                        .layoutDirection = CLAY_LEFT_TO_RIGHT,
                        .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                        .childGap = 8,
                        .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                    },
                }) {
                    CLAY_TEXT(CLAY_STRING("Profiles"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                    CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                    CLAY({
                        .id = CLAY_ID("CfgNewProf"),
                        .layout = { .padding = { 8, 8, 3, 3 } },
                        .backgroundColor = Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 },
                        .cornerRadius = CLAY_CORNER_RADIUS(5),
                    }) { CLAY_TEXT(CLAY_STRING("+ New"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = accent })); }
                    if (app->rt->profile_count > 0) {
                        CLAY({
                            .id = CLAY_ID("CfgDelProf"),
                            .layout = { .padding = { 8, 8, 3, 3 } },
                            .backgroundColor = Clay_Hovered() ? err_bg : (Clay_Color){ 0, 0, 0, 0 },
                            .cornerRadius = CLAY_CORNER_RADIUS(5),
                        }) { CLAY_TEXT(CLAY_STRING("Delete"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = red })); }
                    }
                }
                if (app->rt->profile_count > 0) {
                    size_t pmax = app->rt->profile_count < 6 ? app->rt->profile_count : 6;
                    CLAY({
                        .layout = {
                            .layoutDirection = CLAY_TOP_TO_BOTTOM,
                            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                            .childGap = 4,
                        },
                    }) {
                        for (size_t row = 0; row < pmax; row += 2) {
                            CLAY({
                                .layout = {
                                    .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                    .childGap = 6,
                                },
                            }) {
                                for (size_t pi = row; pi < row + 2 && pi < pmax; pi++) {
                                    const fly_provider_profile_t *pp = &app->rt->profiles[pi];
                                    bool sel = (strcmp(app->cfg_name, pp->name) == 0);
                                    CLAY({
                                        .id = CLAY_IDI("CfgSaved", (uint32_t)pi),
                                        .layout = {
                                            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(30) },
                                            .padding = { 10, 10, 0, 0 },
                                            .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                        },
                                        .backgroundColor = sel ? accent_bg : bg,
                                        .cornerRadius = CLAY_CORNER_RADIUS(7),
                                        .clip = { .horizontal = true },
                                    }) {
                                        CLAY_TEXT(str_arena_cstr(&app->sarena, pp->name),
                                                  CLAY_TEXT_CONFIG({ .fontId = sel ? FLY_FONT_MONO : FLY_FONT_MONO, .fontSize = 12, .textColor = sel ? accent : (pp->has_key ? text_hi : text_dim) }));
                                    }
                                }
                            }
                        }
                    }
                }

                /* Show Quick Presets only while creating/configuring a new profile */
                if (show_presets) {
                    CLAY_TEXT(CLAY_STRING("Presets"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                    CLAY({ .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 4 } }) {
                        static const char *const k_presets[6] = { "OpenAI", "OpenRouter", "Ollama", "LM Studio", "Gemini", "Unsloth" };
                        for (int row = 0; row < 2; row++) {
                            CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 6 } }) {
                                for (int i = row * 3; i < (row + 1) * 3; i++) {
                                    CLAY({
                                        .id = CLAY_IDI("CfgPreset", (uint32_t)i),
                                        .layout = {
                                            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(28) },
                                            .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER },
                                        },
                                        .backgroundColor = Clay_Hovered() ? accent_bg : bg,
                                        .cornerRadius = CLAY_CORNER_RADIUS(6),
                                    }) { CLAY_TEXT(str_arena_cstr(&app->sarena, k_presets[i]), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_hi })); }
                                }
                            }
                        }
                    }
                }

                CLAY_TEXT(CLAY_STRING("Profile Name"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                CLAY({
                    .id = CLAY_ID("CfgName"),
                    .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(36) }, .padding = { 12, 12, 6, 6 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                    .backgroundColor = (app->focus == FOCUS_CFG_NAME) ? card_hi : bg,
                    .cornerRadius = CLAY_CORNER_RADIUS(8),
                }) {
                    CLAY_TEXT(str_arena_cstr(&app->sarena, app->cfg_name_len ? app->cfg_name : "e.g. unsloth, openrouter, ollama"),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = app->cfg_name_len ? text_hi : text_dim }));
                }

                CLAY_TEXT(CLAY_STRING("API"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                CLAY({
                    .layout = {
                        .layoutDirection = CLAY_LEFT_TO_RIGHT,
                        .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                        .padding = { 3, 3, 3, 3 },
                        .childGap = 2,
                    },
                    .backgroundColor = bg,
                    .cornerRadius = CLAY_CORNER_RADIUS(8),
                }) {
                    for (int i = 0; i < 3; i++) {
                        bool act = (app->cfg_provider_idx == i);
                        CLAY({
                            .id = CLAY_IDI("CfgProv", (uint32_t)i),
                            .layout = {
                                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(28) },
                                .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER },
                            },
                            .backgroundColor = act ? accent_bg : (Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 }),
                            .cornerRadius = CLAY_CORNER_RADIUS(6),
                        }) {
                            CLAY_TEXT(str_arena_cstr(&app->sarena, k_provs[i]),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = act ? accent : text_dim }));
                        }
                    }
                }

                CLAY_TEXT(CLAY_STRING("Base URL"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                CLAY({
                    .id = CLAY_ID("CfgUrl"),
                    .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(36) }, .padding = { 12, 12, 6, 6 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                    .backgroundColor = (app->focus == FOCUS_CFG_URL) ? card_hi : bg,
                    .cornerRadius = CLAY_CORNER_RADIUS(8),
                }) {
                    CLAY_TEXT(str_arena_cstr(&app->sarena, app->cfg_url_len ? app->cfg_url : "(provider default)"),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = app->cfg_url_len ? text_hi : text_dim }));
                }

                CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } } }) {
                    CLAY_TEXT(CLAY_STRING("API Key"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                    CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                    if (has_saved) {
                        CLAY_TEXT(CLAY_STRING("configured"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = green }));
                    }
                }
                CLAY({
                    .id = CLAY_ID("CfgKey"),
                    .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(36) }, .padding = { 12, 12, 6, 6 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                    .backgroundColor = (app->focus == FOCUS_CFG_KEY) ? card_hi : bg,
                    .cornerRadius = CLAY_CORNER_RADIUS(8),
                }) {
                    CLAY_TEXT(str_arena_cstr(&app->sarena, app->cfg_key_len ? masked : (has_saved ? "Paste to replace..." : "sk-...")),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = app->cfg_key_len ? text_hi : text_dim }));
                }

                CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } } }) {
                    CLAY_TEXT(CLAY_STRING("Model"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                    CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                    char fbl[40];
                    if (app->models_loading) snprintf(fbl, sizeof(fbl), "Fetching...");
                    else if (app->models_count > 0) snprintf(fbl, sizeof(fbl), "%s (%zu)", app->cfg_pick_target == 1 ? "Hide" : "Browse", app->models_count);
                    else snprintf(fbl, sizeof(fbl), "Fetch");
                    CLAY({
                        .id = CLAY_ID("CfgFetchModels"),
                        .layout = { .padding = { 8, 8, 3, 3 } },
                        .backgroundColor = (app->cfg_pick_target == 1) ? accent_bg : (Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 }),
                        .cornerRadius = CLAY_CORNER_RADIUS(5),
                    }) { CLAY_TEXT(str_arena_cstr(&app->sarena, fbl), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = accent })); }
                }
                CLAY({
                    .id = CLAY_ID("CfgModel"),
                    .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(36) }, .padding = { 12, 12, 6, 6 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                    .backgroundColor = (app->focus == FOCUS_CFG_MODEL) ? card_hi : bg,
                    .cornerRadius = CLAY_CORNER_RADIUS(8),
                }) {
                    CLAY_TEXT(str_arena_cstr(&app->sarena, app->cfg_model_len ? app->cfg_model : "Click Browse or type to filter..."),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = app->cfg_model_len ? text_hi : text_dim }));
                }
                if (app->cfg_pick_target == 1) {
                    char mopt[8][256];
                    int mc = collect_cfg_model_matches(app, app->cfg_model, mopt, 8);
                    CLAY({
                        .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .childGap = 3, .padding = { 8, 8, 8, 8 }, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } },
                        .backgroundColor = bg,
                        .cornerRadius = CLAY_CORNER_RADIUS(8),
                    }) {
                        if (mc == 0) {
                            CLAY_TEXT(str_arena_cstr(&app->sarena, app->models_loading ? "Fetching from server..." : (app->models_msg[0] ? app->models_msg : "No models returned — check Base URL / API Key")),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                        }
                        for (int mi = 0; mi < mc; mi++) {
                            bool m_sel = (mi == app->cfg_pick_sel);
                            CLAY({
                                .id = CLAY_IDI("CfgModelOpt", (uint32_t)mi),
                                .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 6, 6 } },
                                .backgroundColor = (m_sel || Clay_Hovered()) ? accent_bg : (Clay_Color){ 0, 0, 0, 0 },
                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) {
                                CLAY_TEXT(str_arena_cstr(&app->sarena, mopt[mi]),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = m_sel ? accent : text_hi }));
                            }
                        }
                    }
                }

                CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER }, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } } }) {
                    CLAY_TEXT(CLAY_STRING("Aux model (optional)"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                    CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                    CLAY({
                        .id = CLAY_ID("CfgPickAux"),
                        .layout = { .padding = { 8, 8, 3, 3 } },
                        .backgroundColor = (app->cfg_pick_target == 2) ? accent_bg : (Clay_Hovered() ? card_hi : (Clay_Color){ 0, 0, 0, 0 }),
                        .cornerRadius = CLAY_CORNER_RADIUS(5),
                    }) { CLAY_TEXT(str_arena_cstr(&app->sarena, app->cfg_pick_target == 2 ? "Hide" : "Pick"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = accent })); }
                }
                CLAY({
                    .id = CLAY_ID("CfgAux"),
                    .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(36) }, .padding = { 12, 12, 6, 6 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                    .backgroundColor = (app->focus == FOCUS_CFG_AUX) ? card_hi : bg,
                    .cornerRadius = CLAY_CORNER_RADIUS(8),
                }) {
                    CLAY_TEXT(str_arena_cstr(&app->sarena, app->cfg_aux_len ? app->cfg_aux : "(same as Model)"),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = app->cfg_aux_len ? text_hi : text_dim }));
                }
                if (app->cfg_pick_target == 2) {
                    char aopt[8][256];
                    int ac = collect_cfg_model_matches(app, app->cfg_aux, aopt, 8);
                    CLAY({
                        .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .childGap = 3, .padding = { 8, 8, 8, 8 }, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } },
                        .backgroundColor = bg,
                        .cornerRadius = CLAY_CORNER_RADIUS(8),
                    }) {
                        if (ac == 0) {
                            CLAY_TEXT(str_arena_cstr(&app->sarena, app->models_loading ? "Fetching from server..." : "No models loaded — click Fetch above"),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                        }
                        for (int mi = 0; mi < ac; mi++) {
                            bool m_sel = (mi == app->cfg_pick_sel);
                            CLAY({
                                .id = CLAY_IDI("CfgModelOpt", (uint32_t)mi),
                                .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 6, 6 } },
                                .backgroundColor = (m_sel || Clay_Hovered()) ? accent_bg : (Clay_Color){ 0, 0, 0, 0 },
                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) {
                                CLAY_TEXT(str_arena_cstr(&app->sarena, aopt[mi]),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = m_sel ? accent : text_hi }));
                            }
                        }
                    }
                }
            }
        } else if (app->cfg_tab == 1) {
            /* --- Visuals --- */
            CLAY({
                .layout = {
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                    .padding = { 20, 20, 18, 18 },
                    .childGap = 14,
                },
                .backgroundColor = card,
                .cornerRadius = CLAY_CORNER_RADIUS(12),
            }) {
                CLAY_TEXT(CLAY_STRING("Appearance Mode"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8 } }) {
                    static const char *const k_themes[3] = { "system", "dark", "light" };
                    for (int i = 0; i < 3; i++) {
                        bool act = (app->cfg_theme_mode == i);
                        CLAY({
                            .id = CLAY_IDI("CfgTheme", (uint32_t)i),
                            .layout = { .padding = { 14, 14, 8, 8 } },
                            .backgroundColor = act ? accent_bg : bg,
                            .cornerRadius = CLAY_CORNER_RADIUS(8),
                        }) {
                            CLAY_TEXT(str_arena_cstr(&app->sarena, k_themes[i]),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = act ? accent : text_dim }));
                        }
                    }
                }

                CLAY_TEXT(CLAY_STRING("Visual Vibe"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8 } }) {
                    static const char *const k_vibes[2] = { "crisp", "warm" };
                    for (int i = 0; i < 2; i++) {
                        bool act = (app->cfg_style_vibe == i);
                        CLAY({
                            .id = CLAY_IDI("CfgStyle", (uint32_t)i),
                            .layout = { .padding = { 14, 14, 8, 8 } },
                            .backgroundColor = act ? accent_bg : bg,
                            .cornerRadius = CLAY_CORNER_RADIUS(8),
                        }) {
                            CLAY_TEXT(str_arena_cstr(&app->sarena, k_vibes[i]),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = act ? accent : text_dim }));
                        }
                    }
                }

                CLAY_TEXT(CLAY_STRING("Syntax Highlight Theme (high-contrast)"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                CLAY({ .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .childGap = 6 } }) {
                    for (int row = 0; row < 4; row++) {
                        int start = row * 3;
                        if (start >= fly_syntax_theme_count()) break;
                        CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8 } }) {
                            for (int i = start; i < start + 3 && i < fly_syntax_theme_count(); i++) {
                                bool act = (app->cfg_syntax_theme == i);
                                CLAY({
                                    .id = CLAY_IDI("CfgSyntax", (uint32_t)i),
                                    .layout = { .padding = { 10, 10, 6, 6 } },
                                    .backgroundColor = act ? accent_bg : bg,
                                    .cornerRadius = CLAY_CORNER_RADIUS(7),
                                }) {
                                    CLAY_TEXT(str_arena_cstr(&app->sarena, fly_syntax_theme_name(i)),
                                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = act ? accent : text_dim }));
                                }
                            }
                        }
                    }
                }
            }
        } else if (app->cfg_tab == 2) {
            /* --- Tools & Safety --- */
            CLAY({
                .layout = {
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                    .padding = { 20, 20, 18, 18 },
                    .childGap = 14,
                },
                .backgroundColor = card,
                .cornerRadius = CLAY_CORNER_RADIUS(12),
            }) {
                CLAY_TEXT(CLAY_STRING("Tool Approval Mode"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8 } }) {
                    static const char *const k_modes[3] = { "auto", "ask", "readonly" };
                    for (int i = 0; i < 3; i++) {
                        bool act = ((int)app->rt->tool_mode == i);
                        CLAY({
                            .id = CLAY_IDI("CfgToolMode", (uint32_t)i),
                            .layout = { .padding = { 14, 14, 8, 8 } },
                            .backgroundColor = act ? accent_bg : bg,
                            .cornerRadius = CLAY_CORNER_RADIUS(8),
                        }) {
                            CLAY_TEXT(str_arena_cstr(&app->sarena, k_modes[i]),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = act ? accent : text_dim }));
                        }
                    }
                }

                CLAY_TEXT(CLAY_STRING("Guardrails Status"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                {
                    bool en = fly_toml_get_bool(&app->rt->config, "guardrails.enabled", true);
                    bool rs = fly_toml_get_bool(&app->rt->config, "guardrails.redact_secrets", true);
                    char gl[160];
                    snprintf(gl, sizeof(gl), "enabled = %s   ·   redact_secrets = %s", en ? "true" : "false", rs ? "true" : "false");
                    CLAY_TEXT(str_arena_cstr(&app->sarena, gl),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = en ? green : red }));
                }
                CLAY_TEXT(CLAY_STRING("Customize [guardrails] in ~/.fly/config.toml (deny_bash, protected_paths). Run /guardrails to inspect all rules."),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 13, .textColor = text_dim }));

                CLAY_TEXT(CLAY_STRING("LSP Servers"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                if (app->rt->lsp_servers_len == 0) {
                    CLAY_TEXT(CLAY_STRING("None connected — add [lsp] commands = [\"c=clangd\"] in ~/.fly/config.toml"),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = text_dim }));
                } else {
                    for (size_t i = 0; i < app->rt->lsp_servers_len; i++) {
                        char ll[160];
                        snprintf(ll, sizeof(ll), "%s — %s",
                                 fly_lsp_server_name(app->rt->lsp_servers[i]),
                                 fly_lsp_server_info(app->rt->lsp_servers[i]));
                        CLAY_TEXT(str_arena_cstr(&app->sarena, ll),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = green }));
                    }
                }

                CLAY_TEXT(CLAY_STRING("Web Tools"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                {
                    char wl[160];
                    snprintf(wl, sizeof(wl), "web.search = %s   ·   web.fetch = %s",
                             fly_toml_get_str(&app->rt->config, "web.search.provider", "brave"),
                             fly_toml_get_str(&app->rt->config, "web.fetch.provider", "direct"));
                    CLAY_TEXT(str_arena_cstr(&app->sarena, wl),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = text_hi }));
                }
            }
        } else if (app->cfg_tab == 3) {
            /* --- MCP Servers --- */
            CLAY({
                .layout = {
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                    .padding = { 20, 20, 18, 18 },
                    .childGap = 12,
                },
                .backgroundColor = card,
                .cornerRadius = CLAY_CORNER_RADIUS(12),
            }) {
                CLAY_TEXT(CLAY_STRING("Configured MCP Servers (alias=cmd)"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = text_dim }));
                if (app->rt->mcp_commands_len == 0) {
                    CLAY_TEXT(CLAY_STRING("No MCP servers configured yet."),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 14, .textColor = text_dim }));
                } else {
                    for (size_t mi = 0; mi < app->rt->mcp_commands_len && mi < 12; mi++) {
                        char mlbl[160];
                        snprintf(mlbl, sizeof(mlbl), "%.120s", app->rt->mcp_commands[mi]);
                        CLAY({
                            .layout = {
                                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                .childGap = 10,
                                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                .padding = { 12, 12, 8, 8 },
                            },
                            .backgroundColor = bg,
                            .cornerRadius = CLAY_CORNER_RADIUS(8),
                        }) {
                            CLAY_TEXT(str_arena_cstr(&app->sarena, mlbl),
                                      CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = text_hi }));
                            CLAY({ .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                            CLAY({
                                .id = CLAY_IDI("CfgMcpDel", (uint32_t)mi),
                                .layout = { .padding = { 10, 10, 4, 4 } },
                                .backgroundColor = Clay_Hovered() ? err_bg : card,
                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) { CLAY_TEXT(CLAY_STRING("Remove"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = red })); }
                        }
                    }
                }
                CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } } }) {
                    CLAY({
                        .id = CLAY_ID("CfgMcpCmd"),
                        .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(40) }, .padding = { 12, 12, 8, 8 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                        .backgroundColor = (app->focus == FOCUS_CFG_MCP) ? card_hi : bg,
                        .cornerRadius = CLAY_CORNER_RADIUS(8),
                    }) {
                        CLAY_TEXT(str_arena_cstr(&app->sarena, app->cfg_mcp_cmd_len ? app->cfg_mcp_cmd : "demo=python3 server.py"),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = app->cfg_mcp_cmd_len ? text_hi : text_dim }));
                    }
                    CLAY({
                        .id = CLAY_ID("CfgMcpAdd"),
                        .layout = { .padding = { 14, 14, 10, 10 } },
                        .backgroundColor = Clay_Hovered() ? card_hi : bg,
                        .cornerRadius = CLAY_CORNER_RADIUS(8),
                    }) { CLAY_TEXT(CLAY_STRING("+ Add"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = accent })); }
                    CLAY({
                        .id = CLAY_ID("CfgMcpReload"),
                        .layout = { .padding = { 14, 14, 10, 10 } },
                        .backgroundColor = Clay_Hovered() ? accent_bg : bg,
                        .cornerRadius = CLAY_CORNER_RADIUS(8),
                    }) { CLAY_TEXT(CLAY_STRING("Reload"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = accent })); }
                }
            }
        } else if (app->cfg_tab == 4) {
            /* --- Remote SSH Servers (Option A: one persistent fly --mode rpc per server) --- */
            if (app->remote_busy || app->remote_msg[0] != '\0') {
                Clay_Color tc = app->remote_busy ? text_dim : (app->remote_msg_ok ? green : red);
                Clay_Color tbg = app->remote_busy ? card : (app->remote_msg_ok ? accent_bg : err_bg);
                CLAY({
                    .layout = {
                        .layoutDirection = CLAY_TOP_TO_BOTTOM,
                        .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                        .padding = { 12, 12, 9, 9 },
                    },
                    .backgroundColor = tbg,
                    .cornerRadius = CLAY_CORNER_RADIUS(8),
                }) {
                    CLAY_TEXT(str_arena_cstr(&app->sarena, app->remote_busy ? "Connecting over SSH..." : app->remote_msg),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 12, .textColor = tc }));
                }
            }
            CLAY({
                .layout = {
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                    .padding = { 16, 16, 14, 14 },
                    .childGap = 10,
                },
                .backgroundColor = card,
                .cornerRadius = CLAY_CORNER_RADIUS(12),
            }) {
                CLAY_TEXT(CLAY_STRING("SSH Servers"),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 14, .textColor = text_hi }));
                CLAY_TEXT(CLAY_STRING("Runs `fly --mode rpc` over SSH (uses your keys / ~/.ssh/config). Switch remote folders in-place."),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 12, .textColor = text_dim }));
                if (app->rt->remote_count == 0) {
                    CLAY_TEXT(CLAY_STRING("No remote servers configured yet."),
                              CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI, .fontSize = 12, .textColor = text_dim }));
                } else {
                    for (size_t ri = 0; ri < app->rt->remote_count && ri < 16; ri++) {
                        const fly_remote_server_t *rs = &app->rt->remotes[ri];
                        bool is_active = (app->remote_conn != nullptr && strcmp(app->remote_active_name, rs->name) == 0);
                        char meta[256];
                        if (rs->port[0]) snprintf(meta, sizeof(meta), "%s:%s (%s)", rs->host, rs->port, rs->fly_bin[0] ? rs->fly_bin : "fly");
                        else snprintf(meta, sizeof(meta), "%s (%s)", rs->host, rs->fly_bin[0] ? rs->fly_bin : "fly");
                        CLAY({
                            .layout = {
                                .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                .childGap = 8,
                                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                                .padding = { 12, 12, 8, 8 },
                            },
                            .backgroundColor = bg,
                            .cornerRadius = CLAY_CORNER_RADIUS(8),
                        }) {
                            CLAY({
                                .layout = { .sizing = { CLAY_SIZING_FIXED(7), CLAY_SIZING_FIXED(7) } },
                                .backgroundColor = is_active ? green : text_dim,
                                .cornerRadius = CLAY_CORNER_RADIUS(4),
                            }) {}
                            CLAY({ .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 1 } }) {
                                CLAY_TEXT(str_arena_cstr(&app->sarena, rs->name),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 13, .textColor = text_hi }));
                                CLAY_TEXT(str_arena_cstr(&app->sarena, meta),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = text_dim }));
                            }
                            CLAY({
                                .id = CLAY_IDI("CfgRemTest", (uint32_t)ri),
                                .layout = { .padding = { 8, 8, 4, 4 } },
                                .backgroundColor = Clay_Hovered() ? card_hi : card,
                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) { CLAY_TEXT(CLAY_STRING("Test"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = text_dim })); }
                            CLAY({
                                .id = CLAY_IDI("CfgRemConn", (uint32_t)ri),
                                .layout = { .padding = { 10, 10, 4, 4 } },
                                .backgroundColor = is_active ? err_bg : accent_bg,
                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) {
                                CLAY_TEXT(str_arena_cstr(&app->sarena, is_active ? "Disconnect" : "Connect"),
                                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = is_active ? red : accent }));
                            }
                            CLAY({
                                .id = CLAY_IDI("CfgRemDel", (uint32_t)ri),
                                .layout = { .padding = { 8, 8, 4, 4 } },
                                .backgroundColor = Clay_Hovered() ? err_bg : card,
                                .cornerRadius = CLAY_CORNER_RADIUS(6),
                            }) { CLAY_TEXT(CLAY_STRING("Remove"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 11, .textColor = red })); }
                        }
                    }
                }
            }
            /* Add Remote Server form */
            CLAY({
                .layout = {
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                    .padding = { 16, 16, 14, 14 },
                    .childGap = 8,
                },
                .backgroundColor = card,
                .cornerRadius = CLAY_CORNER_RADIUS(12),
            }) {
                CLAY_TEXT(CLAY_STRING("Add Remote Server"),
                          CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_UI_BOLD, .fontSize = 14, .textColor = text_hi }));
                CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } } }) {
                    CLAY({
                        .id = CLAY_ID("CfgRemName"),
                        .layout = { .sizing = { CLAY_SIZING_FIXED(120), CLAY_SIZING_FIXED(38) }, .padding = { 10, 10, 8, 8 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                        .backgroundColor = (app->focus == FOCUS_CFG_REM_NAME) ? card_hi : bg,
                        .cornerRadius = CLAY_CORNER_RADIUS(8),
                    }) {
                        CLAY_TEXT(str_arena_cstr(&app->sarena, app->cfg_rem_name_len ? app->cfg_rem_name : "devbox"),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = app->cfg_rem_name_len ? text_hi : text_dim }));
                    }
                    CLAY({
                        .id = CLAY_ID("CfgRemHost"),
                        .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(38) }, .padding = { 10, 10, 8, 8 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                        .backgroundColor = (app->focus == FOCUS_CFG_REM_HOST) ? card_hi : bg,
                        .cornerRadius = CLAY_CORNER_RADIUS(8),
                    }) {
                        CLAY_TEXT(str_arena_cstr(&app->sarena, app->cfg_rem_host_len ? app->cfg_rem_host : "user@host"),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = app->cfg_rem_host_len ? text_hi : text_dim }));
                    }
                }
                CLAY({ .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .childGap = 8, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } } }) {
                    CLAY({
                        .id = CLAY_ID("CfgRemPort"),
                        .layout = { .sizing = { CLAY_SIZING_FIXED(90), CLAY_SIZING_FIXED(38) }, .padding = { 10, 10, 8, 8 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                        .backgroundColor = (app->focus == FOCUS_CFG_REM_PORT) ? card_hi : bg,
                        .cornerRadius = CLAY_CORNER_RADIUS(8),
                    }) {
                        CLAY_TEXT(str_arena_cstr(&app->sarena, app->cfg_rem_port_len ? app->cfg_rem_port : "port 22"),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = app->cfg_rem_port_len ? text_hi : text_dim }));
                    }
                    CLAY({
                        .id = CLAY_ID("CfgRemBin"),
                        .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(38) }, .padding = { 10, 10, 8, 8 }, .childAlignment = { .y = CLAY_ALIGN_Y_CENTER } },
                        .backgroundColor = (app->focus == FOCUS_CFG_REM_BIN) ? card_hi : bg,
                        .cornerRadius = CLAY_CORNER_RADIUS(8),
                    }) {
                        CLAY_TEXT(str_arena_cstr(&app->sarena, app->cfg_rem_bin_len ? app->cfg_rem_bin : "fly"),
                                  CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = app->cfg_rem_bin_len ? text_hi : text_dim }));
                    }
                    CLAY({
                        .id = CLAY_ID("CfgRemAdd"),
                        .layout = { .padding = { 14, 14, 9, 9 } },
                        .backgroundColor = Clay_Hovered() ? accent_bg : bg,
                        .cornerRadius = CLAY_CORNER_RADIUS(8),
                    }) { CLAY_TEXT(CLAY_STRING("+ Add"), CLAY_TEXT_CONFIG({ .fontId = FLY_FONT_MONO, .fontSize = 13, .textColor = accent })); }
                }
            }
        }
    }
}
