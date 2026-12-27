#version 450
layout(location = 0) in vec2 in_uv;
layout(location = 1) in vec4 in_tint;
layout(set = 2, binding = 0) uniform sampler2D img;
layout(location = 0) out vec4 out_color;
void main() {
    out_color = texture(img, in_uv) * in_tint;
}
