#version 450
// A picture from another process (runtime/vk_background.c, XCX_BRIDGE_BACKGROUND=share; the block is
// runtime/xcx_bridge_bg.h), drawn where the game's scene goes, under its interface. The picture's pixels are a storage
// buffer of RGBA bytes, top row first; it is stretched over the viewport, nearest pixel.
layout(push_constant) uniform P {
    vec2 origin;    // the viewport's top-left corner in the target, pixels
    vec2 size;      // its size
    uvec2 src;      // the picture's size
    uint srgb;      // 1: the target stores sRGB (the hardware encodes what is written): decode the bytes first
} p;
layout(set = 0, binding = 0, std430) readonly buffer Pixels { uint px[]; };
layout(location = 0) out vec4 color;

vec3 to_linear(vec3 c) { return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c)); }

void main() {
    vec2 q = gl_FragCoord.xy - p.origin;   // pixel centre, from the viewport's top-left corner
    uvec2 s = min(uvec2(q * vec2(p.src) / p.size), p.src - 1u);
    vec4 c = unpackUnorm4x8(px[s.y * p.src.x + s.x]);   // bytes R, G, B, A: the first in the low bits
    color = vec4(p.srgb != 0u ? to_linear(c.rgb) : c.rgb, 1);
}
