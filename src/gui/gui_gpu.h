#ifndef FLY_GUI_GPU_H
#define FLY_GUI_GPU_H

#include "gui_text.h"

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct fly_rgba {
    float r, g, b, a;
} fly_rgba_t;

typedef struct fly_sdf_vertex {
    float pos[2];
    float center[2];
    float half_size[2];
    float radii[4];   /* tl, tr, br, bl */
    float fill[4];
    float border[4];
    float bw[4];      /* left, right, top, bottom */
} fly_sdf_vertex_t;

typedef struct fly_vec_vertex {
    float pos[2];
    float color[4];
} fly_vec_vertex_t;

typedef struct fly_text_vertex {
    float pos[2];
    float uv[2];
    float color[4];
} fly_text_vertex_t;

typedef enum : uint8_t {
    FLY_DRAW_SDF = 0,
    FLY_DRAW_VEC,
    FLY_DRAW_TEXT,
    FLY_DRAW_IMAGE,
    FLY_DRAW_SCISSOR,
} fly_draw_kind_t;

typedef struct fly_draw_cmd {
    fly_draw_kind_t kind;
    uint32_t        offset;
    uint32_t        count;
    SDL_Rect        scissor;
    SDL_GPUTexture *texture;
} fly_draw_cmd_t;

typedef struct fly_emoji_tex {
    uint64_t        key; /* 0 = empty */
    SDL_GPUTexture *tex; /* nullptr = the font has no picture for it */
} fly_emoji_tex_t;

constexpr uint32_t FLY_EMOJI_CACHE_CAP = 512;

typedef struct fly_gpu {
    SDL_Window              *window;
    SDL_GPUDevice           *device;
    SDL_GPUGraphicsPipeline *pipe_sdf;
    SDL_GPUGraphicsPipeline *pipe_vec;
    SDL_GPUGraphicsPipeline *pipe_text;
    SDL_GPUGraphicsPipeline *pipe_img;
    SDL_GPUSampler          *atlas_sampler;
    SDL_GPUTexture          *atlas_tex;

    SDL_GPUBuffer           *sdf_buf;
    uint32_t                 sdf_buf_cap;
    SDL_GPUBuffer           *vec_buf;
    uint32_t                 vec_buf_cap;
    SDL_GPUBuffer           *text_buf;
    uint32_t                 text_buf_cap;

    SDL_GPUTransferBuffer   *xfer_buf;
    uint32_t                 xfer_cap;
    SDL_GPUTransferBuffer   *atlas_xfer;

    /* Per-frame CPU batch arrays */
    fly_sdf_vertex_t        *sdf_verts;
    size_t                   sdf_count, sdf_cap;
    fly_vec_vertex_t        *vec_verts;
    size_t                   vec_count, vec_cap;
    fly_text_vertex_t       *text_verts;
    size_t                   text_count, text_cap;
    fly_draw_cmd_t          *cmds;
    size_t                   cmd_count, cmd_cap;

    SDL_Rect                 scissor_stack[16];
    int                      scissor_depth;
    float                    logical_w, logical_h;
    float                    dpi_scale;
    fly_emoji_tex_t          emoji[FLY_EMOJI_CACHE_CAP];
    uint32_t                 emoji_count;
} fly_gpu_t;

bool fly_gpu_init(fly_gpu_t *g, SDL_Window *window);
void fly_gpu_destroy(fly_gpu_t *g);

void fly_gpu_begin_frame(fly_gpu_t *g, float logical_w, float logical_h, float dpi_scale);
void fly_gpu_push_box(fly_gpu_t *g, float x, float y, float w, float h,
                      float tl, float tr, float br, float bl,
                      fly_rgba_t fill, fly_rgba_t border,
                      float blw, float brw, float btw, float bbw);
void fly_gpu_push_shadow(fly_gpu_t *g, float x, float y, float w, float h,
                         float radius, float blur, float spread, fly_rgba_t col);
void fly_gpu_push_tri(fly_gpu_t *g, float x0, float y0, float x1, float y1, float x2, float y2,
                      fly_rgba_t c0, fly_rgba_t c1, fly_rgba_t c2);
void fly_gpu_push_line_aa(fly_gpu_t *g, float x0, float y0, float x1, float y1, float thickness, fly_rgba_t col);
void fly_gpu_push_bezier_aa(fly_gpu_t *g, float x0, float y0, float x1, float y1,
                            float x2, float y2, float x3, float y3,
                            float thickness, fly_rgba_t col, int segments);
void fly_gpu_push_text(fly_gpu_t *g, fly_text_engine_t *te, const fly_shaped_line_t *line,
                       float x, float y, fly_rgba_t color);
SDL_GPUTexture *fly_gpu_create_image_rgba(fly_gpu_t *g, const uint8_t *rgba, uint32_t w, uint32_t h);
void fly_gpu_destroy_image(fly_gpu_t *g, SDL_GPUTexture *tex);
void fly_gpu_push_image(fly_gpu_t *g, SDL_GPUTexture *tex, float x, float y, float w, float h, fly_rgba_t tint);
void fly_gpu_push_scissor(fly_gpu_t *g, float x, float y, float w, float h);
void fly_gpu_pop_scissor(fly_gpu_t *g);
bool fly_gpu_end_frame(fly_gpu_t *g, fly_text_engine_t *te, fly_rgba_t clear_color);

const char *fly_gpu_driver_name(const fly_gpu_t *g);

#endif /* FLY_GUI_GPU_H */
