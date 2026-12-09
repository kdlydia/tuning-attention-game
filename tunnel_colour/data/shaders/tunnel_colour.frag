#version 460
#extension GL_EXT_buffer_reference : require

layout(location = 0) in vec2 fragTexCoord;
layout(location = 0) out vec4 outColor;

/// The twelve Chimera layers.
layout(set = 0, binding = 1) uniform sampler2DArray textureArray;

/// Chimera levels, one per layer, in the array's own buffer.
layout(buffer_reference, std430) readonly buffer LayerWeights {
    float value[];
};

/// Where attention has rested: map_w * map_h floats (0 to 1, row by row), then
/// the same cells again as ink, four floats each: colour, then how much was laid down.
layout(buffer_reference, std430) readonly buffer AttentionMap {
    float value[];
};

/// Recent stroke samples: x, y, pressure, time in seconds.
layout(buffer_reference, std430) readonly buffer Trail {
    vec4 point[];
};

/// pen:    x, y, pressure, hover (1 near the surface, 0 out of range)
/// tilt:   tilt x, tilt y (-1 to 1), then tilt as play: the change from the held lean, -1 to 1
/// motion: velocity x, velocity y, speed, curvature
/// clock:  scene seconds (they stand still with the pen in pen time), contact,
///         walk seconds as seen (they run back while retracing), held level
/// symbol: lattice cell x, cell y (4 by 3), scribble, motion (negative while retracing)
/// extra:  how far back retracing has gone (0 to 1), in range, jerk (0 to 1), recording progress (-1 when not recording)
/// map:    attention grid, map_w by map_h
/// colour: attention (0 to 1, slow), held lean x, held lean y (slow), agitation (0 to 1)
/// blend:  weights of the picture modes, each grown from a tendency: time brush, tilt smear, slit, mosaic
/// twist:  spiral presence (0 to 1), spiral spin (radians), bend (-1 to 1, the way the pen circles),
///         how far the other walk has come forward (0 to 1)
/// mode:   bit 8 weights valid, bit 9 trail valid, bit 10 draw the pen, bit 11 map valid, bit 12 draw the meters
layout(push_constant) uniform PC {
    LayerWeights weights;
    Trail trail;
    uint layer_count;
    uint trail_count;
    uint trail_head;
    uint mode;
    vec4 pen;
    vec4 tilt;
    vec4 motion;
    vec4 clock;
    vec4 symbol;
    vec4 extra;
    AttentionMap map;
    uint map_w;
    uint map_h;
    vec4 colour;
    vec4 blend;
    vec4 twist;
} pc;

const uint TRAIL = 128u;

const uint A_NOW = 0u;
const uint A_PRESS = 1u;
const uint A_WANDER = 2u;
const uint A_TILT = 3u;
const uint A_REWIND = 4u;
const uint A_DEEP = 5u;
const uint B_NOW = 6u;
const uint B_HOVER = 7u;
const uint B_TILT = 8u;
const uint B_STUTTER = 9u;
const uint A_HELD = 10u;
const uint B_HELD = 11u;

const vec2 ASPECT = vec2(16.0 / 9.0, 1.0);

bool weights_ready() { return (pc.mode & 0x100u) != 0u; }
bool trail_ready() { return (pc.mode & 0x200u) != 0u; }

float weight(uint layer)
{
    if (weights_ready())
        return max(pc.weights.value[layer], 0.0);
    return layer >= A_HELD ? 0.0 : 1.0;
}

vec2 mirror(vec2 uv) { return 1.0 - abs(1.0 - mod(uv, 2.0)); }

vec4 tap(uint layer, vec2 uv) { return texture(textureArray, vec3(mirror(uv), float(layer))); }

vec4 through(uint a, uint b, uint c, uint d, float depth, vec2 uv)
{
    float t = clamp(depth, 0.0, 1.0) * 3.0;
    float f = smoothstep(0.0, 1.0, fract(t));
    if (t < 1.0) return mix(tap(a, uv), tap(b, uv), f);
    if (t < 2.0) return mix(tap(b, uv), tap(c, uv), f);
    if (t < 3.0) return mix(tap(c, uv), tap(d, uv), f);
    return tap(d, uv);
}

