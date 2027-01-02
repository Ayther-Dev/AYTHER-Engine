#version 450
// ---------------------------------------------------------------------------
// sprite_zones.frag — sprite_mask.frag + colour zones (spec 018, DT-2/DT-3).
//
// A zone file splits the asset in four: red, green and blue are zones 0-2 and
// what stays black is zone 3. Each zone has its own change of hue, saturation
// and brightness, which travels in push constants: several colours of an enemy
// share ONE image. Soft edges blend the zones they mix.
//
// The colour of the asset is adjusted first, as if it had been drawn that way,
// and then tinted like in sprite_mask.frag, so fades and flashes follow it.
//
// The push constants use the 64 bytes after the ones of sprite.vert: 128 in
// all, the minimum every Vulkan device guarantees.
//
// Only the quads with an adjustment use it; the rest keep sprite.frag and
// sprite_mask.frag untouched.
// ---------------------------------------------------------------------------

layout(location = 0) in  vec2  frag_uv;
layout(location = 1) in  vec3  frag_tint;
layout(location = 2) in  float frag_alpha;
layout(location = 0) out vec4  out_color;

layout(set = 0, binding = 0) uniform sampler2D sprite_tex;
layout(set = 0, binding = 1) uniform sampler2D mask_tex;   // R8 tint mask
layout(set = 0, binding = 2) uniform sampler2D zones_tex;

layout(push_constant) uniform PC {
    // xyz = hue (turns), saturation and brightness (factors) of each zone.
    // zone[0].w = 1 with a tint mask; zone[1].w = 1 with a zone file.
    layout(offset = 64) vec4 zone[4];
} pc;

vec3 rgb_to_hsv(vec3 c) {
    float hi = max(c.r, max(c.g, c.b));
    float d  = hi - min(c.r, min(c.g, c.b));
    float h  = 0.0;
    if (d > 0.0) {
        if (hi == c.r)      h = (c.g - c.b) / d;
        else if (hi == c.g) h = (c.b - c.r) / d + 2.0;
        else                h = (c.r - c.g) / d + 4.0;
    }
    return vec3(h / 6.0, hi > 0.0 ? d / hi : 0.0, hi);
}

vec3 hsv_to_rgb(vec3 c) {
    vec3 k = abs(fract(c.x + vec3(0.0, 2.0, 1.0) / 3.0) * 6.0 - 3.0) - 1.0;
    return c.z * mix(vec3(1.0), clamp(k, 0.0, 1.0), c.y);
}

vec3 adjusted(vec3 rgb, vec3 hsv, vec3 a) {
    if (a == vec3(0.0, 1.0, 1.0)) return rgb; // this zone keeps its colour
    return hsv_to_rgb(vec3(hsv.x + a.x, min(hsv.y * a.y, 1.0),
                           min(hsv.z * a.z, 1.0)));
}

void main() {
    vec4 c = texture(sprite_tex, frag_uv);
    if (c.a * frag_alpha <= 0.0) discard; // spec 002 R3: no depth for empty texels

    vec3  w   = pc.zone[1].w > 0.5 ? texture(zones_tex, frag_uv).rgb : vec3(0.0);
    float sum = w.r + w.g + w.b;
    if (sum > 1.0) w /= sum;
    float rest = max(1.0 - sum, 0.0);
    vec3  hsv  = rgb_to_hsv(c.rgb);
    vec3  rgb  = w.r  * adjusted(c.rgb, hsv, pc.zone[0].xyz)
               + w.g  * adjusted(c.rgb, hsv, pc.zone[1].xyz)
               + w.b  * adjusted(c.rgb, hsv, pc.zone[2].xyz)
               + rest * adjusted(c.rgb, hsv, pc.zone[3].xyz);

    float m = pc.zone[0].w > 0.5 ? texture(mask_tex, frag_uv).r : 1.0;
    float l = dot(frag_tint, vec3(0.299, 0.587, 0.114));
    out_color = vec4(rgb * mix(vec3(l), frag_tint, m), c.a * frag_alpha);
}
