#include "gui_gpu.h"
#include "gui_img.h"
#include "gui_shaders.h"

#include <hb-ot.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool ensure_cap(void **ptr, size_t *cap, size_t needed, size_t elem_size) {
    if (needed <= *cap) return true;
    size_t ncap = (*cap == 0) ? 1024 : *cap * 2;
    while (ncap < needed) ncap *= 2;
    void *np = realloc(*ptr, ncap * elem_size);
    if (!np) return false;
    *ptr = np;
    *cap = ncap;
    return true;
}

static void record_cmd(fly_gpu_t *g, fly_draw_kind_t kind, uint32_t offset, uint32_t count) {
    if (g->cmd_count > 0 && kind != FLY_DRAW_SCISSOR) {
        fly_draw_cmd_t *prev = &g->cmds[g->cmd_count - 1];
        if (prev->kind == kind && prev->offset + prev->count == offset) {
            prev->count += count;
            return;
        }
    }
    if (!ensure_cap((void **)&g->cmds, &g->cmd_cap, g->cmd_count + 1, sizeof(fly_draw_cmd_t))) return;
    g->cmds[g->cmd_count++] = (fly_draw_cmd_t){ .kind = kind, .offset = offset, .count = count };
}

#if defined(__APPLE__)
static SDL_GPUShader *compile_msl_shader(SDL_GPUDevice *dev, const char *src, SDL_GPUShaderStage stage,
                                         uint32_t num_samplers, uint32_t num_ubufs) {
    SDL_GPUShaderCreateInfo info = {
        .code = (const Uint8 *)src,
        .code_size = strlen(src),
        .entrypoint = (stage == SDL_GPU_SHADERSTAGE_VERTEX) ? "vs_main" : "fs_main",
        .format = SDL_GPU_SHADERFORMAT_MSL,
        .stage = stage,
        .num_samplers = num_samplers,
        .num_uniform_buffers = num_ubufs,
    };
    return SDL_CreateGPUShader(dev, &info);
}
#else
static SDL_GPUShader *compile_spirv_shader(SDL_GPUDevice *dev, const uint32_t *code, size_t code_size,
                                           SDL_GPUShaderStage stage,
                                           uint32_t num_samplers, uint32_t num_ubufs) {
    SDL_GPUShaderCreateInfo info = {
        .code = (const Uint8 *)code,
        .code_size = code_size,
        .entrypoint = "main",
        .format = SDL_GPU_SHADERFORMAT_SPIRV,
        .stage = stage,
        .num_samplers = num_samplers,
        .num_uniform_buffers = num_ubufs,
    };
    return SDL_CreateGPUShader(dev, &info);
}
#endif

static SDL_GPUColorTargetBlendState alpha_blend_state(void) {
    return (SDL_GPUColorTargetBlendState){
        .enable_blend = true,
        .src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA,
        .dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
        .color_blend_op = SDL_GPU_BLENDOP_ADD,
        .src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE,
        .dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
        .alpha_blend_op = SDL_GPU_BLENDOP_ADD,
    };
}