vec4 walk_a(float depth, vec2 uv) { return through(A_NOW, A_PRESS, A_WANDER, A_DEEP, depth, uv); }
vec4 walk_b(float depth, vec2 uv) { return through(B_NOW, B_HOVER, B_STUTTER, B_TILT, depth, uv); }

/// The main walk from now to five seconds back: walk A, giving way to walk B as it comes forward.
vec4 past_a(float depth, vec2 uv)
{
    float swap = clamp(pc.twist.w, 0.0, 1.0);
    vec4 a = walk_a(depth, uv);
    return swap > 0.01 ? mix(a, walk_b(depth, uv), swap) : a;
}

/// The second walk, from now into its stuttering and tilted times: walk B, or walk A once swapped.
vec4 past_b(float depth, vec2 uv)
{
    float swap = clamp(pc.twist.w, 0.0, 1.0);
    vec4 b = walk_b(depth, uv);
    return swap > 0.01 ? mix(b, walk_a(depth, uv), swap) : b;
}

vec4 trail_point(uint k) { return pc.trail.point[(pc.trail_head + TRAIL - 1u - k) % TRAIL]; }

float distance_to(vec2 uv, vec2 p)
{
    vec2 d = (uv - p) * ASPECT;
    return length(d);
}

/// How far into the past the stroke has pushed this pixel.
float brush(vec2 uv)
{
    float depth = 0.0;
    if (trail_ready()) {
        uint n = min(pc.trail_count, TRAIL);
        for (uint k = 0u; k < n; ++k) {
            vec4 p = trail_point(k);
            float fade = exp(-max(pc.clock.x - p.w, 0.0) * 0.25);
            if (fade < 0.02)
                break;
            float r = 0.025 + 0.10 * p.z;
            float d = distance_to(uv, p.xy);
            depth += exp(-(d * d) / (r * r)) * fade * (0.35 + p.z);
        }
    }
    return clamp(depth, 0.0, 1.0);
}

vec2 fold_into(float angle, float r, float n)
{
    float seg = 6.2831853 / n;
    float a = abs(mod(angle, seg) - seg * 0.5);
    return vec2(cos(a), sin(a)) * r;
}

/// The spiral: steady circling folds the picture around the pen into a kaleidoscope.
/// It gains segments as it grows (blending from one count to the next), turns as the
/// pen circles, and bends its arms into a spiral the way the pen is circling.
vec2 fold(vec2 uv, vec2 centre, float amount, float spin, float bend)
{
    if (amount < 0.02)
        return uv;
    vec2 d = (uv - centre) * ASPECT;
    float r = length(d);
    float angle = atan(d.y, d.x) + spin + bend * amount * r * 8.0;
    float k = amount * 6.0;
    float n = 3.0 + floor(k);
    vec2 folded = mix(fold_into(angle, r, n), fold_into(angle, r, n + 1.0), smoothstep(0.0, 1.0, fract(k)));
    return mix(uv, centre + folded / ASPECT, smoothstep(0.02, 0.4, amount));
}

vec4 time_brush(vec2 uv)
{
    float depth = brush(uv);
    float near = exp(-pow(distance_to(uv, pc.pen.xy), 2.0) / 0.02);
    if (pc.clock.y > 0.5)
        depth = max(depth, near * (0.3 + pc.pen.z));

    vec4 colour = past_a(depth, uv);
    float ghost = pc.pen.w * near * 0.6 * (1.0 - 0.5 * pc.clock.y);
    colour = mix(colour, past_b(0.3, uv), ghost);
    float core = smoothstep(0.75, 1.0, depth);
    return mix(colour, tap(A_HELD, uv), core * weight(A_HELD) * 0.7);
}

vec4 tilt_smear(vec2 uv)
{
    vec2 dir = pc.tilt.zw;
    if (length(dir) < 0.05)
        dir = length(pc.motion.xy) > 0.01 ? normalize(pc.motion.xy) * 0.3 : vec2(0.3, 0.0);
    float len = 0.03 + 0.35 * pc.pen.z + 0.3 * length(pc.tilt.zw);

    vec4 sum = vec4(0.0);
    float total = 0.0;
    for (int i = 0; i < 10; ++i) {
        float s = float(i) / 9.0;
        float w = exp(-2.0 * s);
        vec2 q = uv - dir * len * s;
        vec4 a = through(A_TILT, A_PRESS, A_REWIND, A_DEEP, s, q);
        vec4 b = past_b(s, q);
        sum += mix(a, b, pc.pen.w * 0.3 * s) * w;
        total += w;
    }
    return sum / total;
}

