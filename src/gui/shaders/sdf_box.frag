#version 450
layout(location = 0) in vec2 in_world;
layout(location = 1) in vec2 in_center;
layout(location = 2) in vec2 in_half;
layout(location = 3) in vec4 in_radii;
layout(location = 4) in vec4 in_fill;
layout(location = 5) in vec4 in_border;
layout(location = 6) in vec4 in_bw;

layout(location = 0) out vec4 out_color;

float sd_rrect(vec2 p, vec2 b, vec4 r) {
    float rx = (p.x > 0.0) ? ((p.y > 0.0) ? r.z : r.y) : ((p.y > 0.0) ? r.w : r.x);
    rx = min(rx, min(b.x, b.y));
    vec2 q = abs(p) - b + vec2(rx);
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - rx;
}

void main() {
    vec2 p = in_world - in_center;
    float d_outer = sd_rrect(p, in_half, in_radii);
    float aa = max(fwidth(d_outer), 0.75);
    float cov_outer = 1.0 - smoothstep(-aa * 0.5, aa * 0.5, d_outer);
    if (cov_outer <= 0.001) discard;
    float max_bw = max(max(in_bw.x, in_bw.y), max(in_bw.z, in_bw.w));
    vec4 col = in_fill;
    if (max_bw > 0.0 && in_border.a > 0.0) {
        vec2 ih = max(in_half - vec2(0.5 * (in_bw.x + in_bw.y), 0.5 * (in_bw.z + in_bw.w)), vec2(0.0));
        vec2 ishift = vec2(0.5 * (in_bw.x - in_bw.y), 0.5 * (in_bw.z - in_bw.w));
        vec4 ir = max(in_radii - max_bw, vec4(0.0));
        float d_inner = sd_rrect(p - ishift, ih, ir);
        float cov_inner = 1.0 - smoothstep(-aa * 0.5, aa * 0.5, d_inner);
        col = mix(in_fill, in_border, clamp(1.0 - cov_inner, 0.0, 1.0));
    }
    out_color = vec4(col.rgb, col.a * cov_outer);
}
