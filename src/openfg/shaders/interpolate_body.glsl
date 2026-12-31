// Motion-compensated interpolation between two colour frames.
//
// Flow is stored at half resolution in full-resolution pixel units, so the
// shader samples it at the same normalised coordinate and scales by pc.flowScale.
//
// This file is included by interpolate.comp (RGBA8) and interpolate_hdr.comp
// (RGBA16F). The only format-dependent line is the output image declaration.
#include "common.glsl"

#if OPENFG_HDR
layout(set = 0, binding = 11, rgba16f) uniform image2DArray uOut;
#else
layout(set = 0, binding = 11, rgba8) uniform image2DArray uOut;
#endif
layout(set = 0, binding = 8, r8) uniform image2D uUiMask;

float sampleUiMask(vec2 uv) {
    ivec2 msize = imageSize(uUiMask);
    vec2 q = clamp(uv * vec2(msize) - 0.5, vec2(0.0), vec2(msize) - 1.0);
    ivec2 i = ivec2(floor(q));
    vec2 f = q - vec2(i);
    ivec2 i1 = min(i + ivec2(1), msize - 1);
    float a = imageLoad(uUiMask, i).r;
    float b = imageLoad(uUiMask, ivec2(i1.x, i.y)).r;
    float c = imageLoad(uUiMask, ivec2(i.x, i1.y)).r;
    float d = imageLoad(uUiMask, i1).r;
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    ivec2 size = ivec2(pc.width, pc.height);
    if (any(greaterThanEqual(p, size)))
        return;

    vec2 uv = (vec2(p) + 0.5) / vec2(size);

    // Baselines for latency/quality comparisons: repeat the current frame or
    // do a plain linear blend without touching the flow field.
    if ((pc.flags & 16384) != 0) {
        imageStore(uOut, ivec3(p, int(pc.dstLayer)),
            texture(sampler2DArray(uTexArray0, uSampler),
                vec3(uv, float(pc.layerB))));
        return;
    }
    if ((pc.flags & 32768) != 0) {
        vec4 a0 = texture(sampler2DArray(uTexArray0, uSampler),
            vec3(uv, float(pc.layerA)));
        vec4 b0 = texture(sampler2DArray(uTexArray0, uSampler),
            vec3(uv, float(pc.layerB)));
        imageStore(uOut, ivec3(p, int(pc.dstLayer)), mix(a0, b0, pc.t));
        return;
    }

    if ((pc.flags & 512) != 0) {
        ivec2 ts = textureSize(sampler2D(uTex3, uSampler), 0);
        ivec2 tile = clamp(p / 16, ivec2(0), ts - 1);
        imageStore(uOut, ivec3(p, int(pc.dstLayer)), vec4(vec3(texelFetch(sampler2D(uTex3, uSampler), tile, 0).r), 1.0));
        return;
    }

    if ((pc.flags & 256) != 0) {
        ivec2 ts = textureSize(sampler2D(uTex3, uSampler), 0);
        ivec2 tile = clamp(p / 16, ivec2(0), ts - 1);
        if (texelFetch(sampler2D(uTex3, uSampler), tile, 0).r < 0.5) {
            vec4 current = texture(sampler2DArray(uTexArray0, uSampler),
                vec3(uv, float(pc.layerB)));
            if ((pc.flags & 1048576) != 0)
                current.a = 0.0;
            imageStore(uOut, ivec3(p, int(pc.dstLayer)), current);
            return;
        }
    }

    // Debug: dump the current source layer unchanged.
    if ((pc.flags & 2) != 0) {
        imageStore(uOut, ivec3(p, int(pc.dstLayer)), texture(sampler2DArray(uTexArray0, uSampler),
            vec3(uv, float(pc.layerB))));
        return;
    }

    float t = pc.t;
    const float flowLimit = (pc.flags & 4194304) != 0 ? 512.0 : 192.0;
    vec2 flowRaw = texture(sampler2D(uTex2, uSampler), uv).xy;
    vec2 flow = flowRaw * pc.flowScale;
    if ((pc.flags & 2097152) != 0) {
        // Experimental multi-hypothesis flow at motion boundaries: test the
        // local flow and its 8 flow-map neighbours, keeping the candidate
        // whose warped pair is most consistent with the source frames.
        vec4 a0pre = texture(sampler2DArray(uTexArray0, uSampler),
            vec3(uv, float(pc.layerA)));
        vec4 b0pre = texture(sampler2DArray(uTexArray0, uSampler),
            vec3(uv, float(pc.layerB)));
        ivec2 fsz = textureSize(sampler2D(uTex2, uSampler), 0);
        vec2 fstep = 1.0 / vec2(fsz);
        const ivec2 OFFS[9] = ivec2[9](
            ivec2(0, 0), ivec2(1, 0), ivec2(-1, 0), ivec2(0, 1),
            ivec2(0, -1), ivec2(1, 1), ivec2(1, -1), ivec2(-1, 1),
            ivec2(-1, -1));
        float bestCost = 1e30;
        vec2 bestRaw = flowRaw;
        for (int ci = 0; ci < 9; ci++) {
            vec2 suv = clamp(uv + vec2(OFFS[ci]) * fstep,
                vec2(0.0), vec2(1.0));
            vec2 raw = texture(sampler2D(uTex2, uSampler), suv).xy;
            vec2 f = raw * pc.flowScale;
            if (length(f) > flowLimit)
                continue;
            vec2 d = f / vec2(size);
            vec2 ta = clamp(uv - t * d, vec2(0.0), vec2(1.0));
            vec2 tb = clamp(uv + (1.0 - t) * d, vec2(0.0), vec2(1.0));
            vec4 ca = texture(sampler2DArray(uTexArray0, uSampler),
                vec3(ta, float(pc.layerA)));
            vec4 cb = texture(sampler2DArray(uTexArray0, uSampler),
                vec3(tb, float(pc.layerB)));
            float ea = length(ca.rgb - b0pre.rgb);
            float eb = length(cb.rgb - a0pre.rgb);
            float cost = min(ea, eb) + 0.25 * length(ca.rgb - cb.rgb);
            if (cost < bestCost) {
                bestCost = cost;
                bestRaw = raw;
            }
        }
        flow = bestRaw * pc.flowScale;
    }
    if (length(flow) > flowLimit)
        flow = vec2(0.0);
    vec2 duv = flow / vec2(size);
    bool inpaintOn = (pc.flags & 1048576) != 0;

    // Reverse flow B -> A. When enabled, bidirectional mode refines to half
    // resolution and occlusion mode stops at quarter resolution. Either way it
    // is only used for the consistency test, never to warp.
    bool hasReverse = (pc.flags & (64 | 128)) != 0;
    float reverseScale = ((pc.flags & 64) != 0) ? 2.0 : 4.0;
    vec2 uvaRaw = uv - t * duv;
    vec2 uvbRaw = uv + (1.0 - t) * duv;
    bool oobA = any(lessThan(uvaRaw, vec2(0.0))) ||
        any(greaterThan(uvaRaw, vec2(1.0)));
    bool oobB = any(lessThan(uvbRaw, vec2(0.0))) ||
        any(greaterThan(uvbRaw, vec2(1.0)));
    vec2 bpos = clamp(uvbRaw, vec2(0.0), vec2(1.0));
    vec2 flowBA = hasReverse
        ? texture(sampler2D(uTex0, uSampler), bpos).xy * reverseScale
        : vec2(0.0);
    float consistency = hasReverse ? length(flow + flowBA) : 0.0;

    vec2 uva = clamp(uvaRaw, vec2(0.0), vec2(1.0));
    vec2 uvb = bpos;

    vec4 ca = texture(sampler2DArray(uTexArray0, uSampler), vec3(uva, float(pc.layerA)));
    vec4 cb = texture(sampler2DArray(uTexArray0, uSampler), vec3(uvb, float(pc.layerB)));

    if ((pc.flags & 8) != 0) {
        imageStore(uOut, ivec3(p, int(pc.dstLayer)), ca);
        return;
    }
    if ((pc.flags & 16) != 0) {
        imageStore(uOut, ivec3(p, int(pc.dstLayer)), cb);
        return;
    }

    // Unwarped samples, used both for static detail and as a fallback where
    // the flow is not trustworthy.
    vec4 a0 = texture(sampler2DArray(uTexArray0, uSampler), vec3(uv, float(pc.layerA)));
    vec4 b0 = texture(sampler2DArray(uTexArray0, uSampler), vec3(uv, float(pc.layerB)));

    // Per-side photo-consistency: compare each warped sample with the other
    // frame at the output position. The two errors differ where one side is
    // occluded, which is what makes the visibility weights meaningful.
    float ea = length(ca.rgb - b0.rgb);
    float eb = length(cb.rgb - a0.rgb);

    // Video-safe fallback. The cut score is the mean flow-compensated
    // residual over the whole frame, so a hard cut switches the entire frame
    // to the current one instead of leaving a blend patchwork.
    float cutScore = texelFetch(sampler2D(uTex1, uSampler), ivec2(0), 0).r;
    if ((pc.flags & 8192) != 0) {
        imageStore(uOut, ivec3(p, int(pc.dstLayer)), vec4(vec3(cutScore), 1.0));
        return;
    }
    if ((pc.flags & 4096) != 0 && cutScore > 0.08) {
        vec4 cut = b0;
        if (inpaintOn)
            cut.a = 0.0;
        imageStore(uOut, ivec3(p, int(pc.dstLayer)), cut);
        return;
    }

    // Soft visibility. Each side is compared with the other frame at the
    // output position, so the two errors differ at occlusions and the blend
    // leans toward the side that is consistent. The reverse-flow term is
    // optional (it costs a second flow field for very little gain).
    if ((pc.flags & 2048) != 0) {
        imageStore(uOut, ivec3(p, int(pc.dstLayer)), vec4(vec3(clamp(consistency / 20.0, 0.0, 1.0)), 1.0));
        return;
    }
    // Descending ramps written as 1 - smoothstep(lo, hi): GLSL leaves
    // smoothstep undefined when edge0 >= edge1.
    float flowConf = hasReverse ? 1.0 - smoothstep(2.0, 10.0, consistency) : 1.0;
    float confA = flowConf * (1.0 - smoothstep(0.03, 0.25, ea));
    float confB = flowConf * (1.0 - smoothstep(0.03, 0.25, eb));
    if (inpaintOn) {
        if (oobA)
            confA = 0.0;
        if (oobB)
            confB = 0.0;
    }

    float hole = 0.0;
    if (inpaintOn) {
        float lo = float(pc.pad0) / 1000.0;
        float hi = float(pc.pad2) / 1000.0;
        float ec = float(pc.radius) / 1000.0;
        float disagreement = length(ca.rgb - cb.rgb);
        float ambiguous = ec > 0.0
            ? smoothstep(ec * 0.5, ec, disagreement)
            : 1.0;
        hole = (1.0 - smoothstep(lo, hi, max(confA, confB))) * ambiguous;
    }

    float wa = (1.0 - t) / (ea + 0.02) * (0.05 + confA);
    float wb = t / (eb + 0.02) * (0.05 + confB);
    // Limit how far the photo-consistency term can pull the blend. Letting a
    // single side win outright doubles edges in the ghost scene.
    float ratio = clamp(wa / max(wb, 1e-6), 0.5, 2.0);

    // A second weighting uses luma only, which follows edges more closely.
    // Averaging the two blend ratios keeps colour detail without bringing the
    // doubled edges back.
    float la = abs(luma(ca.rgb) - luma(b0.rgb));
    float lb = abs(luma(cb.rgb) - luma(a0.rgb));
    float waL = (1.0 - t) / (la + 0.02);
    float wbL = t / (lb + 0.02);
    float ratioL = clamp(waL / max(wbL, 1e-6), 0.5, 2.0);

    float blend = 0.5 * (1.0 / (1.0 + ratio) + 1.0 / (1.0 + ratioL));
    if ((pc.flags & 4194304) != 0 && oobA != oobB)
        blend = oobA ? 1.0 : 0.0;
    vec4 c = mix(ca, cb, blend);

    // Static-UI mask: HUD text and its anti-aliased halo are screen-locked
    // while the background under them moves. Warping drags copies of the
    // glyphs into the surrounding background, so fall back to the unwarped
    // pair over the whole masked area. The mask is block-dilated upstream.
    float uiMask = 0.0;
    if ((pc.flags & 262144) != 0) {
        // The mask at the output position covers the glyphs and a small halo.
        // The warped samples can come from further away when the pan is fast,
        // so also test the mask at the source positions: if either warp read
        // from static UI, the ghost copy is already inside the sample and the
        // whole pixel must use the unwarped pair.
        float ui = max(sampleUiMask(uv),
            max(sampleUiMask(uva), sampleUiMask(uvb)));
        // Lab-only dump of the mask, used by tools/hud_bench.py.
        if ((pc.flags & 524288) != 0) {
            imageStore(uOut, ivec3(p, int(pc.dstLayer)), vec4(vec3(ui), 1.0));
            return;
        }
        uiMask = clamp(ui, 0.0, 1.0);
        c = mix(c, mix(a0, b0, t), uiMask);
    }
    if (inpaintOn)
        hole *= 1.0 - uiMask;

    float err = min(ea, eb);
    if ((pc.flags & 32) != 0) {
        imageStore(uOut, ivec3(p, int(pc.dstLayer)), vec4(vec3(clamp(err * 4.0, 0.0, 1.0)), 1.0));
        return;
    }
    if ((pc.flags & 1024) != 0) {
        imageStore(uOut, ivec3(p, int(pc.dstLayer)), vec4(vec3(max(confA, confB)), 1.0));
        return;
    }

    // The hard "fill holes with the current frame" fallback was tested and
    // removed: it moved whole objects to frame B and cost 1-3 dB. The soft
    // confidences above are the useful part.

    // Static detail (HUD, text, flat UI) is copied from the current frame so it
    // cannot shimmer from tiny flow errors.
    if (length(a0.rgb - b0.rgb) < 0.004) {
        c = b0;
        hole = 0.0;
    }

    c.a = inpaintOn ? clamp(hole, 0.0, 1.0) : 1.0;
    imageStore(uOut, ivec3(p, int(pc.dstLayer)), c);
}