vec4 slit(vec2 uv)
{
    float angle = length(pc.tilt.zw) < 0.05 ? pc.clock.x * 0.2 : atan(pc.tilt.w, pc.tilt.z);
    vec2 n = vec2(-sin(angle), cos(angle));
    float dist = dot((uv - pc.pen.xy) * ASPECT, n);
    float depth = abs(dist) * (1.2 + 3.0 * pc.pen.z);
    depth = clamp(depth + 0.04 * sin(dist * 60.0 - pc.clock.x * 3.0) * pc.motion.z, 0.0, 1.0);

    vec4 colour = dist > 0.0 ? past_a(depth, uv) : past_b(depth, uv);
    colour.rgb += exp(-abs(dist) * 400.0) * (0.15 + pc.pen.z);
    return colour;
}

uint visible(uint layer) { return weight(layer) > 0.01 ? layer : A_NOW; }

vec4 mosaic(vec2 uv)
{
    uint n = trail_ready() ? min(pc.trail_count, 96u) : 0u;
    if (n < 4u) {
        vec2 cells = vec2(4.0, 3.0);
        vec2 cell = floor(uv * cells);
        uint layer = visible(uint(cell.y * cells.x + cell.x));
        vec4 colour = tap(layer, fract(uv * cells));
        vec2 edge = abs(fract(uv * cells) - 0.5);
        bool under_pen = all(equal(cell, pc.symbol.xy));
        colour *= under_pen ? 1.0 : 0.55;
        return colour * (1.0 - 0.6 * smoothstep(0.48, 0.5, max(edge.x, edge.y)));
    }

    float best = distance_to(uv, pc.pen.xy);
    float second = 1e9;
    uint layer = pc.clock.y > 0.5 ? A_HELD : B_NOW;
    for (uint k = 0u; k < n; k += 4u) {
        float d = distance_to(uv, trail_point(k).xy);
        if (d < best) {
            second = best;
            best = d;
            layer = (k / 4u + 1u) % 12u;
        } else if (d < second) {
            second = d;
        }
    }
    vec4 colour = tap(visible(layer), uv);
    float edge = 1.0 - smoothstep(0.0, 0.006, second - best);
    return colour + edge * (0.25 + pc.pen.z);
}


const float TAU = 6.2831853;

vec3 hue_colour(float h)
{
    vec3 k = abs(fract(h + vec3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0) - 1.0;
    return clamp(k, 0.0, 1.0);
}

float band(float d, float r, float w, float aa) { return 1.0 - smoothstep(w, w + aa, abs(d - r)); }
float fill(float d, float r, float aa) { return 1.0 - smoothstep(r, r + aa, d); }

float segment(vec2 p, vec2 a, vec2 b, float w, float aa)
{
    vec2 pa = p - a;
    vec2 ba = b - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-8), 0.0, 1.0);
    return 1.0 - smoothstep(w, w + aa, length(pa - ba * h));
}

float hash1(float n) { return fract(sin(n) * 43758.5453); }

float wobble(float a)
{
    float i = floor(a);
    float f = fract(a);
    return mix(hash1(i), hash1(i + 1.0), f * f * (3.0 - 2.0 * f)) * 2.0 - 1.0;
}

vec3 paint(vec3 under, vec3 colour, float alpha) { return mix(under, colour, clamp(alpha, 0.0, 1.0)); }

