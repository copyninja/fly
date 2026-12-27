#version 450
layout(location = 0) in vec2 in_uv;
layout(location = 1) in vec4 in_color;
layout(set = 2, binding = 0) uniform sampler2D atlas;
layout(location = 0) out vec4 out_color;
void main() {
    float cov = texture(atlas, in_uv).r;
    if (cov <= 0.002) discard;
    float crisp = pow(clamp(cov, 0.0, 1.0), 0.72);
    out_color = vec4(in_color.rgb, in_color.a * crisp);
}
