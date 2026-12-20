// The Direct3D 11 presenter (runtime/src/pvr_d3d11.c): one full-viewport
// triangle, three ways of filling it (c.mode):
//   0  the picture, sampled with the bound sampler (linear: enlarging, as the
//      Vulkan presenter's linear blit), alpha forced to 1
//   1  the overlay layer (premultiplied alpha, blended ONE / INV_SRC_ALPHA)
//   2  the picture reduced with the area filter (shrinking: each output pixel
//      the average of the source texels its footprint covers, weighted by the
//      covered fraction; runtime/shaders/pvr_present_down.comp's arithmetic)
// Compiled for vs_4_0 / ps_4_0 (feature level 10_0 and up) by
// tools/gen_dxbc.py into runtime/src/pvr_d3d11_shaders.h.
cbuffer C : register(b0) {
    float4 src;   // texture width, height, 0, 0
    float4 dst;   // viewport width, height, mode, 0
};
Texture2D tex : register(t0);
SamplerState smp : register(s0);

struct V {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

V vs_main(uint id : SV_VertexID) {
    V o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.uv = uv;
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

float4 ps_main(V i) : SV_Target {
    if (dst.z < 0.5) return float4(tex.Sample(smp, i.uv).rgb, 1.0);
    if (dst.z < 1.5) return tex.Sample(smp, i.uv);
    float2 sc = src.xy / dst.xy;
    float2 o = floor(i.uv * dst.xy);      // the output pixel within the viewport
    float2 a = o * sc, b = a + sc;
    int2 i0 = int2(floor(a)), i1 = min(int2(ceil(b)) - 1, int2(src.xy) - 1);
    float4 acc = 0.0;
    float wsum = 0.0;
    [loop] for (int y = i0.y; y <= i1.y; y++) {
        float wy = min(b.y, float(y + 1)) - max(a.y, float(y));
        if (wy <= 0.0) continue;
        [loop] for (int x = i0.x; x <= i1.x; x++) {
            float wx = min(b.x, float(x + 1)) - max(a.x, float(x));
            if (wx <= 0.0) continue;
            acc += tex.Load(int3(x, y, 0)) * (wx * wy);
            wsum += wx * wy;
        }
    }
    float4 r = wsum > 0.0 ? acc / wsum : float4(0.0, 0.0, 0.0, 0.0);
    return float4(r.rgb, 1.0);
}