/// The pen drawn where it is, one visual property per dimension:
/// pressure: centre disc size; contact: disc filled or hollow; hover height: ring size;
/// tilt: ring stretched into the pen's shadow, needle along the pen's lean;
/// speed: a tail behind the motion (drawn neutral, so colour stays the video's);
/// curvature: the ring breaks into more dashes; jerk: the ring edge shakes;
/// motion (pen time): ring thickness and glow; the marker turns with walk time, backwards while retracing;
/// lattice: the cell under the pen, brighter when scribbling;
/// trail: recent stroke points, size by pressure, fading in scene time.
vec3 pen_overlay(vec3 colour, vec2 uv)
{
    vec2 s = uv * ASPECT;
    float aa = max(fwidth(s.y), 1e-4) * 1.2;
    float presence = pc.extra.y > 0.5 ? 1.0 : 0.3;
    float contact = pc.clock.y;
    float speed = clamp(pc.motion.z / 3.0, 0.0, 1.0);
    float curl = clamp(pc.motion.w / 60.0, 0.0, 1.0);
    float rough = clamp(pc.extra.z, 0.0, 1.0);
    float flow = clamp(abs(pc.symbol.w) / 4.0, 0.0, 1.0);
    vec3 tint = vec3(0.92);

    vec2 cells = vec2(4.0, 3.0);
    vec2 to_line = min(fract(uv * cells), 1.0 - fract(uv * cells)) / cells * ASPECT;
    colour = paint(colour, vec3(1.0), 0.05 * (1.0 - smoothstep(0.0, aa, min(to_line.x, to_line.y))));
    if (all(equal(floor(uv * cells), pc.symbol.xy)))
        colour = paint(colour, vec3(1.0), (0.03 + 0.08 * pc.symbol.z) * presence);

    if (trail_ready()) {
        uint n = min(pc.trail_count, TRAIL);
        for (uint k = 0u; k < n; ++k) {
            vec4 q = trail_point(k);
            float fade = exp(-max(pc.clock.x - q.w, 0.0) * 0.4);
            if (fade < 0.03)
                break;
            float d = length(s - q.xy * ASPECT);
            colour = paint(colour, tint, fill(d, 0.002 + 0.008 * q.z, aa) * fade * 0.35);
        }
    }

    vec2 p = pc.pen.xy * ASPECT;
    vec2 d = s - p;

    if (speed > 0.02 && length(pc.motion.xy) > 1e-4) {
        vec2 dir = normalize(pc.motion.xy * ASPECT);
        float len = 0.02 + 0.16 * speed;
        float along = clamp(dot(-d, dir) / len, 0.0, 1.0);
        float width = 0.005 * (1.0 - along);
        float tail = segment(s, p, p - dir * len, width, aa) * (1.0 - along);
        colour = paint(colour, tint, tail * 0.35 * presence);
    }

    vec2 t = pc.tilt.xy;
    float lean = length(t);
    vec2 tdir = lean > 1e-3 ? t / lean : vec2(1.0, 0.0);
    vec2 tperp = vec2(-tdir.y, tdir.x);
    float stretch = 1.0 + 2.5 * lean;
    vec2 q = d - tdir * lean * 0.03;
    vec2 e = vec2(dot(q, tdir) / stretch, dot(q, tperp));
    float de = length(e);
    float angle = atan(e.y, e.x);

    float radius = (0.034 + 0.05 * (1.0 - pc.pen.w)) * (contact > 0.5 ? 0.85 : 1.0);
    float edge = radius + rough * 0.007 * wobble(angle * 3.0 + pc.clock.x * 25.0);
    float ring = band(de, edge, 0.0025 + 0.004 * flow, aa);
    if (curl > 0.05) {
        float dashes = fract(angle * (3.0 + floor(curl * 12.0)) / TAU);
        ring *= smoothstep(0.30, 0.36, dashes) * (1.0 - smoothstep(0.94, 1.0, dashes));
    }
    colour += tint * flow * 0.12 * exp(-abs(de - edge) * 35.0) * presence;
    colour = paint(colour, tint, ring * 0.6 * presence);

    float turn = pc.clock.z * 1.5;
    vec2 marker = p + tdir * (lean * 0.03 + cos(turn) * radius * stretch) + tperp * (sin(turn) * radius);
    colour = paint(colour, vec3(1.0), fill(length(s - marker), 0.005, aa) * 0.7 * presence);

    if (lean > 0.02)
        colour = paint(colour, vec3(1.0), segment(s, p, p + tdir * (0.008 + 0.12 * lean), 0.0018, aa) * 0.6 * presence);

    float centre = contact > 0.5
        ? fill(length(d), 0.004 + 0.024 * pc.pen.z, aa)
        : band(length(d), 0.004, 0.0012, aa);
    colour = paint(colour, vec3(1.0), centre * 0.7 * presence);

    return colour;
}

