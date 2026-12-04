#version 450

layout(push_constant) uniform Push {
    vec4 color;   // the colour (already in the swapchain's encoding)
    float time;   // seconds since the pattern started
    int mode;     // 0 = solid, 1 = noise, 2 = moving bars
    uint seed;    // changes every frame, for the noise
} pc;

layout(location = 0) out vec4 outColor;

const float kBandPx = 512.0;  // width of one pair of bars, in pixels

uint hash(uint x) {
    x ^= x >> 16; x *= 0x7feb352dU;
    x ^= x >> 15; x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

void main() {
    vec3 c = pc.color.rgb;

    if (pc.mode == 1) {
        // Every subpixel is switched fully on or off at random, new each frame.
        // The average brightness of the field stays constant.
        uvec2 p = uvec2(gl_FragCoord.xy);
        uint h = hash(p.x + hash(p.y + pc.seed));
        c *= vec3(float(h & 1U), float((h >> 1) & 1U), float((h >> 2) & 1U));
    } else if (pc.mode == 2) {
        // Diagonal bars of the colour on black that drift slowly, so every
        // pixel alternates between the two about once every few seconds.
        float t = fract((gl_FragCoord.x + gl_FragCoord.y * 0.5) / kBandPx - pc.time * 0.25);
        c *= step(0.5, t);
    }

    outColor = vec4(c, 1.0);
}
