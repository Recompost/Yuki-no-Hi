#version 450
// PowerVR2 render-list triangles for the Vulkan backend (pvr_vk.c).
//
// Ported from IllbleedRecomp (MIT License, Copyright (c) 2026 Illbleed
// Recompiled), native/shaders/pvr.vert; see THIRD_PARTY_NOTICES.md.
// Changes: the depth value and w come precomputed from the CPU (depth = 1/w
// scaled by a power of two so it fits [0,1) exactly, w = 1/(1/w) or 1 for
// triangles with a non-positive 1/w); the view rectangle maps any float
// screen region (wider than 640 for widescreen) onto the target.
//
// Positions are in native screen units; clip.w = w makes the rasteriser's
// perspective-correct interpolation equal to the software backend's
// 1/w-weighted barycentrics, and ndc.z = depth is interpolated linearly in
// screen space like the hardware's 1/w.
layout(location = 0) in vec2 inPos;
layout(location = 1) in vec2 inDepthW;   // depth (scaled 1/w), w
layout(location = 2) in float inZ;       // raw 1/w (fog)
layout(location = 3) in vec2 inUV;
layout(location = 4) in vec4 inBase;     // ARGB8888 read as B8G8R8A8_UNORM -> rgba
layout(location = 5) in vec4 inOffset;

layout(push_constant) uniform Draw {
    vec4 view;    // x0, y0, width, height of the drawn region (native units)
    vec4 clip;    // user clip rectangle in target pixels (outside mode)
    uint flags;
} draw;

layout(location = 0) out vec2 uv;
layout(location = 1) out vec4 base;
layout(location = 2) out vec4 offsetColor;
layout(location = 3) noperspective out float z;
#ifndef NO_SEQ   // NO_SEQ: for the fragment shader without lists, which does not read it
layout(location = 4) flat out uint seq;     // triangle number (per-pixel sort tie-break)
#endif

void main() {
    float w = inDepthW.y;
    vec2 ndc = (inPos - draw.view.xy) / draw.view.zw * 2.0 - 1.0;
    gl_Position = vec4(ndc * w, inDepthW.x * w, w);
    uv = inUV;
    base = inBase;
    offsetColor = inOffset;
    z = inZ;
#ifndef NO_SEQ
    seq = uint(gl_VertexIndex) / 3u;
#endif
}
