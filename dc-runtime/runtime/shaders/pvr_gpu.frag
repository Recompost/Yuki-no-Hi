#version 450
#if defined(OIT) && defined(PDC)
#extension GL_ARB_post_depth_coverage : require
#endif
// PowerVR2 pixel shading for the Vulkan backend (pvr_vk.c): the same
// operations, in the same order, as raster_tri() in pvr_soft.c (the oracle).
//
// Ported from IllbleedRecomp (MIT License, Copyright (c) 2026 Illbleed
// Recompiled), native/shaders/pvr.frag; see THIRD_PARTY_NOTICES.md.
// Changes: bump-map shading, the user clip (outside mode), the level-of-detail
// bias of the software sampler as a uniform, fog-table index from frexp
// (exact at powers of two), depth from the rasteriser instead of
// gl_FragDepth (early depth test stays on).
//
// Compiled twice: as is, and with -DOIT for autosorted translucent draws
// (frame.autosort): the fragment is not blended but appended to its pixel's
// list (set 2), and pvr_oit_resolve.comp blends each pixel's list in depth
// order.  The OIT variant and the resolve are ported from BlueStingerRecomp
// (MIT License, Copyright (c) 2026 Blue Stinger Recompiled contributors),
// native/render/vulkan/shaders/pvr.frag (AUTOSORT) and resolve.comp; see
// THIRD_PARTY_NOTICES.md.  Changes: the forced >= depth test is the
// hardware's early test against the opaque depth (pvr_vk.c sets
// GREATER_OR_EQUAL, no depth write) rather than a subpass input; the
// sequence number is the triangle's index in the vertex buffer.
//
// -DOIT -DMSAA (anti-aliasing, pvr_vk.c): the fragment also records which
// samples of its pixel it covers, in bits 8.. of `blend`; the resolve
// (pvr_oit_resolve.comp -DMSAA) blends each sample's own fragments.  With
// -DPDC (VK_EXT_post_depth_coverage) that is the coverage after the early
// depth test, one fragment per pixel; without it the shader runs per sample
// (gl_SampleID) and each fragment covers its one sample.
#ifdef OIT
#ifdef PDC
layout(post_depth_coverage) in;
#endif
layout(early_fragment_tests) in;
struct Frag {
    vec4 c;
    float z;
    uint seq, blend, next;
};
layout(std430, set = 2, binding = 0) buffer Frags { Frag frags[]; };
// the same buffer with 16-byte fragments (header word packed, frames with
// PVR_HW_BLEND): colour as 8 bits a channel (that blend starts by rounding to
// them, so nothing is lost), z bits, seq << 15 | samples << 7 | blend, next
layout(std430, set = 2, binding = 0) buffer FragsP { uvec4 fragsP[]; };
layout(std430, set = 2, binding = 1) buffer Heads { uint count, capacity, overflow, width, maxList, packed, pad1, pad2; uint head[]; };
#endif
layout(set = 0, binding = 0) uniform sampler2D tex;
layout(set = 1, binding = 0) uniform Frame {
    vec4 fogColorTable;
    vec4 fogColorVertex;
    float fogDensity;
    float alphaRef;     // 0..255
    float lodBias;      // -1.5 + log2(scale): the software sampler's bias
    float scale;        // internal resolution factor (sharpTexture)
    uvec4 fogTable[32]; // 128 entries, two bytes each
    uint hw;            // frame.hw: the console's pixel rules (pvr.h PVR_HW_*)
} frame;
layout(push_constant) uniform Draw {
    vec4 view;
    vec4 clip;          // x0, y0, x1, y1 in target pixels (exclusive)
    uint flags;
    uint blend;         // OIT: src factor << 3 | dst factor, bit 6 the console's blend (PVR_HW_BLEND)
} draw;

layout(location = 0) in vec2 uv;
layout(location = 1) in vec4 base;
layout(location = 2) in vec4 offsetColor;
layout(location = 3) noperspective in float z;
layout(location = 4) flat in uint seq;
#ifndef OIT
layout(location = 0) out vec4 color;
#endif