/// Bars, left to right: pressure, hover, tilt x, tilt y (from the middle), speed, curvature,
/// motion (from the middle: up forwards, down retracing), jerk; attention, agitation; how far back;
/// tendencies: tilt smear, slit, mosaic, spiral, other walk.
vec3 meters(vec3 colour, vec2 uv)
{
    vec2 s = uv * ASPECT;
    float values[16] = float[16](
        pc.pen.z, pc.pen.w, pc.tilt.x * 1.5, pc.tilt.y * 1.5,
        clamp(pc.motion.z / 3.0, 0.0, 1.0), clamp(pc.motion.w / 60.0, 0.0, 1.0),
        pc.symbol.w / 3.0, clamp(pc.extra.z, 0.0, 1.0),
        clamp(pc.colour.x, 0.0, 1.0), clamp(pc.colour.w, 0.0, 1.0),
        clamp(pc.extra.x, 0.0, 1.0),
        pc.blend.y, pc.blend.z, pc.blend.w, pc.twist.x, pc.twist.w);
    vec3 tints[16] = vec3[16](
        vec3(1.0), vec3(0.6, 0.8, 1.0), vec3(1.0, 0.5, 0.9), vec3(0.7, 0.5, 1.0),
        vec3(1.0, 0.6, 0.2), vec3(0.4, 1.0, 0.5), vec3(1.0, 0.95, 0.3), vec3(1.0, 0.3, 0.3),
        vec3(0.55, 0.95, 0.85), vec3(1.0, 0.45, 0.25),
        vec3(0.35, 0.45, 1.0),
        vec3(0.95, 0.55, 0.75), vec3(0.9, 0.9, 0.6), vec3(0.5, 0.9, 1.0), vec3(0.7, 1.0, 0.7), vec3(1.0, 0.75, 0.5));
    float base = 0.97;
    float height = 0.12;
    for (int i = 0; i < 16; ++i) {
        float x0 = 0.03 + float(i) * 0.022 + (i >= 8 ? 0.012 : 0.0) + (i >= 10 ? 0.012 : 0.0) + (i >= 11 ? 0.012 : 0.0);
        if (s.x < x0 || s.x > x0 + 0.012 || s.y > base || s.y < base - height)
            continue;
        colour = mix(colour, vec3(0.0), 0.45);
        bool centred = i == 2 || i == 3 || i == 6;
        float v = clamp(values[i], centred ? -1.0 : 0.0, 1.0);
        float from = centred ? base - height * 0.5 : base;
        float to = centred ? from - v * height * 0.5 : base - v * height;
        if (s.y <= max(from, to) && s.y >= min(from, to))
            colour = tints[i];
    }
    return colour;
}

float luma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }

/// Attention left at this point of the screen, read bilinearly from the grid.
float attention_here(vec2 screen)
{
    if ((pc.mode & 0x800u) == 0u || pc.map_w == 0u || pc.map_h == 0u)
        return 0.0;
    vec2 size = vec2(float(pc.map_w), float(pc.map_h));
    vec2 g = clamp(screen * size - 0.5, vec2(0.0), size - 1.0);
    uvec2 a = uvec2(floor(g));
    uvec2 b = min(a + 1u, uvec2(pc.map_w - 1u, pc.map_h - 1u));
    vec2 f = fract(g);
    float v00 = pc.map.value[a.y * pc.map_w + a.x];
    float v10 = pc.map.value[a.y * pc.map_w + b.x];
    float v01 = pc.map.value[b.y * pc.map_w + a.x];
    float v11 = pc.map.value[b.y * pc.map_w + b.x];
    return mix(mix(v00, v10, f.x), mix(v01, v11, f.x), f.y);
}

