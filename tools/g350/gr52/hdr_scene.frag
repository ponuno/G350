#version 450
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_samplerless_texture_functions : require

// GR52 BDA diagnostic for the 1:1, single-sample post passes. Push word
// pair 4:5 is the address of the shared constants. The first 32 words
// contain the already compacted 2D fetch indices, not global heap slots.
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer Shared {
    uint imageIndex[32];
};
layout(push_constant, std430) uniform Push {
    layout(offset = 16) Shared fetches;
} pc;
layout(set = 0, binding = 0) uniform texture2D images[64];
layout(location = 0) out vec4 color;

// Inverse of Float32To7e3 in native_blit.hlsl. The fixed resolve stores
// the unsigned 10-bit representation in each normalized channel.
vec3 decode7e3(vec3 stored) {
    vec3 code = floor(clamp(stored, 0.0, 1.0) * 1023.0 + 0.5);
    vec3 exponent = floor(code / 128.0);
    vec3 mantissa = code - exponent * 128.0;
    vec3 normal = (1.0 + mantissa / 128.0) * exp2(exponent - 3.0);
    return mix(mantissa / 512.0, normal, greaterThan(exponent, vec3(0.0)));
}

void main() {
    // At both draws 880 and 881 of frame 1856, s5 holds the last scene
    // resolve (pair 40). Source and target have the same physical extent.
    uint slot = pc.fetches.imageIndex[5];
    if (slot < 4u || slot >= 64u) {
        color = vec4(1.0, 0.0, 1.0, 1.0);
        return;
    }
    vec3 hdr = decode7e3(texelFetch(images[slot], ivec2(gl_FragCoord.xy), 0).rgb);
#ifdef GR52_DETAIL
    // Draw 881 binds the two halves of the base color (08/11) at s2.
    // Approximate ambient light where the HDR result is nearly uniform.
    uint base = pc.fetches.imageIndex[2];
    if (base >= 4u && base < 64u) {
        vec3 rgb = texelFetch(images[base], ivec2(gl_FragCoord.xy), 0).rgb;
        float weight = 1.0 - smoothstep(0.12, 0.65, max(hdr.r, max(hdr.g, hdr.b)));
        hdr += weight * (0.95 * rgb * rgb - 0.8 * min(hdr, vec3(0.10)));
    }
#endif
    // Diagnostic fixed exposure with highlight roll-off and display gamma.
    vec3 exposed = 1.6 * hdr;
    color = vec4(pow(exposed / (1.0 + exposed), vec3(1.0 / 2.2)), 1.0);
}
