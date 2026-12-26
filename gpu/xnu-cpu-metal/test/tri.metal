// SPDX-License-Identifier: GPL-2.0-or-later
#include <metal_stdlib>
using namespace metal;

struct VOut {
    float4 pos [[position]];
    float4 color;
};

vertex VOut tri_vertex(uint vid [[vertex_id]]) {
    const float2 pos[3] = {
        float2(-0.8, -0.8),
        float2( 0.8, -0.8),
        float2( 0.0,  0.8),
    };
    VOut o;
    o.pos = float4(pos[vid], 0.0, 1.0);
    o.color = float4(1.0, 0.2, 0.0, 1.0); // bright orange-red
    return o;
}

fragment float4 tri_fragment(VOut in [[stage_in]]) {
    return in.color;
}

// The same triangle in green, for a draw that must win or lose against the orange one
fragment float4 tri_fragment_green(VOut in [[stage_in]]) {
    return float4(0.0, 1.0, 0.0, 1.0);
}

// One thread per element of a grid of one axis: the thread's position in the grid, written where it is
kernel void fill_index(uint idx [[thread_position_in_grid]], device uint *out [[buffer(0)]]) {
    out[idx] = idx * 2 + 1;
}

// The triangle in what one texture holds at its middle
fragment float4 tri_fragment_texture(VOut in [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) {
    return t.sample(s, float2(0.5, 0.5));
}

// A texture and its sampler, kept together by address
struct TextureEnv {
    thread texture2d<float> *texture;
    thread sampler *sampler;
};

// The triangle in the sum of two textures, each taken from an array of such pairs at a run-time index
fragment float4 tri_fragment_pairs(VOut in [[stage_in]],
                                   texture2d<float> t0 [[texture(0)]], sampler s0 [[sampler(0)]],
                                   texture2d<float> t1 [[texture(1)]], sampler s1 [[sampler(1)]]) {
    TextureEnv env[2];
    env[0].texture = &t0; env[0].sampler = &s0;
    env[1].texture = &t1; env[1].sampler = &s1;
    float4 c = float4(0.0);
    for (int i = 1; i < 3; ++i) {
        volatile bool progress = true;
        if (c.x > 255.0) { c.x = 255.0; break; }
        c += env[i - 1].texture->sample(*env[i - 1].sampler, float2(0.5, 0.5));
    }
    return c;
}

// One triangle over the whole target, in its barycentric weights
vertex VOut full_vertex(uint vid [[vertex_id]]) {
    const float2 pos[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };
    VOut o;
    o.pos = float4(pos[vid], 0.0, 1.0);
    o.color = float4(0.0);
    return o;
}

fragment float4 full_fragment_barycentric(VOut in [[stage_in]], float3 weights [[barycentric_coord]]) {
    return float4(weights, 1.0);
}

struct Item {
    int4 position;
    float4 color;
    int2 size;
    int offset;
    uint flags;
};

// A buffer bound as a reference to an array of structs, without a size and with one
kernel void array_reference(const constant Item (&items [[buffer(0)]])[], const device Item (&four [[buffer(1)]])[4],
                            device float *out [[buffer(2)]], uint i [[thread_position_in_grid]]) {
    out[i] = items[i].color.y + float(four[i].flags);
}

// Clip-space corners from a buffer
vertex VOut given_vertex(uint vid [[vertex_id]], const device float4 *corners [[buffer(0)]]) {
    return { corners[vid], float4(1.0) };
}

struct Samplers {
    array<sampler, 3> samplers [[id(0)]];
};

struct Sampled {
    thread texture2d<float> *texture;
    constant sampler *samp;
};

// Bound textures sampled via argument-buffer samplers (nearest, linear, nearest+wrap, plus second texture via first).
kernel void argument_samplers(texture2d<float> a [[texture(0)]], texture2d<float> b [[texture(1)]],
                              constant Samplers &s [[buffer(0)]], device float *out [[buffer(1)]]) {
    Sampled nearest = { &a, &s.samplers[0] }, linear = { &a, &s.samplers[1] }, wrapped = { &a, &s.samplers[2] };
    out[0] = nearest.texture->sample(*nearest.samp, float2(0.4, 0.5)).x;
    out[1] = linear.texture->sample(*linear.samp, float2(0.5, 0.5)).x;
    out[2] = wrapped.texture->sample(*wrapped.samp, float2(1.25, 0.5)).x;
    out[3] = b.sample(s.samplers[0], float2(0.4, 0.5)).x;
}

// A kernel writes a draw into an indirect command buffer
struct IndirectCommands { command_buffer commands [[id(0)]]; };
kernel void encode_draw(constant IndirectCommands &icb [[buffer(0)]], const device float4 *corners [[buffer(1)]]) {
    render_command draw(icb.commands, 1);
    draw.set_vertex_buffer(corners, 0);
    draw.draw_primitives(primitive_type::triangle, 0, 3, 1, 0);
}
kernel void indirect_fill(device uint *out [[buffer(0)]], constant uint &value [[buffer(1)]], uint i [[thread_position_in_grid]]) {
    out[i] = value + i;
}

// Quad patch with curved lower edge (visible only when tessellated).
struct ControlPoint { float2 p [[attribute(0)]]; };
struct QuadPatch { patch_control_point<ControlPoint> corners; };
[[patch(quad, 4)]] vertex VOut patch_vertex(QuadPatch in [[stage_in]], float2 at [[position_in_patch]]) {
    float2 p = mix(mix(in.corners[0].p, in.corners[1].p, at.x), mix(in.corners[3].p, in.corners[2].p, at.x), at.y);
    p.y -= 2.0 * at.x * (1.0 - at.x) * (1.0 - at.y);
    return { float4(p, 0.0, 1.0), float4(1.0) };
}
vertex VOut attribute_vertex(ControlPoint in [[stage_in]]) {
    return { float4(in.p, 0.0, 1.0), float4(1.0) };
}

constant uint first_value [[function_constant(3)]];
constant bool backwards [[function_constant(5)]];
kernel void constant_fill(device uint *out [[buffer(0)]], uint i [[thread_position_in_grid]]) {
    out[i] = is_function_constant_defined(backwards) && backwards ? first_value - i : first_value + i;
}

struct Fetched { float2 at [[attribute(0)]]; uint tag [[attribute(1)]]; };
kernel void fetch(Fetched in [[stage_in]], device float4 *out [[buffer(5)]], uint i [[thread_position_in_grid]]) {
    out[i] = float4(in.at, float(in.tag), float(i));
}

// Stitched from two specializations of the same function, with different constants and names, as MPSGraph does
constant float stitch_bias [[function_constant(7)]];
[[stitchable]] float biased_add(float x) { return x + stitch_bias; }