/// Ink laid down at this point of the screen: colour and amount, read bilinearly.
vec4 ink_here(vec2 screen)
{
    if ((pc.mode & 0x800u) == 0u || pc.map_w == 0u || pc.map_h == 0u)
        return vec4(1.0, 1.0, 1.0, 0.0);
    uint cells = pc.map_w * pc.map_h;
    vec2 size = vec2(float(pc.map_w), float(pc.map_h));
    vec2 g = clamp(screen * size - 0.5, vec2(0.0), size - 1.0);
    uvec2 a = uvec2(floor(g));
    uvec2 b = min(a + 1u, uvec2(pc.map_w - 1u, pc.map_h - 1u));
    vec2 f = fract(g);
    uint i00 = cells + 4u * (a.y * pc.map_w + a.x);
    uint i10 = cells + 4u * (a.y * pc.map_w + b.x);
    uint i01 = cells + 4u * (b.y * pc.map_w + a.x);
    uint i11 = cells + 4u * (b.y * pc.map_w + b.x);
    vec4 v00 = vec4(pc.map.value[i00], pc.map.value[i00 + 1u], pc.map.value[i00 + 2u], pc.map.value[i00 + 3u]);
    vec4 v10 = vec4(pc.map.value[i10], pc.map.value[i10 + 1u], pc.map.value[i10 + 2u], pc.map.value[i10 + 3u]);
    vec4 v01 = vec4(pc.map.value[i01], pc.map.value[i01 + 1u], pc.map.value[i01 + 2u], pc.map.value[i01 + 3u]);
    vec4 v11 = vec4(pc.map.value[i11], pc.map.value[i11 + 1u], pc.map.value[i11 + 2u], pc.map.value[i11 + 3u]);
    return mix(mix(v00, v10, f.x), mix(v01, v11, f.x), f.y);
}

vec3 tone(float hue, float saturation) { return mix(vec3(1.0), hue_colour(hue), saturation); }

/// Colour develops pixel by pixel, never all at once.
///
/// The picture starts grey. Where attention has built up (overall, and more where
/// the pen has rested calmly) colour comes back in a fixed order:
/// - midtones first, then the band widens toward shadows and highlights;
/// - structure before flat walls (edges from the neighbouring pixels);
/// - the colour already in the picture (the pixel's own, mixed with its
///   neighbours' over a radius that grows) is brought out, up to about 7 times;
/// - a light-to-dark palette, amber highlights and teal shadows by default, grows
///   from pale to strong; edges lean to the shadow hue; the pen's held lean turns
///   the palette slowly.
/// - ink: new colour laid down where attention rested, kept in its own cells. It
///   tints by each pixel's own light (light walls take a pale version, shadows a
///   deep one), stronger on edges, and gives the bland stretches colour of their own.
/// Rushing drains it back to grey and leaves a fine grain where colour was lost.
vec3 colourise(vec3 c, vec2 uv, vec2 screen)
{
    float attention = clamp(pc.colour.x, 0.0, 1.0);
    float here = attention_here(screen);
    float develop = clamp(attention * (0.45 + 0.55 * here) + 0.45 * here, 0.0, 1.0);

    float lum = luma(c);
    vec3 own = c - lum;

    vec2 texel = vec2(1.0 / 640.0, 1.0 / 360.0) * (1.0 + 8.0 * develop);
    vec3 e = tap(A_NOW, uv + vec2(texel.x, 0.0)).rgb;
    vec3 w = tap(A_NOW, uv - vec2(texel.x, 0.0)).rgb;
    vec3 n = tap(A_NOW, uv + vec2(0.0, texel.y)).rgb;
    vec3 s = tap(A_NOW, uv - vec2(0.0, texel.y)).rgb;
    float structure = smoothstep(0.02, 0.12, length(vec2(luma(e) - luma(w), luma(n) - luma(s))));
    vec3 around = 0.25 * (e + w + n + s);
    vec3 around_colour = around - luma(around);

    float width = 0.22 + 0.8 * develop;
    float band = 1.0 - smoothstep(width * 0.55, width, abs(lum - 0.5));
    float reveal = smoothstep(0.0, 0.65, develop * mix(0.75, 1.3, structure)) * mix(band, 1.0, develop);

    vec3 latent = mix(own, around_colour, 0.5 * develop) * (1.0 + 6.0 * develop);

    vec2 lean = pc.colour.yz;
    float turn = length(lean) > 0.02 ? atan(lean.y, lean.x) / TAU : 0.0;
    float light_hue = fract(0.09 + turn * clamp(length(lean) * 1.5, 0.0, 1.0));
    float shade_hue = fract(light_hue + 0.47);
    float strength = 0.2 + 0.6 * develop;
    vec3 palette = mix(vec3(1.0), mix(hue_colour(shade_hue), hue_colour(light_hue), smoothstep(0.2, 0.8, lum)), strength);
    palette = mix(palette, mix(vec3(1.0), hue_colour(shade_hue), strength), 0.35 * structure * develop);
    vec3 mapped = lum * palette / max(luma(palette), 1e-3);

    vec3 developed = clamp(mapped + latent, 0.0, 1.0);
    vec3 grey = vec3(lum) * vec3(0.98, 1.0, 1.03);
    vec3 result = mix(grey, developed, reveal);

    vec4 ink = ink_here(screen);
    float inked = clamp(ink.a, 0.0, 1.0) * mix(0.65, 1.0, structure) * (0.55 + 0.45 * attention);
    vec3 tinted = clamp(ink.rgb * lum * 1.35, 0.0, 1.0);
    result = mix(result, tinted, 0.8 * inked);

    float grain = hash1(dot(floor(screen * vec2(1280.0, 720.0)), vec2(12.9898, 78.233)) + floor(pc.clock.x * 24.0)) - 0.5;
    result += grain * 0.04 * clamp(pc.colour.w, 0.0, 1.0) * (1.0 - max(reveal, inked));
    return clamp(result, 0.0, 1.0);
}

