#ifndef FLY_GUI_SHADERS_H
#define FLY_GUI_SHADERS_H

/*
 * Embedded SDL_GPU shaders.
 * macOS (Metal): raw MSL compiled directly by Metal at device init (zero offline tool dep).
 * Linux (Vulkan): SPIR-V bytecode arrays generated from matching GLSL/HLSL (tracked for G4 Linux pass).
 */

#if defined(__APPLE__)

/* Pipeline 1: sdf_box — rounded rectangle + uniform/per-side border with analytic SDF AA. */
static const char FLY_MSL_SDF_BOX[] =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct Uniforms { float2 viewport; float2 _pad; };\n"
    "struct VSIn {\n"
    "    float2 pos       [[attribute(0)]];\n"
    "    float2 center    [[attribute(1)]];\n"
    "    float2 half_size [[attribute(2)]];\n"
    "    float4 radii     [[attribute(3)]];\n" /* tl, tr, br, bl */
    "    float4 fill      [[attribute(4)]];\n"
    "    float4 border    [[attribute(5)]];\n"
    "    float4 bw        [[attribute(6)]];\n" /* left, right, top, bottom */
    "};\n"
    "struct VSOut {\n"
    "    float4 clip_pos  [[position]];\n"
    "    float2 world_pos;\n"
    "    float2 center;\n"
    "    float2 half_size;\n"
    "    float4 radii;\n"
    "    float4 fill;\n"
    "    float4 border;\n"
    "    float4 bw;\n"
    "};\n"
    "static float sd_rrect(float2 p, float2 b, float4 r) {\n"
    "    float rx = (p.x > 0.0) ? ((p.y > 0.0) ? r.z : r.y) : ((p.y > 0.0) ? r.w : r.x);\n"
    "    rx = min(rx, min(b.x, b.y));\n"
    "    float2 q = abs(p) - b + float2(rx);\n"
    "    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - rx;\n"
    "}\n"
    "vertex VSOut vs_main(VSIn in [[stage_in]], constant Uniforms &u [[buffer(0)]]) {\n"
    "    VSOut out;\n"
    "    float2 ndc = float2((in.pos.x / u.viewport.x) * 2.0 - 1.0, 1.0 - (in.pos.y / u.viewport.y) * 2.0);\n"
    "    out.clip_pos = float4(ndc, 0.0, 1.0);\n"
    "    out.world_pos = in.pos;\n"
    "    out.center = in.center;\n"
    "    out.half_size = in.half_size;\n"
    "    out.radii = in.radii;\n"
    "    out.fill = in.fill;\n"
    "    out.border = in.border;\n"
    "    out.bw = in.bw;\n"
    "    return out;\n"
    "}\n"
    "fragment float4 fs_main(VSOut in [[stage_in]]) {\n"
    "    float2 p = in.world_pos - in.center;\n"
    "    float d_outer = sd_rrect(p, in.half_size, in.radii);\n"
    "    if (in.bw.y < 0.0) {\n" /* soft Gaussian SDF drop shadow / outer glow sentinel */
    "        if (in.bw.z > 0.0 && d_outer < 0.0) discard_fragment();\n" /* outer-only mask */
    "        float blur = max(-in.bw.y, 0.5);\n"
    "        float spread = in.bw.x;\n"
    "        float sd = max(d_outer - spread, 0.0);\n"
    "        float sigma = max(blur * 0.48, 0.5);\n"
    "        float a = in.fill.a * exp(-(sd * sd) / (2.0 * sigma * sigma));\n"
    "        if (a <= 0.002) discard_fragment();\n"
    "        return float4(in.fill.rgb, a);\n"
    "    }\n"
    "    float aa = max(fwidth(d_outer), 0.75);\n"
    "    float cov_outer = 1.0 - smoothstep(-aa * 0.5, aa * 0.5, d_outer);\n"
    "    if (cov_outer <= 0.001) discard_fragment();\n"
    "    float max_bw = max(max(in.bw.x, in.bw.y), max(in.bw.z, in.bw.w));\n"
    "    float4 col = in.fill;\n"
    "    if (max_bw > 0.0 && in.border.a > 0.0) {\n"
    "        float2 inner_half = max(in.half_size - float2(0.5 * (in.bw.x + in.bw.y), 0.5 * (in.bw.z + in.bw.w)), float2(0.0));\n"
    "        float2 inner_shift = float2(0.5 * (in.bw.x - in.bw.y), 0.5 * (in.bw.z - in.bw.w));\n"
    "        float4 inner_r = max(in.radii - float4(min(in.bw.x, in.bw.z), min(in.bw.y, in.bw.z), min(in.bw.y, in.bw.w), min(in.bw.x, in.bw.w)), float4(0.0));\n"
    "        float d_inner = sd_rrect(p - inner_shift, inner_half, inner_r);\n"
    "        float cov_inner = 1.0 - smoothstep(-aa * 0.5, aa * 0.5, d_inner);\n"
    "        float b_mix = clamp(1.0 - cov_inner, 0.0, 1.0);\n"
    "        col = mix(in.fill, in.border, b_mix);\n"
    "    }\n"
    "    return float4(col.rgb, col.a * cov_outer);\n"
    "}\n";

