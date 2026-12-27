#version 450
layout(location = 0) in vec2 in_pos;
layout(location = 1) in vec2 in_center;
layout(location = 2) in vec2 in_half_size;
layout(location = 3) in vec4 in_radii;
layout(location = 4) in vec4 in_fill;
layout(location = 5) in vec4 in_border;
layout(location = 6) in vec4 in_bw;

layout(set = 1, binding = 0) uniform Uniforms { vec2 viewport; vec2 _pad; } u;

layout(location = 0) out vec2 out_world;
layout(location = 1) out vec2 out_center;
layout(location = 2) out vec2 out_half;
layout(location = 3) out vec4 out_radii;
layout(location = 4) out vec4 out_fill;
layout(location = 5) out vec4 out_border;
layout(location = 6) out vec4 out_bw;

void main() {
    vec2 ndc = vec2((in_pos.x / u.viewport.x) * 2.0 - 1.0, 1.0 - (in_pos.y / u.viewport.y) * 2.0);
    gl_Position = vec4(ndc, 0.0, 1.0);
    out_world = in_pos;
    out_center = in_center;
    out_half = in_half_size;
    out_radii = in_radii;
    out_fill = in_fill;
    out_border = in_border;
    out_bw = in_bw;
}
