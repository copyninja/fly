#ifndef FLY_GUI_CLAY_H
#define FLY_GUI_CLAY_H

#include "gui_gpu.h"
#include "gui_text.h"

#include "clay.h"

typedef void (*fly_custom_draw_fn)(fly_gpu_t *gpu, fly_text_engine_t *te,
                                   Clay_BoundingBox box, void *custom_data);

typedef struct fly_clay_ctx {
    void               *arena_mem;
    Clay_Context       *clay;
    fly_text_engine_t  *te;
    fly_custom_draw_fn  custom_draw;
} fly_clay_ctx_t;

bool fly_clay_init(fly_clay_ctx_t *ctx, fly_text_engine_t *te, float width, float height,
                   fly_custom_draw_fn custom_draw);
void fly_clay_destroy(fly_clay_ctx_t *ctx);
void fly_clay_render(fly_clay_ctx_t *ctx, fly_gpu_t *gpu, Clay_RenderCommandArray cmds);

#endif /* FLY_GUI_CLAY_H */
