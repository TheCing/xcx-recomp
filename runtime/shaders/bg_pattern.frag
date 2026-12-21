#version 450
// The bridge's test pattern (runtime/vk_background.c), drawn where the game's scene goes, under its interface; every
// channel 0 or 1, so it reaches the window image exactly whatever its encoding. tools/xcx_background_check.py computes
// the same picture.
//
// Squares of a ninth of the height, from the viewport's top-left corner, in six colours: square (i, j) has colour
// (i + 2 j) mod 6 of red, green, blue, yellow, magenta, cyan. One column is white: column (frame mod columns), so a
// held or late picture shows. Along the bottom, half a square high, 32 cells of a thirty-second of the width each:
// the frame's number, bit 31 first, white for 1 and black for 0.
layout(push_constant) uniform P {
    vec2 origin;    // the viewport's top-left corner in the target, pixels
    vec2 size;      // its size
    uint frame;     // presents so far
} p;
layout(location = 0) out vec4 color;

const vec3 COLORS[6] = vec3[6](vec3(1, 0, 0), vec3(0, 1, 0), vec3(0, 0, 1), vec3(1, 1, 0), vec3(1, 0, 1), vec3(0, 1, 1));

void main() {
    vec2 q = gl_FragCoord.xy - p.origin;   // pixel centre, from the viewport's top-left corner
    float cell = floor(p.size.y / 9.0);
    if (q.y >= p.size.y - floor(cell / 2.0)) {
        uint bit = 31u - min(uint(q.x * 32.0 / p.size.x), 31u);
        color = vec4(vec3(float((p.frame >> bit) & 1u)), 1);
        return;
    }
    uint i = uint(q.x / cell), j = uint(q.y / cell);
    uint columns = uint(ceil(p.size.x / cell));
    color = vec4(i == p.frame % columns ? vec3(1) : COLORS[(i + 2u * j) % 6u], 1);
}