// flags: 0 textured, 1 offset, 2 use alpha, 3 ignore texture alpha,
// 4-5 shading, 6-7 fog, 8-10 list, 11 bump map, 12 clip outside,
// 13 sharp 2D (hud_filter = sharp), 14 its prescale uncapped (D2: k = ppt),
// 15 the console's point-sample texel (PVR_HW_POINT, nearest draws),
// 16 the console's bilinear weights (PVR_HW_BILINEAR, plain linear draws),
// 17-20 its address modes, 21 / 22 u / v inside [0, 1] above 1x (edgeClamp)
bool flag(uint bit) { return (draw.flags & (1u << bit)) != 0u; }

// flags 21 / 22 (pvr_vk.c edge_flags, internal resolution above 1x only): the
// draw's u / v all lie in [0, 1], so no wrap is meant (not set for a draw
// spanning the whole 0..1 under a repeating mode: a tile of a seamless
// surface, whose joints blend with the wrapped side).  The sample is kept at
// least half a texel inside the texture's edge (e: and the console's 1/128 bias),
// so bilinear filtering never blends in the far side.  At 1x a pixel centre
// stays far enough inside where the game's art relies on it; the sub-rows of
// a higher resolution reached the edge and blended in the wrapped row (D2's
// ending: a dark line across the sky where each cloud quad's v reaches 0).
// Applied to the final coordinate (after the sharp prescale), with the
// derivatives of the unclamped one.  The same functions are in pvr_mv.frag.
vec2 edgeClamp(sampler2D s, vec2 p, uint flags, float e) {
    if ((flags & (3u << 21)) == 0u) return p;
    vec2 size = vec2(textureSize(s, 0));
    vec2 lo = (0.5 + e) / size, hi = 1.0 - 0.5 / size;
    if ((flags & (1u << 21)) != 0u) p.x = clamp(p.x, lo.x, hi.x);
    if ((flags & (1u << 22)) != 0u) p.y = clamp(p.y, lo.y, hi.y);
    return p;
}

// plain filtering: texture() as before, or with flags 21 / 22 the clamped
// coordinate at the unclamped one's level of detail
vec4 plainTexture(sampler2D s, vec2 p, uint flags) {
    vec2 gx = dFdx(p), gy = dFdy(p);
    if ((flags & (3u << 21)) == 0u) return texture(s, p, frame.lodBias);
    float b = exp2(frame.lodBias);
    return textureGrad(s, edgeClamp(s, p, flags, 0.0), gx * b, gy * b);
}

// hud_filter = sharp (flag 13, pvr_vk.c: screen-space 2D drawn with
// bilinear filtering).  A texture drawn about 1:1 on the native 640x480 is
// sampled as that native picture prescaled by k (nearest) and then filtered
// bilinearly ("sharp bilinear"): inside each texel the sample is held at the
// texel's centre and only the ppt / k target pixels at a texel border blend
// with the neighbour (ppt = target pixels per texel, k = min(ppt, 4)).  Up
// to scale 4 a tile's edge pixel samples its own texel's centre, so nothing
// bleeds in from the next tile or the wrapped side; at 5x / 6x the outermost
// pixel takes 10% / 17% of the neighbour (bilinear: 40%, 30%, 20%, 10% over
// 4-5 pixels).  k = ppt (one-pixel borders) looked pixelated at 6x, k = 3
// left 25% at 6x.  Drawn at another size (movies, zoomed sprites) or not
// magnified: plain bilinear.  The same function is in pvr_mv.frag.
vec4 sharpTexture(sampler2D s, vec2 p, bool uncapped, uint flags) {
    vec2 size = vec2(textureSize(s, 0));
    vec2 texel = p * size;
    vec2 gx = dFdx(p), gy = dFdy(p);
    vec2 tpp = abs(gx * size) + abs(gy * size);   // texels per target pixel
    vec2 ppt = 1.0 / max(tpp, vec2(1e-6));
    vec2 native = ppt / frame.scale;              // target pixels per texel at 640x480
    vec2 q = p;
    if (all(greaterThan(ppt, vec2(1.5))) && all(greaterThan(native, vec2(0.75))) && all(lessThan(native, vec2(1.34)))) {
        // prescale: a texel border blends over ppt / k target pixels.  Uncapped
        // (flag 14, D2): one pixel at any scale, so a 5x picture the presenter
        // reduces to 4K (2400 -> 2160 lines) keeps no 10% neighbour in each edge.
        vec2 k = uncapped ? ppt : min(ppt, vec2(4.0));
        vec2 range = 0.5 - 0.5 / k;
        vec2 c = fract(texel) - 0.5;
        q = (floor(texel) + 0.5 + (c - clamp(c, -range, range)) * k) / size;
    }
    float b = exp2(frame.lodBias);
    return textureGrad(s, edgeClamp(s, q, flags, 0.0), gx * b, gy * b);
}

