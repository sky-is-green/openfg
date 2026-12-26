#version 450

layout(location = 0) out vec2 UV;

layout(push_constant) uniform Push {
    vec4 rect;   // x, y, width, height in pixels (top-left origin)
    vec4 params; // extent.x, extent.y, opacity, padding
} pc;

void main() {
    const vec2 corners[6] = vec2[6](
        vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(0.0, 1.0),
        vec2(0.0, 1.0), vec2(1.0, 0.0), vec2(1.0, 1.0));
    const vec2 corner = corners[gl_VertexIndex];
    const vec2 pixel = pc.rect.xy + corner * pc.rect.zw;
    UV = corner;
    gl_Position = vec4(pixel / pc.params.xy * 2.0 - 1.0, 0.0, 1.0);
}
