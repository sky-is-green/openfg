#version 450

layout(location = 0) in vec2 UV;
layout(location = 0) out vec4 Color;

layout(set = 0, binding = 0) uniform samplerBuffer OverlayPixels;

layout(push_constant) uniform Push {
    vec4 rect;   // x, y, width, height in pixels (top-left origin)
    vec4 params; // extent.x, extent.y, opacity, padding
} pc;

void main() {
    const ivec2 size = ivec2(pc.rect.zw);
    ivec2 pixel = ivec2(floor(UV * vec2(size)));
    pixel = clamp(pixel, ivec2(0), max(size - 1, ivec2(0)));
    const vec4 texel = texelFetch(OverlayPixels, pixel.y * size.x + pixel.x);
    Color = vec4(texel.rgb, texel.a * pc.params.z);
}