float fogAlpha(float depth) {
    float v = frame.fogDensity * depth;
    if (!(v >= 1.0)) v = 1.0;
    if (v > 255.9999) v = 255.9999;
    int e;
    float m = frexp(v, e);          // v = m * 2^e, m in [0.5, 1)
    float mm = m * 32.0 - 16.0;     // = v * 16 / 2^floor(log2 v) - 16
    int index = clamp(int(floor(mm)) + (e - 1) * 16, 0, 127);
    float f = mm - floor(mm);
    uint entry = frame.fogTable[index >> 2][index & 3];
    return (float((entry >> 8) & 255u) * (1.0 - f) + float(entry & 255u) * f) / 255.0;
}

// ---- the console's pixel rules (frame.hw, pvr.h PVR_HW_*; pvr_soft.c is the
// reference).  The same functions are in pvr_mv.frag (keep the two in step).
const uint HW_FOG = 1u, HW_SHADE = 2u;
uint q8(float v) { return uint(clamp(v, 0.0, 1.0) * 255.0 + 0.5); }
uvec3 q8v(vec3 v) { return uvec3(clamp(v, 0.0, 1.0) * 255.0 + 0.5); }
// PVR_HW_FOG: the table entry's high byte to its low byte in 64 truncated steps
uint fogF8(float depth) {
    float v = frame.fogDensity * depth;
    if (!(v >= 1.0)) v = 1.0;
    if (v > 255.9999) v = 255.9999;
    int e;
    float m = frexp(v, e);
    float mm = m * 32.0 - 16.0;
    int index = clamp(int(floor(mm)) + (e - 1) * 16, 0, 127);
    uint k = uint(clamp(int((mm - floor(mm)) * 64.0), 0, 63));
    uint entry = frame.fogTable[index >> 2][index & 3];
    return (((entry >> 8) & 255u) * (64u - k) + (entry & 255u) * k) >> 6;
}
// c towards the fog colour by f / 256 on 8-bit channels, truncated
vec3 fog8(vec3 c, vec3 F, uint f) { return vec3((q8v(c) * (256u - f) + q8v(F) * f) >> 8) / 255.0; }
// PVR_HW_SHADE: texture and colour on 8-bit values, products >> 8, an alpha
// weight of 255 counting 256, the offset saturating
vec4 shade8(uint shading, bool offset, vec4 t, vec4 b, vec4 off) {
    uvec4 T = uvec4(q8v(t.rgb), q8(t.a)), C = uvec4(q8v(b.rgb), q8(b.a));
    uvec4 o;
    if (shading == 0u) o = T;
    else if (shading == 1u) o = uvec4((T.rgb * C.rgb) >> 8, T.a);
    else if (shading == 2u) {
        uint A = T.a + uint(T.a == 255u);
        o = uvec4(((T.rgb * A) >> 8) + ((C.rgb * (256u - A)) >> 8), C.a);
    } else o = uvec4((T.rgb * C.rgb) >> 8, min(((T.a + uint(T.a == 255u)) * (C.a + uint(C.a == 255u))) >> 8, 255u));
    if (offset) o.rgb = min(o.rgb + q8v(off.rgb), uvec3(255u));
    return vec4(o) / 255.0;
}
// PVR_HW_POINT (flag 15): the texel of floor(u * size - 1/1024), not below 0
// for u >= 0, sampled at its centre (nearest; mipmapped draws keep their
// level from the true gradients).  PVR_HW_BILINEAR (flag 16, textures
// without mipmaps): the texel coordinate 1/128 nearer 0, less 0.5, the
// weights floor(frac * 32), and the four texels filtered here as the console
// does (pvr_soft.c sample_level): u pass then v pass on 8-bit values, each
// truncating (the sampler would round once: 1-2 levels off).  The address
// modes come in flags 17-20 (clamp u / v, flip u / v; clamp wins).
int hwWrap(int c, int n, bool clampTo, bool flip) {
    if (clampTo) return clamp(c, 0, n - 1);
    int period = flip ? 2 * n : n;
    int m = c - period * int(floor(float(c) / float(period)));
    return flip && m >= n ? 2 * n - 1 - m : m;
}
uvec4 hwTexel(sampler2D s, int x, int y) { return uvec4(texelFetch(s, ivec2(x, y), 0) * 255.0 + 0.5); }
vec4 hwBilinear(sampler2D s, vec2 p, uint flags) {
    ivec2 n = textureSize(s, 0);
    vec2 f = p * vec2(n);
    const float e = 1.0 / 128.0;
    vec2 su = vec2(f.x >= 0.0 ? f.x - e : f.x + e, f.y >= 0.0 ? f.y - e : f.y + e) - 0.5;
    vec2 fi = floor(su);
    uvec2 w = uvec2(min(floor((su - fi) * 32.0), vec2(31.0)));
    ivec2 i = ivec2(fi);
    bool cu = (flags & (1u << 17)) != 0u, cv = (flags & (1u << 18)) != 0u;
    bool fu = (flags & (1u << 19)) != 0u, fv = (flags & (1u << 20)) != 0u;
    int x0 = hwWrap(i.x, n.x, cu, fu), x1 = hwWrap(i.x + 1, n.x, cu, fu);
    int y0 = hwWrap(i.y, n.y, cv, fv), y1 = hwWrap(i.y + 1, n.y, cv, fv);
    uvec4 top = (hwTexel(s, x0, y0) * (32u - w.x) + hwTexel(s, x1, y0) * w.x) >> 5;
    uvec4 bot = (hwTexel(s, x0, y1) * (32u - w.x) + hwTexel(s, x1, y1) * w.x) >> 5;
    return vec4((top * (32u - w.y) + bot * w.y) >> 5) / 255.0;
}
vec4 hwTexture(sampler2D s, vec2 p, uint flags) {
    vec2 gx = dFdx(p), gy = dFdy(p);
    float lb = exp2(frame.lodBias);
    if ((flags & (1u << 15)) != 0u) {
        vec2 size = vec2(textureSize(s, 0)), f = p * size;
        const float e = 1.0 / 1024.0;
        vec2 g = vec2(f.x >= 0.0 && f.x < e ? f.x : f.x - e, f.y >= 0.0 && f.y < e ? f.y : f.y - e);
        return textureGrad(s, (floor(g) + 0.5) / size, gx * lb, gy * lb);
    }
    if ((flags & (1u << 16)) != 0u && textureQueryLevels(s) == 1) return hwBilinear(s, edgeClamp(s, p, flags, 1.0 / 128.0), flags);
    return plainTexture(s, p, flags);
}