void main()
{
    vec2 uv = fold(fragTexCoord, pc.pen.xy, clamp(pc.twist.x, 0.0, 1.0), pc.twist.y, pc.twist.z);

    // The picture modes blend by how much each tendency has built; only the ones present are drawn.
    vec4 colour = vec4(0.0);
    float total = 0.0;
    if (pc.blend.x > 0.01) { colour += time_brush(uv) * pc.blend.x; total += pc.blend.x; }
    if (pc.blend.y > 0.01) { colour += tilt_smear(uv) * pc.blend.y; total += pc.blend.y; }
    if (pc.blend.z > 0.01) { colour += slit(uv) * pc.blend.z; total += pc.blend.z; }
    if (pc.blend.w > 0.01) { colour += mosaic(uv) * pc.blend.w; total += pc.blend.w; }
    colour = total > 0.0 ? colour / total : time_brush(uv);

    float tearing = clamp(pc.motion.z / 6.0 + 0.6 * pc.symbol.z, 0.0, 1.0);
    if (tearing > 0.02) {
        vec2 off = clamp(pc.motion.xy * 0.006, vec2(-0.04), vec2(0.04));
        colour.r = mix(colour.r, tap(A_REWIND, uv + off).r, tearing);
        colour.b = mix(colour.b, tap(B_STUTTER, uv - off).b, tearing);
    }

    // Rushing blurs the walk outward from the pen, and calm clears it (agitation 0.15 to 0.85).
    float rush = smoothstep(0.15, 0.85, pc.colour.w);
    if (rush > 0.01) {
        float swap = clamp(pc.twist.w, 0.0, 1.0);
        vec4 sum = vec4(0.0);
        for (int i = 0; i < 9; ++i) {
            vec2 q = uv + (uv - pc.pen.xy) * (0.18 * rush * float(i) / 8.0);
            sum += mix(tap(A_NOW, q), tap(B_NOW, q), swap);
        }
        colour = mix(colour, sum / 9.0, 0.75 * rush);
    }

    colour.rgb = colourise(clamp(colour.rgb, 0.0, 1.0), uv, fragTexCoord);

    vec2 c = fragTexCoord - 0.5;
    colour.rgb *= 1.0 - 0.6 * dot(c, c);

    vec3 shown = clamp(colour.rgb, 0.0, 1.0);
    if ((pc.mode & 0x400u) != 0u) {
        shown = pen_overlay(shown, fragTexCoord);
        if ((pc.mode & 0x1000u) != 0u)
            shown = meters(shown, fragTexCoord);
    }
    if (pc.extra.w >= 0.0 && fragTexCoord.y < 0.006 && fragTexCoord.x < pc.extra.w)
        shown = vec3(0.9, 0.1, 0.1);
    outColor = vec4(clamp(shown, 0.0, 1.0), 1.0);
}