/* Pipeline 2: vector_aa — colored triangles for AA polylines, Bezier curves, charts, and fills. */
static const char FLY_MSL_VECTOR[] =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct Uniforms { float2 viewport; float2 _pad; };\n"
    "struct VSIn {\n"
    "    float2 pos   [[attribute(0)]];\n"
    "    float4 color [[attribute(1)]];\n"
    "};\n"
    "struct VSOut {\n"
    "    float4 clip_pos [[position]];\n"
    "    float4 color;\n"
    "};\n"
    "vertex VSOut vs_main(VSIn in [[stage_in]], constant Uniforms &u [[buffer(0)]]) {\n"
    "    VSOut out;\n"
    "    float2 ndc = float2((in.pos.x / u.viewport.x) * 2.0 - 1.0, 1.0 - (in.pos.y / u.viewport.y) * 2.0);\n"
    "    out.clip_pos = float4(ndc, 0.0, 1.0);\n"
    "    out.color = in.color;\n"
    "    return out;\n"
    "}\n"
    "fragment float4 fs_main(VSOut in [[stage_in]]) {\n"
    "    return in.color;\n"
    "}\n";

/* Pipeline 3: text_atlas — R8 coverage glyph atlas tinted by RGBA text color. */
static const char FLY_MSL_TEXT[] =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct Uniforms { float2 viewport; float2 _pad; };\n"
    "struct VSIn {\n"
    "    float2 pos   [[attribute(0)]];\n"
    "    float2 uv    [[attribute(1)]];\n"
    "    float4 color [[attribute(2)]];\n"
    "};\n"
    "struct VSOut {\n"
    "    float4 clip_pos [[position]];\n"
    "    float2 uv;\n"
    "    float4 color;\n"
    "};\n"
    "vertex VSOut vs_main(VSIn in [[stage_in]], constant Uniforms &u [[buffer(0)]]) {\n"
    "    VSOut out;\n"
    "    float2 ndc = float2((in.pos.x / u.viewport.x) * 2.0 - 1.0, 1.0 - (in.pos.y / u.viewport.y) * 2.0);\n"
    "    out.clip_pos = float4(ndc, 0.0, 1.0);\n"
    "    out.uv = in.uv;\n"
    "    out.color = in.color;\n"
    "    return out;\n"
    "}\n"
    "fragment float4 fs_main(VSOut in [[stage_in]],\n"
    "                        texture2d<float> atlas [[texture(0)]],\n"
    "                        sampler samp [[sampler(0)]]) {\n"
    "    float cov = atlas.sample(samp, in.uv).r;\n"
    "    if (cov <= 0.002) discard_fragment();\n"
    "    /* Strong gamma-aware stem darkening for thick, crisp terminal-grade strokes. */\n"
    "    float crisp = pow(clamp(cov, 0.0, 1.0), 0.54);\n"
    "    return float4(in.color.rgb, in.color.a * crisp);\n"
    "}\n";

/* Pipeline 4: image_quad — RGBA8 texture quad for inline PNG/SVG/SQLite blob previews. */
static const char FLY_MSL_IMAGE[] =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct Uniforms { float2 viewport; float2 _pad; };\n"
    "struct VSIn {\n"
    "    float2 pos  [[attribute(0)]];\n"
    "    float2 uv   [[attribute(1)]];\n"
    "    float4 tint [[attribute(2)]];\n"
    "};\n"
    "struct VSOut {\n"
    "    float4 clip_pos [[position]];\n"
    "    float2 uv;\n"
    "    float4 tint;\n"
    "};\n"
    "vertex VSOut vs_main(VSIn in [[stage_in]], constant Uniforms &u [[buffer(0)]]) {\n"
    "    VSOut out;\n"
    "    float2 ndc = float2((in.pos.x / u.viewport.x) * 2.0 - 1.0, 1.0 - (in.pos.y / u.viewport.y) * 2.0);\n"
    "    out.clip_pos = float4(ndc, 0.0, 1.0);\n"
    "    out.uv = in.uv;\n"
    "    out.tint = in.tint;\n"
    "    return out;\n"
    "}\n"
    "fragment float4 fs_main(VSOut in [[stage_in]],\n"
    "                        texture2d<float> img [[texture(0)]],\n"
    "                        sampler samp [[sampler(0)]]) {\n"
    "    return img.sample(samp, in.uv) * in.tint;\n"
    "}\n";

#else /* !__APPLE__ */

#include "gui_shaders_spirv.h"

#endif /* __APPLE__ */

#endif /* FLY_GUI_SHADERS_H */