#ifdef OIT
// A fragment that leaves every colour under it as it is (a puff's transparent
// texels, black under an additive blend) does not go into the lists: nothing
// the resolve computes depends on it.  Exact with both of the resolve's
// arithmetics (pvr_oit_resolve.comp mix_one): below half an 8-bit step its
// source term is 0 and the colour under it keeps a weight of 1.
bool noEffect(vec4 s, uint b) {
    const float e = 0.49 / 255.0;
    uint fs = (b >> 3) & 7u, fd = b & 7u;
    vec4 add = fs == 0u ? vec4(0.0) : fs == 4u ? s * s.a : fs == 5u ? s * (1.0 - s.a) : s;   // at most this is added
    vec4 lose;                                                                               // 1 - the weight of the colour under it
    if (fd == 1u) lose = vec4(0.0);
    else if (fd == 2u) lose = 1.0 - s;
    else if (fd == 3u) lose = s;
    else if (fd == 4u) lose = vec4(1.0 - s.a);
    else if (fd == 5u) lose = vec4(s.a);
    else return false;
    return all(lessThan(add, vec4(e))) && all(lessThan(lose, vec4(e)));
}

#endif
void main() {
    uint shading = (draw.flags >> 4) & 3u, fog = (draw.flags >> 6) & 3u, list = (draw.flags >> 8) & 7u;
    // sample first: implicit derivatives need uniform control flow
    vec4 t = flag(0) ? (flag(13) ? sharpTexture(tex, uv, flag(14), draw.flags)
                        : (draw.flags & (3u << 15)) != 0u ? hwTexture(tex, uv, draw.flags) : plainTexture(tex, uv, draw.flags))
                     : vec4(1.0);
    if (flag(12)) {
        vec2 p = floor(gl_FragCoord.xy);
        if (p.x >= draw.clip.x && p.x < draw.clip.z && p.y >= draw.clip.y && p.y < draw.clip.w) discard;
    }
    vec4 b = base;
    vec4 off = offsetColor;
    if (!flag(2)) b.a = 1.0;
    bool hwFog = (frame.hw & HW_FOG) != 0u;
    if (fog == 3u) b = vec4(frame.fogColorTable.rgb, hwFog ? float((255u * fogF8(z)) >> 8) / 255.0 : fogAlpha(z));
    vec4 o = b;
    if (flag(0)) {
        if (flag(11)) {
            // S = elevation (0..pi/2), R = rotation (0..2pi); the offset colour
            // carries K1 (A), K2 (R), K3 (G), Q (B)
            float S = t.r * 1.5707963, R = t.g * 6.2831853, Q = off.b * 6.2831853;
            float I = off.a + off.r * sin(S) + off.g * cos(S) * cos(R - Q);
            t = vec4(1.0, 1.0, 1.0, clamp(I, 0.0, 1.0));
        } else if (flag(3)) t.a = 1.0;
        if ((frame.hw & HW_SHADE) != 0u && !flag(11)) o = shade8(shading, flag(1), t, b, off);
        else {
            if (shading == 0u) o = t;
            else if (shading == 1u) o = vec4(t.rgb * b.rgb, t.a);
            else if (shading == 2u) o = vec4(t.rgb * t.a + b.rgb * (1.0 - t.a), b.a);
            else o = t * b;
            if (flag(1) && !flag(11)) o.rgb += off.rgb;
        }
    }
    o.rgb = min(o.rgb, vec3(1.0));
    if (hwFog) {
        if (fog == 0u) o.rgb = fog8(o.rgb, frame.fogColorTable.rgb, fogF8(z));
        else if (fog == 1u && flag(1)) o.rgb = fog8(o.rgb, frame.fogColorVertex.rgb, q8(off.a));
    } else if (fog == 0u) o.rgb = mix(o.rgb, frame.fogColorTable.rgb, fogAlpha(z));
    else if (fog == 1u && flag(1)) o.rgb = mix(o.rgb, frame.fogColorVertex.rgb, off.a);
    if (list == 4u && o.a * 255.0 < frame.alphaRef) discard;
#ifdef OIT
    if (noEffect(o, draw.blend)) return;
    uint i = atomicAdd(count, 1u);
    if (i >= capacity) {
        atomicAdd(overflow, 1u);
        return;
    }
#if defined(MSAA) && defined(PDC)
    uint samples = uint(gl_SampleMaskIn[0]);
#elif defined(MSAA)
    uint samples = 1u << gl_SampleID;
#else
    uint samples = 0u;
#endif
    uvec2 p = uvec2(gl_FragCoord.xy);
    uint next = atomicExchange(head[p.y * width + p.x], i);
    if (packed != 0u) {
        uvec4 c = uvec4(clamp(o, 0.0, 1.0) * 255.0 + 0.5);
        fragsP[i] = uvec4(c.r | c.g << 8 | c.b << 16 | c.a << 24, floatBitsToUint(z), seq << 15 | samples << 7 | draw.blend, next);
        return;
    }
    frags[i].c = o;
    frags[i].z = z;
    frags[i].seq = seq;
    frags[i].blend = draw.blend | samples << 8;
    frags[i].next = next;
#else
    color = o;
#endif
}
