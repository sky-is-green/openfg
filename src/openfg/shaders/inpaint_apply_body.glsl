// Experimental FSR3-style inpainting composite.
//
// The pyramid holds premultiplied colour and validity coverage. Mip 0 is the
// just-interpolated frame; deeper mips carry lower-frequency colour from
// valid neighbours into low-confidence/hole regions.

layout(local_size_x = 8, local_size_y = 8) in;

layout(set = 0, binding = 0) uniform sampler uSampler;
layout(set = 0, binding = 1) uniform texture2DArray uPyramid;
#if OPENFG_HDR
layout(set = 0, binding = 11, rgba16f) uniform image2DArray uOut;
#else
layout(set = 0, binding = 11, rgba8) uniform image2DArray uOut;
#endif

layout(push_constant) uniform PC {
    uint width;
    uint height;
    float t;
    float flowScale;
    int level;
    int radius;
    int flags;
    int pad0;
    uint layerA;
    uint layerB;
    uint dstLayer;
    uint pad2;
} pc;

void main() {
    ivec2 size = ivec2(imageSize(uOut).xy);
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(p, size)))
        return;

    int layer = int(pc.dstLayer);
    vec2 uv = (vec2(p) + 0.5) / vec2(size);

    vec4 base = textureLod(
        sampler2DArray(uPyramid, uSampler), vec3(uv, float(layer)), 0.0);
    float valid = clamp(base.a, 0.0, 1.0);
    float hole = 1.0 - valid;
    vec3 original = valid > 1e-4 ? base.rgb / valid : vec3(0.0);

    if (hole <= 1e-5) {
        imageStore(uOut, ivec3(p, layer), vec4(original, 1.0));
        return;
    }

    vec3 accumRgb = vec3(0.0);
    float accumWeight = 0.0;
    // The constant must match Interpolator::kInpaintLevels (8). Finer mips
    // dominate; coarser mips fill holes from progressively wider footprints.
    for (int level = 0; level < 8; level++) {
        vec4 s = textureLod(
            sampler2DArray(uPyramid, uSampler),
            vec3(uv, float(layer)),
            float(level));
        float falloff = float(8 - level) / 8.0;
        falloff = falloff * falloff * falloff;
        accumRgb += s.rgb * falloff;
        accumWeight += s.a * falloff;
    }

    vec3 fill = accumWeight > 1e-5 ? accumRgb / accumWeight : original;
    vec3 result = mix(original, fill, hole);
    imageStore(uOut, ivec3(p, layer), vec4(result, 1.0));
}
