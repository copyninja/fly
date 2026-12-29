#define CLAY_IMPLEMENTATION
#include "gui_clay.h"

#include <stdio.h>
#include <stdlib.h>

static inline fly_rgba_t clay_to_rgba(Clay_Color c) {
    return (fly_rgba_t){ c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f };
}

static void on_clay_error(Clay_ErrorData err) {
    fprintf(stderr, "[clay] error (%d): %.*s\n", (int)err.errorType,
            err.errorText.length, err.errorText.chars);
}

static Clay_Dimensions measure_text_cb(Clay_StringSlice text, Clay_TextElementConfig *cfg, void *user_data) {
    fly_text_engine_t *te = (fly_text_engine_t *)user_data;
    const fly_shaped_line_t *line = fly_text_shape(te, text.chars, (size_t)text.length,
                                                   cfg->fontId, cfg->fontSize);
    float h = (cfg->lineHeight > 0 && (float)cfg->lineHeight > line->line_height)
        ? (float)cfg->lineHeight
        : line->line_height;
    return (Clay_Dimensions){ .width = line->width, .height = h };
}

bool fly_clay_init(fly_clay_ctx_t *ctx, fly_text_engine_t *te, float width, float height,
                   fly_custom_draw_fn custom_draw) {
    ctx->te = te;
    ctx->custom_draw = custom_draw;
    Clay_SetMaxElementCount(32768); /* past the limit Clay draws nothing at all */
    uint32_t need = Clay_MinMemorySize();
    ctx->arena_mem = malloc(need);
    if (!ctx->arena_mem) return false;
    Clay_Arena arena = Clay_CreateArenaWithCapacityAndMemory(need, ctx->arena_mem);
    Clay_ErrorHandler eh = { .errorHandlerFunction = on_clay_error, .userData = ctx };
    ctx->clay = Clay_Initialize(arena, (Clay_Dimensions){ width, height }, eh);
    Clay_SetMeasureTextFunction(measure_text_cb, te);
    return ctx->clay != nullptr;
}

void fly_clay_destroy(fly_clay_ctx_t *ctx) {
    if (ctx->clay && Clay_GetCurrentContext() == ctx->clay) {
        Clay_SetCurrentContext(nullptr);
    }
    free(ctx->arena_mem);
    ctx->arena_mem = nullptr;
    ctx->clay = nullptr;
}

void fly_clay_render(fly_clay_ctx_t *ctx, fly_gpu_t *gpu, Clay_RenderCommandArray cmds) {
    for (int32_t i = 0; i < cmds.length; i++) {
        Clay_RenderCommand *cmd = Clay_RenderCommandArray_Get(&cmds, i);
        Clay_BoundingBox bb = cmd->boundingBox;
        switch (cmd->commandType) {
            case CLAY_RENDER_COMMAND_TYPE_RECTANGLE: {
                Clay_RectangleRenderData *rd = &cmd->renderData.rectangle;
                fly_gpu_push_box(gpu, bb.x, bb.y, bb.width, bb.height,
                                 rd->cornerRadius.topLeft, rd->cornerRadius.topRight,
                                 rd->cornerRadius.bottomRight, rd->cornerRadius.bottomLeft,
                                 clay_to_rgba(rd->backgroundColor),
                                 (fly_rgba_t){0, 0, 0, 0}, 0, 0, 0, 0);
                break;
            }
            case CLAY_RENDER_COMMAND_TYPE_BORDER: {
                Clay_BorderRenderData *bd = &cmd->renderData.border;
                fly_gpu_push_box(gpu, bb.x, bb.y, bb.width, bb.height,
                                 bd->cornerRadius.topLeft, bd->cornerRadius.topRight,
                                 bd->cornerRadius.bottomRight, bd->cornerRadius.bottomLeft,
                                 (fly_rgba_t){0, 0, 0, 0},
                                 clay_to_rgba(bd->color),
                                 (float)bd->width.left, (float)bd->width.right,
                                 (float)bd->width.top, (float)bd->width.bottom);
                break;
            }
            case CLAY_RENDER_COMMAND_TYPE_TEXT: {
                Clay_TextRenderData *td = &cmd->renderData.text;
                const fly_shaped_line_t *line = fly_text_shape(
                    ctx->te, td->stringContents.chars, (size_t)td->stringContents.length,
                    td->fontId, td->fontSize);
                fly_gpu_push_text(gpu, ctx->te, line, bb.x, bb.y, clay_to_rgba(td->textColor));
                break;
            }
            case CLAY_RENDER_COMMAND_TYPE_SCISSOR_START: {
                fly_gpu_push_scissor(gpu, bb.x, bb.y, bb.width, bb.height);
                break;
            }
            case CLAY_RENDER_COMMAND_TYPE_SCISSOR_END: {
                fly_gpu_pop_scissor(gpu);
                break;
            }
            case CLAY_RENDER_COMMAND_TYPE_CUSTOM: {
                if (ctx->custom_draw && cmd->renderData.custom.customData) {
                    ctx->custom_draw(gpu, ctx->te, bb, cmd->renderData.custom.customData);
                }
                break;
            }
            default:
                break;
        }
    }
}