bool fly_gpu_init(fly_gpu_t *g, SDL_Window *window) {
    memset(g, 0, sizeof(*g));
    g->window = window;

    SDL_GPUShaderFormat formats =
#if defined(__APPLE__)
        SDL_GPU_SHADERFORMAT_MSL;
#else
        SDL_GPU_SHADERFORMAT_SPIRV;
#endif

    g->device = SDL_CreateGPUDevice(formats, false, nullptr);
    if (!g->device) {
        fprintf(stderr, "[fly-gui] SDL_CreateGPUDevice failed: %s\n", SDL_GetError());
        return false;
    }
    if (!SDL_ClaimWindowForGPUDevice(g->device, window)) {
        fprintf(stderr, "[fly-gui] SDL_ClaimWindowForGPUDevice failed: %s\n", SDL_GetError());
        SDL_DestroyGPUDevice(g->device);
        g->device = nullptr;
        return false;
    }
    SDL_SetGPUSwapchainParameters(g->device, window,
                                  SDL_GPU_SWAPCHAINCOMPOSITION_SDR,
                                  SDL_GPU_PRESENTMODE_VSYNC);
    (void)SDL_SetGPUAllowedFramesInFlight(g->device, 1); /* the default 2 shows key presses a frame later */

    SDL_GPUTextureFormat swap_fmt = SDL_GetGPUSwapchainTextureFormat(g->device, window);
    SDL_GPUColorTargetDescription ctd = { .format = swap_fmt, .blend_state = alpha_blend_state() };

    /* 1. SDF Box Pipeline */
#if defined(__APPLE__)
    SDL_GPUShader *sdf_vs = compile_msl_shader(g->device, FLY_MSL_SDF_BOX, SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
    SDL_GPUShader *sdf_fs = compile_msl_shader(g->device, FLY_MSL_SDF_BOX, SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 0);
#else
    SDL_GPUShader *sdf_vs = compile_spirv_shader(g->device, FLY_SPV_SDF_BOX_VS, sizeof(FLY_SPV_SDF_BOX_VS), SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
    SDL_GPUShader *sdf_fs = compile_spirv_shader(g->device, FLY_SPV_SDF_BOX_FS, sizeof(FLY_SPV_SDF_BOX_FS), SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 0);
#endif
    if (!sdf_vs || !sdf_fs) {
        fprintf(stderr, "[fly-gui] Failed to create sdf_box shaders: %s\n", SDL_GetError());
        return false;
    }
    SDL_GPUVertexBufferDescription sdf_vbd = {
        .slot = 0, .pitch = sizeof(fly_sdf_vertex_t), .input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX,
    };
    SDL_GPUVertexAttribute sdf_attrs[] = {
        { .location = 0, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, .offset = offsetof(fly_sdf_vertex_t, pos) },
        { .location = 1, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, .offset = offsetof(fly_sdf_vertex_t, center) },
        { .location = 2, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, .offset = offsetof(fly_sdf_vertex_t, half_size) },
        { .location = 3, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, .offset = offsetof(fly_sdf_vertex_t, radii) },
        { .location = 4, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, .offset = offsetof(fly_sdf_vertex_t, fill) },
        { .location = 5, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, .offset = offsetof(fly_sdf_vertex_t, border) },
        { .location = 6, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, .offset = offsetof(fly_sdf_vertex_t, bw) },
    };
    SDL_GPUGraphicsPipelineCreateInfo sdf_pi = {
        .vertex_shader = sdf_vs,
        .fragment_shader = sdf_fs,
        .vertex_input_state = {
            .vertex_buffer_descriptions = &sdf_vbd, .num_vertex_buffers = 1,
            .vertex_attributes = sdf_attrs, .num_vertex_attributes = 7,
        },
        .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
        .target_info = { .color_target_descriptions = &ctd, .num_color_targets = 1 },
    };
    g->pipe_sdf = SDL_CreateGPUGraphicsPipeline(g->device, &sdf_pi);
    SDL_ReleaseGPUShader(g->device, sdf_vs);
    SDL_ReleaseGPUShader(g->device, sdf_fs);
    if (!g->pipe_sdf) {
        fprintf(stderr, "[fly-gui] Failed to create sdf_box pipeline: %s\n", SDL_GetError());
        return false;
    }

    /* 2. Vector AA Pipeline */
#if defined(__APPLE__)
    SDL_GPUShader *vec_vs = compile_msl_shader(g->device, FLY_MSL_VECTOR, SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
    SDL_GPUShader *vec_fs = compile_msl_shader(g->device, FLY_MSL_VECTOR, SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 0);
#else
    SDL_GPUShader *vec_vs = compile_spirv_shader(g->device, FLY_SPV_VECTOR_VS, sizeof(FLY_SPV_VECTOR_VS), SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
    SDL_GPUShader *vec_fs = compile_spirv_shader(g->device, FLY_SPV_VECTOR_FS, sizeof(FLY_SPV_VECTOR_FS), SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 0);
#endif
    if (!vec_vs || !vec_fs) return false;
    SDL_GPUVertexBufferDescription vec_vbd = {
        .slot = 0, .pitch = sizeof(fly_vec_vertex_t), .input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX,
    };
    SDL_GPUVertexAttribute vec_attrs[] = {
        { .location = 0, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, .offset = offsetof(fly_vec_vertex_t, pos) },
        { .location = 1, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, .offset = offsetof(fly_vec_vertex_t, color) },
    };
    SDL_GPUGraphicsPipelineCreateInfo vec_pi = {
        .vertex_shader = vec_vs,
        .fragment_shader = vec_fs,
        .vertex_input_state = {
            .vertex_buffer_descriptions = &vec_vbd, .num_vertex_buffers = 1,
            .vertex_attributes = vec_attrs, .num_vertex_attributes = 2,
        },
        .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
        .target_info = { .color_target_descriptions = &ctd, .num_color_targets = 1 },
    };
    g->pipe_vec = SDL_CreateGPUGraphicsPipeline(g->device, &vec_pi);
    SDL_ReleaseGPUShader(g->device, vec_vs);
    SDL_ReleaseGPUShader(g->device, vec_fs);
    if (!g->pipe_vec) return false;

    /* 3. Text Atlas Pipeline */
#if defined(__APPLE__)
    SDL_GPUShader *txt_vs = compile_msl_shader(g->device, FLY_MSL_TEXT, SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
    SDL_GPUShader *txt_fs = compile_msl_shader(g->device, FLY_MSL_TEXT, SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0);
#else
    SDL_GPUShader *txt_vs = compile_spirv_shader(g->device, FLY_SPV_TEXT_VS, sizeof(FLY_SPV_TEXT_VS), SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
    SDL_GPUShader *txt_fs = compile_spirv_shader(g->device, FLY_SPV_TEXT_FS, sizeof(FLY_SPV_TEXT_FS), SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0);
#endif
    if (!txt_vs || !txt_fs) return false;
    SDL_GPUVertexBufferDescription txt_vbd = {
        .slot = 0, .pitch = sizeof(fly_text_vertex_t), .input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX,
    };
    SDL_GPUVertexAttribute txt_attrs[] = {
        { .location = 0, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, .offset = offsetof(fly_text_vertex_t, pos) },
        { .location = 1, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, .offset = offsetof(fly_text_vertex_t, uv) },
        { .location = 2, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, .offset = offsetof(fly_text_vertex_t, color) },
    };
    SDL_GPUGraphicsPipelineCreateInfo txt_pi = {
        .vertex_shader = txt_vs,
        .fragment_shader = txt_fs,
        .vertex_input_state = {
            .vertex_buffer_descriptions = &txt_vbd, .num_vertex_buffers = 1,
            .vertex_attributes = txt_attrs, .num_vertex_attributes = 3,
        },
        .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
        .target_info = { .color_target_descriptions = &ctd, .num_color_targets = 1 },
    };
    g->pipe_text = SDL_CreateGPUGraphicsPipeline(g->device, &txt_pi);
    SDL_ReleaseGPUShader(g->device, txt_vs);
    SDL_ReleaseGPUShader(g->device, txt_fs);
    if (!g->pipe_text) return false;

    /* 4. Image Quad Pipeline (inline PNG/SVG/SQLite blob previews) */
#if defined(__APPLE__)
    SDL_GPUShader *img_vs = compile_msl_shader(g->device, FLY_MSL_IMAGE, SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
    SDL_GPUShader *img_fs = compile_msl_shader(g->device, FLY_MSL_IMAGE, SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0);
#else
    SDL_GPUShader *img_vs = compile_spirv_shader(g->device, FLY_SPV_IMAGE_VS, sizeof(FLY_SPV_IMAGE_VS), SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
    SDL_GPUShader *img_fs = compile_spirv_shader(g->device, FLY_SPV_IMAGE_FS, sizeof(FLY_SPV_IMAGE_FS), SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0);
#endif
    if (!img_vs || !img_fs) return false;
    SDL_GPUGraphicsPipelineCreateInfo img_pi = {
        .vertex_shader = img_vs,
        .fragment_shader = img_fs,
        .vertex_input_state = {
            .vertex_buffer_descriptions = &txt_vbd, .num_vertex_buffers = 1,
            .vertex_attributes = txt_attrs, .num_vertex_attributes = 3,
        },
        .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
        .target_info = { .color_target_descriptions = &ctd, .num_color_targets = 1 },
    };
    g->pipe_img = SDL_CreateGPUGraphicsPipeline(g->device, &img_pi);
    SDL_ReleaseGPUShader(g->device, img_vs);
    SDL_ReleaseGPUShader(g->device, img_fs);
    if (!g->pipe_img) return false;

    /* R8 glyph atlas texture + linear clamp sampler */
    SDL_GPUTextureCreateInfo tex_ci = {
        .type = SDL_GPU_TEXTURETYPE_2D,
        .format = SDL_GPU_TEXTUREFORMAT_R8_UNORM,
        .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER,
        .width = FLY_ATLAS_W,
        .height = FLY_ATLAS_H,
        .layer_count_or_depth = 1,
        .num_levels = 1,
    };
    g->atlas_tex = SDL_CreateGPUTexture(g->device, &tex_ci);
    SDL_GPUSamplerCreateInfo samp_ci = {
        .min_filter = SDL_GPU_FILTER_LINEAR,
        .mag_filter = SDL_GPU_FILTER_LINEAR,
        .mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST,
        .address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
        .address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
        .address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
    };
    g->atlas_sampler = SDL_CreateGPUSampler(g->device, &samp_ci);
    SDL_GPUTransferBufferCreateInfo ax_ci = {
        .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
        .size = FLY_ATLAS_W * FLY_ATLAS_H,
    };
    g->atlas_xfer = SDL_CreateGPUTransferBuffer(g->device, &ax_ci);
    return g->atlas_tex && g->atlas_sampler && g->atlas_xfer;
}

static void emoji_clear(fly_gpu_t *g);

void fly_gpu_destroy(fly_gpu_t *g) {
    if (g->device) {
        SDL_WaitForGPUIdle(g->device);
        emoji_clear(g);
        if (g->atlas_xfer) SDL_ReleaseGPUTransferBuffer(g->device, g->atlas_xfer);
        if (g->xfer_buf) SDL_ReleaseGPUTransferBuffer(g->device, g->xfer_buf);
        if (g->sdf_buf) SDL_ReleaseGPUBuffer(g->device, g->sdf_buf);
        if (g->vec_buf) SDL_ReleaseGPUBuffer(g->device, g->vec_buf);
        if (g->text_buf) SDL_ReleaseGPUBuffer(g->device, g->text_buf);
        if (g->atlas_sampler) SDL_ReleaseGPUSampler(g->device, g->atlas_sampler);
        if (g->atlas_tex) SDL_ReleaseGPUTexture(g->device, g->atlas_tex);
        if (g->pipe_sdf) SDL_ReleaseGPUGraphicsPipeline(g->device, g->pipe_sdf);
        if (g->pipe_vec) SDL_ReleaseGPUGraphicsPipeline(g->device, g->pipe_vec);
        if (g->pipe_text) SDL_ReleaseGPUGraphicsPipeline(g->device, g->pipe_text);
        if (g->pipe_img) SDL_ReleaseGPUGraphicsPipeline(g->device, g->pipe_img);
        if (g->window) SDL_ReleaseWindowFromGPUDevice(g->device, g->window);
        SDL_DestroyGPUDevice(g->device);
    }
    free(g->sdf_verts);
    free(g->vec_verts);
    free(g->text_verts);
    free(g->cmds);
    memset(g, 0, sizeof(*g));
}

void fly_gpu_begin_frame(fly_gpu_t *g, float logical_w, float logical_h, float dpi_scale) {
    if (g->emoji_count >= FLY_EMOJI_CACHE_CAP * 3 / 4) emoji_clear(g);
    g->logical_w = logical_w;
    g->logical_h = logical_h;
    g->dpi_scale = (dpi_scale >= 0.5f) ? dpi_scale : 1.0f;
    g->sdf_count = 0;
    g->vec_count = 0;
    g->text_count = 0;
    g->cmd_count = 0;
    g->scissor_depth = 0;
}

void fly_gpu_push_box(fly_gpu_t *g, float x, float y, float w, float h,
                      float tl, float tr, float br, float bl,
                      fly_rgba_t fill, fly_rgba_t border,
                      float blw, float brw, float btw, float bbw) {
    if (w <= 0.0f || h <= 0.0f) return;
    if (!ensure_cap((void **)&g->sdf_verts, &g->sdf_cap, g->sdf_count + 6, sizeof(fly_sdf_vertex_t))) return;
    uint32_t start = (uint32_t)g->sdf_count;
    float cx = x + w * 0.5f;
    float cy = y + h * 0.5f;
    float hx = w * 0.5f;
    float hy = h * 0.5f;
    float pad = 1.5f; /* room for SDF AA feather */
    float x0 = x - pad, y0 = y - pad, x1 = x + w + pad, y1 = y + h + pad;
    fly_sdf_vertex_t base = {
        .center = { cx, cy },
        .half_size = { hx, hy },
        .radii = { tl, tr, br, bl },
        .fill = { fill.r, fill.g, fill.b, fill.a },
        .border = { border.r, border.g, border.b, border.a },
        .bw = { blw, brw, btw, bbw },
    };
    float coords[6][2] = { {x0,y0},{x1,y0},{x1,y1},{x0,y0},{x1,y1},{x0,y1} };
    for (int i = 0; i < 6; i++) {
        fly_sdf_vertex_t v = base;
        v.pos[0] = coords[i][0];
        v.pos[1] = coords[i][1];
        g->sdf_verts[g->sdf_count++] = v;
    }
    record_cmd(g, FLY_DRAW_SDF, start, 6);
}

void fly_gpu_push_shadow(fly_gpu_t *g, float x, float y, float w, float h,
                         float radius, float blur, float spread, fly_rgba_t col) {
    if (w <= 0.0f || h <= 0.0f || blur <= 0.0f || col.a <= 0.001f) return;
    if (!ensure_cap((void **)&g->sdf_verts, &g->sdf_cap, g->sdf_count + 6, sizeof(fly_sdf_vertex_t))) return;
    uint32_t start = (uint32_t)g->sdf_count;
    float cx = x + w * 0.5f;
    float cy = y + h * 0.5f;
    float hx = w * 0.5f;
    float hy = h * 0.5f;
    float pad = blur * 2.0f + (spread > 0.0f ? spread : 0.0f) + 2.0f;
    float x0 = x - pad, y0 = y - pad, x1 = x + w + pad, y1 = y + h + pad;
    fly_sdf_vertex_t base = {
        .center = { cx, cy },
        .half_size = { hx, hy },
        .radii = { radius, radius, radius, radius },
        .fill = { col.r, col.g, col.b, col.a },
        .border = { 0, 0, 0, 0 },
        .bw = { spread, -blur, 1.0f, 0.0f }, /* negative bw.y = Gaussian shadow, bw.z > 0 = outer-only */
    };
    float coords[6][2] = { {x0,y0},{x1,y0},{x1,y1},{x0,y0},{x1,y1},{x0,y1} };
    for (int i = 0; i < 6; i++) {
        fly_sdf_vertex_t v = base;
        v.pos[0] = coords[i][0];
        v.pos[1] = coords[i][1];
        g->sdf_verts[g->sdf_count++] = v;
    }
    record_cmd(g, FLY_DRAW_SDF, start, 6);
}

void fly_gpu_push_tri(fly_gpu_t *g, float x0, float y0, float x1, float y1, float x2, float y2,
                      fly_rgba_t c0, fly_rgba_t c1, fly_rgba_t c2) {
    if (!ensure_cap((void **)&g->vec_verts, &g->vec_cap, g->vec_count + 3, sizeof(fly_vec_vertex_t))) return;
    uint32_t start = (uint32_t)g->vec_count;
    g->vec_verts[g->vec_count++] = (fly_vec_vertex_t){ {x0, y0}, {c0.r, c0.g, c0.b, c0.a} };
    g->vec_verts[g->vec_count++] = (fly_vec_vertex_t){ {x1, y1}, {c1.r, c1.g, c1.b, c1.a} };
    g->vec_verts[g->vec_count++] = (fly_vec_vertex_t){ {x2, y2}, {c2.r, c2.g, c2.b, c2.a} };
    record_cmd(g, FLY_DRAW_VEC, start, 3);
}

void fly_gpu_push_line_aa(fly_gpu_t *g, float x0, float y0, float x1, float y1, float thickness, fly_rgba_t col) {
    float dx = x1 - x0;
    float dy = y1 - y0;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 0.001f) return;
    float nx = -dy / len;
    float ny = dx / len;
    float half = thickness * 0.5f;
    float aa = 1.0f;
    fly_rgba_t z = { col.r, col.g, col.b, 0.0f };

    /* Core quad */
    float ax0 = x0 + nx * half, ay0 = y0 + ny * half;
    float ax1 = x1 + nx * half, ay1 = y1 + ny * half;
    float bx0 = x0 - nx * half, by0 = y0 - ny * half;
    float bx1 = x1 - nx * half, by1 = y1 - ny * half;
    fly_gpu_push_tri(g, ax0, ay0, ax1, ay1, bx1, by1, col, col, col);
    fly_gpu_push_tri(g, ax0, ay0, bx1, by1, bx0, by0, col, col, col);

    /* AA feather skirts */
    float ox0 = x0 + nx * (half + aa), oy0 = y0 + ny * (half + aa);
    float ox1 = x1 + nx * (half + aa), oy1 = y1 + ny * (half + aa);
    float px0 = x0 - nx * (half + aa), py0 = y0 - ny * (half + aa);
    float px1 = x1 - nx * (half + aa), py1 = y1 - ny * (half + aa);
    fly_gpu_push_tri(g, ox0, oy0, ox1, oy1, ax1, ay1, z, z, col);
    fly_gpu_push_tri(g, ox0, oy0, ax1, ay1, ax0, ay0, z, col, col);
    fly_gpu_push_tri(g, bx0, by0, bx1, by1, px1, py1, col, col, z);
    fly_gpu_push_tri(g, bx0, by0, px1, py1, px0, py0, col, z, z);
}

void fly_gpu_push_bezier_aa(fly_gpu_t *g, float x0, float y0, float x1, float y1,
                            float x2, float y2, float x3, float y3,
                            float thickness, fly_rgba_t col, int segments) {
    if (segments < 4) segments = 16;
    float px = x0, py = y0;
    for (int i = 1; i <= segments; i++) {
        float t = (float)i / (float)segments;
        float u = 1.0f - t;
        float nx = u*u*u*x0 + 3*u*u*t*x1 + 3*u*t*t*x2 + t*t*t*x3;
        float ny = u*u*u*y0 + 3*u*u*t*y1 + 3*u*t*t*y2 + t*t*t*y3;
        fly_gpu_push_line_aa(g, px, py, nx, ny, thickness, col);
        px = nx;
        py = ny;
    }
}

static void emoji_clear(fly_gpu_t *g) {
    for (uint32_t i = 0; i < FLY_EMOJI_CACHE_CAP; i++) fly_gpu_destroy_image(g, g->emoji[i].tex);
    memset(g->emoji, 0, sizeof(g->emoji));
    g->emoji_count = 0;
}

/* One small texture per emoji and size, decoded from the PNG inside the font. */
static SDL_GPUTexture *emoji_texture(fly_gpu_t *g, hb_font_t *font, uint32_t glyph, uint32_t px) {
    uint64_t key = ((uint64_t)px << 32) | glyph;
    uint32_t i = (uint32_t)((key * 11400714819323198485ULL) >> 40) % FLY_EMOJI_CACHE_CAP;
    for (; g->emoji[i].key; i = (i + 1) % FLY_EMOJI_CACHE_CAP) if (g->emoji[i].key == key) return g->emoji[i].tex;
    if (g->emoji_count >= FLY_EMOJI_CACHE_CAP * 3 / 4) return nullptr; /* emptied at the start of the next frame */

    hb_blob_t *png = hb_ot_color_glyph_reference_png(font, glyph);
    unsigned int n = 0;
    const char *data = hb_blob_get_data(png, &n);
    uint8_t *rgba = nullptr;
    uint32_t w = 0, h = 0;
    float lw, lh;
    if (n > 0 && fly_img_load_mem((const uint8_t *)data, n, 1024, 1024, &rgba, &w, &h, &lw, &lh)) {
        g->emoji[i].tex = fly_gpu_create_image_rgba(g, rgba, w, h);
    }
    free(rgba);
    hb_blob_destroy(png);
    g->emoji[i].key = key;
    g->emoji_count++;
    return g->emoji[i].tex;
}

void fly_gpu_push_text(fly_gpu_t *g, fly_text_engine_t *te, const fly_shaped_line_t *line,
                       float x, float y, fly_rgba_t color) {
    if (!line || line->glyph_count == 0) return;
    float inv_scale = 1.0f / te->dpi_scale;
    float baseline_y = y + line->ascent;

    for (size_t i = 0; i < line->glyph_count; i++) {
        const fly_shaped_glyph_t *sg = &line->glyphs[i];
        if (sg->face_idx == te->fonts.emoji_face) {
            fly_fonts_set_face_size(&te->fonts, sg->face_idx, sg->px_size);
            hb_font_t *font = te->fonts.faces[sg->face_idx].hb_font;
            hb_glyph_extents_t ex;
            SDL_GPUTexture *tex = emoji_texture(g, font, sg->glyph_id, sg->px_size);
            if (!tex || !hb_font_get_glyph_extents(font, sg->glyph_id, &ex)) continue;
            float k = inv_scale / 64.0f;
            fly_gpu_push_image(g, tex, x + sg->pen_x + (float)ex.x_bearing * k, baseline_y + sg->pen_y - (float)ex.y_bearing * k,
                               (float)ex.width * k, (float)-ex.height * k, (fly_rgba_t){ 1, 1, 1, color.a });
            continue;
        }
        const fly_glyph_entry_t *ge = fly_text_get_glyph(te, sg->face_idx, sg->glyph_id, sg->px_size);
        if (!ge || ge->w == 0 || ge->h == 0) continue;

        float gx0 = floorf((x + sg->pen_x) * te->dpi_scale + 0.5f) * inv_scale + (float)ge->bearing_x * inv_scale;
        float gy0 = floorf((baseline_y + sg->pen_y) * te->dpi_scale + 0.5f) * inv_scale - (float)ge->bearing_y * inv_scale;
        float gx1 = gx0 + (float)ge->w * inv_scale;
        float gy1 = gy0 + (float)ge->h * inv_scale;
        float u0 = (float)ge->u0 / (float)FLY_ATLAS_W;
        float v0 = (float)ge->v0 / (float)FLY_ATLAS_H;
        float u1 = (float)(ge->u0 + ge->w) / (float)FLY_ATLAS_W;
        float v1 = (float)(ge->v0 + ge->h) / (float)FLY_ATLAS_H;

        if (!ensure_cap((void **)&g->text_verts, &g->text_cap, g->text_count + 6, sizeof(fly_text_vertex_t))) return;
        uint32_t start = (uint32_t)g->text_count;
        g->text_verts[g->text_count++] = (fly_text_vertex_t){ {gx0, gy0}, {u0, v0}, {color.r, color.g, color.b, color.a} };
        g->text_verts[g->text_count++] = (fly_text_vertex_t){ {gx1, gy0}, {u1, v0}, {color.r, color.g, color.b, color.a} };
        g->text_verts[g->text_count++] = (fly_text_vertex_t){ {gx1, gy1}, {u1, v1}, {color.r, color.g, color.b, color.a} };
        g->text_verts[g->text_count++] = (fly_text_vertex_t){ {gx0, gy0}, {u0, v0}, {color.r, color.g, color.b, color.a} };
        g->text_verts[g->text_count++] = (fly_text_vertex_t){ {gx1, gy1}, {u1, v1}, {color.r, color.g, color.b, color.a} };
        g->text_verts[g->text_count++] = (fly_text_vertex_t){ {gx0, gy1}, {u0, v1}, {color.r, color.g, color.b, color.a} };
    record_cmd(g, FLY_DRAW_TEXT, start, 6);
    }
}

SDL_GPUTexture *fly_gpu_create_image_rgba(fly_gpu_t *g, const uint8_t *rgba, uint32_t w, uint32_t h) {
    if (!g || !g->device || !rgba || w == 0 || h == 0) return nullptr;
    SDL_GPUTextureCreateInfo ci = {
        .type = SDL_GPU_TEXTURETYPE_2D,
        .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
        .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER,
        .width = w, .height = h,
        .layer_count_or_depth = 1, .num_levels = 1,
    };
    SDL_GPUTexture *tex = SDL_CreateGPUTexture(g->device, &ci);
    if (!tex) return nullptr;
    uint32_t bytes = w * h * 4;
    SDL_GPUTransferBufferCreateInfo tci = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = bytes };
    SDL_GPUTransferBuffer *xb = SDL_CreateGPUTransferBuffer(g->device, &tci);
    if (!xb) { SDL_ReleaseGPUTexture(g->device, tex); return nullptr; }
    void *mapped = SDL_MapGPUTransferBuffer(g->device, xb, false);
    if (mapped) {
        memcpy(mapped, rgba, bytes);
        SDL_UnmapGPUTransferBuffer(g->device, xb);
        SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(g->device);
        if (cmd) {
            SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cmd);
            SDL_GPUTextureTransferInfo src = { .transfer_buffer = xb, .offset = 0, .pixels_per_row = w, .rows_per_layer = h };
            SDL_GPUTextureRegion dst = { .texture = tex, .w = w, .h = h, .d = 1 };
            SDL_UploadToGPUTexture(cp, &src, &dst, false);
            SDL_EndGPUCopyPass(cp);
            SDL_SubmitGPUCommandBuffer(cmd);
        }
    }
    SDL_ReleaseGPUTransferBuffer(g->device, xb);
    return tex;
}

void fly_gpu_destroy_image(fly_gpu_t *g, SDL_GPUTexture *tex) {
    if (g && g->device && tex) SDL_ReleaseGPUTexture(g->device, tex);
}

void fly_gpu_push_image(fly_gpu_t *g, SDL_GPUTexture *tex, float x, float y, float w, float h, fly_rgba_t tint) {
    if (!g || !tex || w <= 0.0f || h <= 0.0f) return;
    if (!ensure_cap((void **)&g->text_verts, &g->text_cap, g->text_count + 6, sizeof(fly_text_vertex_t))) return;
    uint32_t start = (uint32_t)g->text_count;
    float x1 = x + w, y1 = y + h;
    g->text_verts[g->text_count++] = (fly_text_vertex_t){ {x, y},  {0, 0}, {tint.r, tint.g, tint.b, tint.a} };
    g->text_verts[g->text_count++] = (fly_text_vertex_t){ {x1, y}, {1, 0}, {tint.r, tint.g, tint.b, tint.a} };
    g->text_verts[g->text_count++] = (fly_text_vertex_t){ {x1, y1},{1, 1}, {tint.r, tint.g, tint.b, tint.a} };
    g->text_verts[g->text_count++] = (fly_text_vertex_t){ {x, y},  {0, 0}, {tint.r, tint.g, tint.b, tint.a} };
    g->text_verts[g->text_count++] = (fly_text_vertex_t){ {x1, y1},{1, 1}, {tint.r, tint.g, tint.b, tint.a} };
    g->text_verts[g->text_count++] = (fly_text_vertex_t){ {x, y1}, {0, 1}, {tint.r, tint.g, tint.b, tint.a} };
    if (!ensure_cap((void **)&g->cmds, &g->cmd_cap, g->cmd_count + 1, sizeof(fly_draw_cmd_t))) return;
    g->cmds[g->cmd_count++] = (fly_draw_cmd_t){ .kind = FLY_DRAW_IMAGE, .offset = start, .count = 6, .texture = tex };
}

static SDL_Rect clamp_rect(SDL_Rect r, int max_w, int max_h) {
    if (r.x < 0) { r.w += r.x; r.x = 0; }
    if (r.y < 0) { r.h += r.y; r.y = 0; }
    if (r.x + r.w > max_w) r.w = max_w - r.x;
    if (r.y + r.h > max_h) r.h = max_h - r.y;
    if (r.w < 0) r.w = 0;
    if (r.h < 0) r.h = 0;
    return r;
}

void fly_gpu_push_scissor(fly_gpu_t *g, float x, float y, float w, float h) {
    int pw = (int)lroundf(g->logical_w * g->dpi_scale);
    int ph = (int)lroundf(g->logical_h * g->dpi_scale);
    SDL_Rect r = {
        .x = (int)floorf(x * g->dpi_scale),
        .y = (int)floorf(y * g->dpi_scale),
        .w = (int)ceilf(w * g->dpi_scale),
        .h = (int)ceilf(h * g->dpi_scale),
    };
    if (g->scissor_depth > 0) {
        SDL_Rect p = g->scissor_stack[g->scissor_depth - 1];
        int x0 = r.x > p.x ? r.x : p.x;
        int y0 = r.y > p.y ? r.y : p.y;
        int x1 = (r.x + r.w) < (p.x + p.w) ? (r.x + r.w) : (p.x + p.w);
        int y1 = (r.y + r.h) < (p.y + p.h) ? (r.y + r.h) : (p.y + p.h);
        r = (SDL_Rect){ x0, y0, x1 - x0, y1 - y0 };
    }
    r = clamp_rect(r, pw, ph);
    if (g->scissor_depth < 16) g->scissor_stack[g->scissor_depth++] = r;
    if (!ensure_cap((void **)&g->cmds, &g->cmd_cap, g->cmd_count + 1, sizeof(fly_draw_cmd_t))) return;
    g->cmds[g->cmd_count++] = (fly_draw_cmd_t){ .kind = FLY_DRAW_SCISSOR, .scissor = r };
}

void fly_gpu_pop_scissor(fly_gpu_t *g) {
    if (g->scissor_depth > 0) g->scissor_depth--;
    SDL_Rect r = (g->scissor_depth > 0)
        ? g->scissor_stack[g->scissor_depth - 1]
        : (SDL_Rect){ 0, 0, (int)lroundf(g->logical_w * g->dpi_scale), (int)lroundf(g->logical_h * g->dpi_scale) };
    if (!ensure_cap((void **)&g->cmds, &g->cmd_cap, g->cmd_count + 1, sizeof(fly_draw_cmd_t))) return;
    g->cmds[g->cmd_count++] = (fly_draw_cmd_t){ .kind = FLY_DRAW_SCISSOR, .scissor = r };
}

static void ensure_gpu_buf(SDL_GPUDevice *dev, SDL_GPUBuffer **buf, uint32_t *cap, uint32_t needed) {
    if (needed == 0 || (needed <= *cap && *buf)) return;
    if (*buf) SDL_ReleaseGPUBuffer(dev, *buf);
    uint32_t ncap = (*cap == 0) ? 65536 : *cap;
    while (ncap < needed) ncap *= 2;
    SDL_GPUBufferCreateInfo ci = { .usage = SDL_GPU_BUFFERUSAGE_VERTEX, .size = ncap };
    *buf = SDL_CreateGPUBuffer(dev, &ci);
    *cap = ncap;
}

bool fly_gpu_end_frame(fly_gpu_t *g, fly_text_engine_t *te, fly_rgba_t clear_color) {
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(g->device);
    if (!cmd) return false;

    SDL_GPUTexture *swap_tex = nullptr;
    uint32_t sw = 0, sh = 0;
    if (!SDL_WaitAndAcquireGPUSwapchainTexture(cmd, g->window, &swap_tex, &sw, &sh) || !swap_tex) {
        SDL_SubmitGPUCommandBuffer(cmd);
        return true;
    }

    uint32_t sdf_bytes = (uint32_t)(g->sdf_count * sizeof(fly_sdf_vertex_t));
    uint32_t vec_bytes = (uint32_t)(g->vec_count * sizeof(fly_vec_vertex_t));
    uint32_t txt_bytes = (uint32_t)(g->text_count * sizeof(fly_text_vertex_t));
    uint32_t total_bytes = sdf_bytes + vec_bytes + txt_bytes;

    ensure_gpu_buf(g->device, &g->sdf_buf, &g->sdf_buf_cap, sdf_bytes);
    ensure_gpu_buf(g->device, &g->vec_buf, &g->vec_buf_cap, vec_bytes);
    ensure_gpu_buf(g->device, &g->text_buf, &g->text_buf_cap, txt_bytes);

    if (total_bytes > g->xfer_cap || !g->xfer_buf) {
        if (g->xfer_buf) SDL_ReleaseGPUTransferBuffer(g->device, g->xfer_buf);
        uint32_t ncap = (g->xfer_cap == 0) ? 262144 : g->xfer_cap;
        while (ncap < total_bytes) ncap *= 2;
        SDL_GPUTransferBufferCreateInfo tci = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = ncap };
        g->xfer_buf = SDL_CreateGPUTransferBuffer(g->device, &tci);
        g->xfer_cap = ncap;
    }

    if (total_bytes > 0 || te->atlas_dirty) {
        SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cmd);
        if (total_bytes > 0 && g->xfer_buf) {
            uint8_t *mapped = (uint8_t *)SDL_MapGPUTransferBuffer(g->device, g->xfer_buf, true);
            if (mapped) {
                uint32_t off = 0;
                if (sdf_bytes) { memcpy(mapped + off, g->sdf_verts, sdf_bytes); off += sdf_bytes; }
                if (vec_bytes) { memcpy(mapped + off, g->vec_verts, vec_bytes); off += vec_bytes; }
                if (txt_bytes) { memcpy(mapped + off, g->text_verts, txt_bytes); }
                SDL_UnmapGPUTransferBuffer(g->device, g->xfer_buf);

                off = 0;
                if (sdf_bytes) {
                    SDL_GPUTransferBufferLocation src = { .transfer_buffer = g->xfer_buf, .offset = off };
                    SDL_GPUBufferRegion dst = { .buffer = g->sdf_buf, .offset = 0, .size = sdf_bytes };
                    SDL_UploadToGPUBuffer(cp, &src, &dst, true);
                    off += sdf_bytes;
                }
                if (vec_bytes) {
                    SDL_GPUTransferBufferLocation src = { .transfer_buffer = g->xfer_buf, .offset = off };
                    SDL_GPUBufferRegion dst = { .buffer = g->vec_buf, .offset = 0, .size = vec_bytes };
                    SDL_UploadToGPUBuffer(cp, &src, &dst, true);
                    off += vec_bytes;
                }
                if (txt_bytes) {
                    SDL_GPUTransferBufferLocation src = { .transfer_buffer = g->xfer_buf, .offset = off };
                    SDL_GPUBufferRegion dst = { .buffer = g->text_buf, .offset = 0, .size = txt_bytes };
                    SDL_UploadToGPUBuffer(cp, &src, &dst, true);
                }
            }
        }
        if (te->atlas_dirty && g->atlas_xfer && g->atlas_tex) {
            void *amap = SDL_MapGPUTransferBuffer(g->device, g->atlas_xfer, true);
            if (amap) {
                memcpy(amap, te->atlas_pixels, FLY_ATLAS_W * FLY_ATLAS_H);
                SDL_UnmapGPUTransferBuffer(g->device, g->atlas_xfer);
                SDL_GPUTextureTransferInfo tsrc = {
                    .transfer_buffer = g->atlas_xfer,
                    .offset = 0,
                    .pixels_per_row = FLY_ATLAS_W,
                    .rows_per_layer = FLY_ATLAS_H,
                };
                SDL_GPUTextureRegion tdst = { .texture = g->atlas_tex, .w = FLY_ATLAS_W, .h = FLY_ATLAS_H, .d = 1 };
                SDL_UploadToGPUTexture(cp, &tsrc, &tdst, true);
                te->atlas_dirty = false;
            }
        }
        SDL_EndGPUCopyPass(cp);
    }

    SDL_GPUColorTargetInfo cti = {
        .texture = swap_tex,
        .clear_color = { clear_color.r, clear_color.g, clear_color.b, clear_color.a },
        .load_op = SDL_GPU_LOADOP_CLEAR,
        .store_op = SDL_GPU_STOREOP_STORE,
    };
    SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cmd, &cti, 1, nullptr);
    SDL_Rect full_sc = { 0, 0, (int)sw, (int)sh };
    SDL_SetGPUScissor(rp, &full_sc);

    float uniforms[4] = { g->logical_w, g->logical_h, 0.0f, 0.0f };
    int bound_kind = -1;

    for (size_t i = 0; i < g->cmd_count; i++) {
        const fly_draw_cmd_t *dc = &g->cmds[i];
        if (dc->kind == FLY_DRAW_SCISSOR) {
            SDL_Rect r = clamp_rect(dc->scissor, (int)sw, (int)sh);
            SDL_SetGPUScissor(rp, &r);
            continue;
        }
        if (dc->kind == FLY_DRAW_SDF && g->sdf_buf) {
            if (bound_kind != FLY_DRAW_SDF) {
                SDL_BindGPUGraphicsPipeline(rp, g->pipe_sdf);
                SDL_GPUBufferBinding bb = { .buffer = g->sdf_buf, .offset = 0 };
                SDL_BindGPUVertexBuffers(rp, 0, &bb, 1);
                SDL_PushGPUVertexUniformData(cmd, 0, uniforms, sizeof(uniforms));
                bound_kind = FLY_DRAW_SDF;
            }
            SDL_DrawGPUPrimitives(rp, dc->count, 1, dc->offset, 0);
        } else if (dc->kind == FLY_DRAW_VEC && g->vec_buf) {
            if (bound_kind != FLY_DRAW_VEC) {
                SDL_BindGPUGraphicsPipeline(rp, g->pipe_vec);
                SDL_GPUBufferBinding bb = { .buffer = g->vec_buf, .offset = 0 };
                SDL_BindGPUVertexBuffers(rp, 0, &bb, 1);
                SDL_PushGPUVertexUniformData(cmd, 0, uniforms, sizeof(uniforms));
                bound_kind = FLY_DRAW_VEC;
            }
            SDL_DrawGPUPrimitives(rp, dc->count, 1, dc->offset, 0);
        } else if (dc->kind == FLY_DRAW_TEXT && g->text_buf) {
            if (bound_kind != FLY_DRAW_TEXT) {
                SDL_BindGPUGraphicsPipeline(rp, g->pipe_text);
                SDL_GPUBufferBinding bb = { .buffer = g->text_buf, .offset = 0 };
                SDL_BindGPUVertexBuffers(rp, 0, &bb, 1);
                SDL_GPUTextureSamplerBinding tb = { .texture = g->atlas_tex, .sampler = g->atlas_sampler };
                SDL_BindGPUFragmentSamplers(rp, 0, &tb, 1);
                SDL_PushGPUVertexUniformData(cmd, 0, uniforms, sizeof(uniforms));
                bound_kind = FLY_DRAW_TEXT;
            }
            SDL_DrawGPUPrimitives(rp, dc->count, 1, dc->offset, 0);
        } else if (dc->kind == FLY_DRAW_IMAGE && g->text_buf && dc->texture && g->pipe_img) {
            SDL_BindGPUGraphicsPipeline(rp, g->pipe_img);
            SDL_GPUBufferBinding bb = { .buffer = g->text_buf, .offset = 0 };
            SDL_BindGPUVertexBuffers(rp, 0, &bb, 1);
            SDL_GPUTextureSamplerBinding tb = { .texture = dc->texture, .sampler = g->atlas_sampler };
            SDL_BindGPUFragmentSamplers(rp, 0, &tb, 1);
            SDL_PushGPUVertexUniformData(cmd, 0, uniforms, sizeof(uniforms));
            bound_kind = -1;
            SDL_DrawGPUPrimitives(rp, dc->count, 1, dc->offset, 0);
        }
    }

    SDL_EndGPURenderPass(rp);
    SDL_SubmitGPUCommandBuffer(cmd);
    return true;
}

const char *fly_gpu_driver_name(const fly_gpu_t *g) {
    if (!g || !g->device) return "none";
    const char *n = SDL_GetGPUDeviceDriver(g->device);
    return n ? n : "unknown";
}
