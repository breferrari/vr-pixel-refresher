#version 450

layout(push_constant) uniform Push {
    vec4 color;    // main colour (already in the swapchain's encoding)
    vec4 color2;   // second colour, used by the bars
    float time;    // seconds since the pattern started
    int mode;      // 0 = solid, 1 = noise, 2 = moving bars
    int frame;     // frame counter, seeds the noise
    float bandPx;  // width of one bar pair, in pixels
} pc;

layout(location = 0) out vec4 outColor;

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
        uint h = hash(p.x + hash(p.y + hash(uint(pc.frame))));
        vec3 bits = vec3(float(h & 1U), float((h >> 1) & 1U), float((h >> 2) & 1U));
        c = bits * pc.color.rgb;
    } else if (pc.mode == 2) {
        // Diagonal bars that drift slowly, so every pixel alternates between
        // the two colours about once every few seconds.
        float t = fract((gl_FragCoord.x + gl_FragCoord.y * 0.5) / pc.bandPx - pc.time * 0.25);
        c = mix(pc.color2.rgb, pc.color.rgb, step(0.5, t));
    }

    outColor = vec4(c, 1.0);
}
