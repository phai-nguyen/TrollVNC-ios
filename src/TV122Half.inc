R"MSL(#include <metal_stdlib>
using namespace metal;

// Destination threads read their 2x2 footprint directly from the upright
// IOSurface. Preserve BGRA channels and the existing rounded box average.
kernel void tv122Half(texture2d<float, access::read> src [[texture(0)]],
                      texture2d<float, access::write> dst [[texture(1)]],
                      constant uint &transform [[buffer(0)]],
                      uint2 pos [[thread_position_in_grid]]) {
    uint2 d = uint2(dst.get_width(), dst.get_height());
    if (any(pos >= d)) return;
    uint2 s = uint2(src.get_width(), src.get_height());
    uint q = transform & 3u;
    // Whole-frame, uniform branch. Clamp *after* rotation in display
    // coordinates, exactly like the CPU copyPadOrCropToTight path.
    if (transform & 4u) {
        uint2 extent = s;
        if (q & 1u) extent = s.yx;
        uint2 xy = min(pos,extent-1u);
        uint2 uv = xy;
        if (q == 1u) uv = uint2(xy.y,s.y-1u-xy.x);
        if (q == 2u) uv = s-1u-xy;
        if (q == 3u) uv = uint2(s.x-1u-xy.y,xy.x);
        dst.write(src.read(uv),pos);
        return;
    }
    uint2 p = pos;
    if (q == 1u) p = uint2(pos.y, d.x-1u-pos.x);
    if (q == 2u) p = d-1u-pos;
    if (q == 3u) p = uint2(d.y-1u-pos.y, pos.x);
    if (q & 1u) d = d.yx;
    uint2 a = (p*(s-2u)+(d-1u)/2u)/(d-1u);
    float4 sum = src.read(a) + src.read(a+uint2(1,0)) +
                 src.read(a+uint2(0,1)) + src.read(a+uint2(1,1));
    dst.write(floor(sum*63.75f+0.5001f) * (1.0f/255.0f), pos);
}
)MSL"
