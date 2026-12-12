///////////////////////////////////////////////////////////////////////////////////
// Copyright(c) 2016-2022 Panos Karabelas
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and / or sell
// copies of the Software, and to permit persons to whom the Software is furnished
// to do so, subject to the following conditions :
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
// FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE AUTHORS OR
// COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
// IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
// CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
///////////////////////////////////////////////////////////////////////////////////
// File changes (yyyy-mm-dd)
// 2025-11-05: Jakub Brzyski: Added dynamic variance, base variance value adjusted to reduce ghosting
// 2022-05-06: Panos Karabelas: first commit
// 2020-12-05: Joan Fons: convert to Vulkan and Godot
///////////////////////////////////////////////////////////////////////////////////

#[compute]

#version 450

#VERSION_DEFINES

// Based on Spartan Engine's TAA implementation (without TAA upscale).
// <https://github.com/PanosK92/SpartanEngine/blob/a8338d0609b85dc32f3732a5c27fb4463816a3b9/Data/shaders/temporal_antialiasing.hlsl>

#define GROUP_SIZE 8
#define FLT_MIN 0.00000001
#define FLT_MAX 32767.0
#define RPC_9 0.11111111111
#define RPC_16 0.0625

#define DISOCCLUSION_SCALE 0.01 // Scale the weight of this pixel calculated as (change in velocity - threshold) * scale.

// lestoroer#fix: Reversible HDR compression (knee=1.25) bounds specular/GI fireflies while keeping
// stillness crisp and thin HDR emissives stable across still, orbit, and scroll transitions.
#define TAA_TONEMAP_KNEE 1.25f
#define TAA_TONEMAP_LIMIT 1.2498f

layout(local_size_x = GROUP_SIZE, local_size_y = GROUP_SIZE, local_size_z = 1) in;

layout(rgba16f, set = 0, binding = 0) uniform restrict readonly image2D color_buffer;
layout(set = 0, binding = 1) uniform sampler2D depth_buffer;
layout(rg16f, set = 0, binding = 2) uniform restrict readonly image2D velocity_buffer;
layout(rg16f, set = 0, binding = 3) uniform restrict readonly image2D last_velocity_buffer;
layout(set = 0, binding = 4) uniform sampler2D history_buffer;
layout(rgba16f, set = 0, binding = 5) uniform restrict writeonly image2D output_buffer;

#ifdef USE_REFLECTION_HIT // lestoroer#gi
layout(set = 0, binding = 6) uniform sampler2D reflection_hit;
#endif

layout(push_constant, std430) uniform Params {
	vec2 resolution;
	float disocclusion_threshold; // 0.1 / max(params.resolution.x, params.resolution.y)
	float variance_dynamic;
}
params;

const ivec2 kOffsets3x3[9] = {
	ivec2(-1, -1),
	ivec2(0, -1),
	ivec2(1, -1),
	ivec2(-1, 0),
	ivec2(0, 0),
	ivec2(1, 0),
	ivec2(-1, 1),
	ivec2(0, 1),
	ivec2(1, 1),
};

/*------------------------------------------------------------------------------
						THREAD GROUP SHARED MEMORY (LDS)
------------------------------------------------------------------------------*/

const int kBorderSize = 1;
const int kGroupSize = GROUP_SIZE;
const int kTileDimension = kGroupSize + kBorderSize * 2;
const int kTileDimension2 = kTileDimension * kTileDimension;

// lestoroer#fix: High-knee hue-preserving HDR compression and YCoCg conversion for TAA.
float max3(vec3 c) {
	return max(c.r, max(c.g, c.b));
}

vec3 tonemap_taa(vec3 hdr) {
	if (any(isnan(hdr)) || any(isinf(hdr))) {
		return vec3(0.0);
	}
	hdr = max(hdr, vec3(0.0));
	return hdr / (1.0f + max3(hdr) / TAA_TONEMAP_KNEE);
}

vec3 tonemap_taa_inverse(vec3 tm) {
	if (any(isnan(tm)) || any(isinf(tm))) {
		return vec3(0.0);
	}
	tm = clamp(tm, vec3(0.0), vec3(TAA_TONEMAP_LIMIT));
	return clamp(tm / max(1.0f - max3(tm) / TAA_TONEMAP_KNEE, 1e-4f), vec3(0.0), vec3(FLT_MAX));
}

vec3 rgb_to_ycocg(vec3 rgb) {
	float y = 0.25f * rgb.r + 0.5f * rgb.g + 0.25f * rgb.b;
	float co = 0.5f * rgb.r - 0.5f * rgb.b;
	float cg = -0.25f * rgb.r + 0.5f * rgb.g - 0.25f * rgb.b;
	return vec3(y, co, cg);
}

vec3 ycocg_to_rgb(vec3 ycocg) {
	float tmp = ycocg.x - ycocg.z;
	return vec3(tmp + ycocg.y, ycocg.x + ycocg.z, tmp - ycocg.y);
}

float get_depth(ivec2 thread_id) {
	return texelFetch(depth_buffer, thread_id, 0).r;
}

shared vec3 tile_color[kTileDimension][kTileDimension];
shared float tile_depth[kTileDimension][kTileDimension];

vec3 load_color(ivec2 group_thread_id) {
	group_thread_id += kBorderSize;
	return tile_color[group_thread_id.x][group_thread_id.y];
}

void store_color(ivec2 group_thread_id, vec3 color) {
	tile_color[group_thread_id.x][group_thread_id.y] = color;
}

float load_depth(ivec2 group_thread_id) {
	group_thread_id += kBorderSize;
	return tile_depth[group_thread_id.x][group_thread_id.y];
}

void store_depth(ivec2 group_thread_id, float depth) {
	tile_depth[group_thread_id.x][group_thread_id.y] = depth;
}

void store_color_depth(ivec2 group_thread_id, ivec2 thread_id) {
	// out of bounds clamp
	thread_id = clamp(thread_id, ivec2(0, 0), ivec2(params.resolution) - ivec2(1, 1));

	// lestoroer#fix: Store high-knee compressed HDR in LDS for bounded YCoCg variance clipping.
	store_color(group_thread_id, tonemap_taa(imageLoad(color_buffer, thread_id).rgb));
	store_depth(group_thread_id, get_depth(thread_id));
}

void populate_group_shared_memory(uvec2 group_id, uint group_index) {
	// Populate group shared memory
	ivec2 group_top_left = ivec2(group_id) * kGroupSize - kBorderSize;
	if (group_index < (kTileDimension2 >> 2)) {
		ivec2 group_thread_id_1 = ivec2(group_index % kTileDimension, group_index / kTileDimension);
		ivec2 group_thread_id_2 = ivec2((group_index + (kTileDimension2 >> 2)) % kTileDimension, (group_index + (kTileDimension2 >> 2)) / kTileDimension);
		ivec2 group_thread_id_3 = ivec2((group_index + (kTileDimension2 >> 1)) % kTileDimension, (group_index + (kTileDimension2 >> 1)) / kTileDimension);
		ivec2 group_thread_id_4 = ivec2((group_index + kTileDimension2 * 3 / 4) % kTileDimension, (group_index + kTileDimension2 * 3 / 4) / kTileDimension);

		store_color_depth(group_thread_id_1, group_top_left + group_thread_id_1);
		store_color_depth(group_thread_id_2, group_top_left + group_thread_id_2);
		store_color_depth(group_thread_id_3, group_top_left + group_thread_id_3);
		store_color_depth(group_thread_id_4, group_top_left + group_thread_id_4);
	}

	// Wait for group threads to load store data.
	groupMemoryBarrier();
	barrier();
}

/*------------------------------------------------------------------------------
								VELOCITY
------------------------------------------------------------------------------*/

// lestoroer#fix: Forward+ uses reverse-Z (near = 1.0, far = 0.0), so closest depth is the maximum.
// Also fixed upstream (-1, -1) off-by-one bug where group_top_left (which already subtracted kBorderSize)
// was added to un-bordered max_pos, shifting velocity lookup by (-1, -1) px across the entire screen.
void depth_test_max(ivec2 pos, inout float max_depth, inout ivec2 max_pos) {
	float depth = load_depth(pos);

	if (depth > max_depth) {
		max_depth = depth;
		max_pos = pos;
	}
}

// Returns velocity with closest depth (3x3 neighborhood)
void get_closest_pixel_velocity_3x3(in ivec2 group_pos, ivec2 group_origin, out vec2 velocity, out float max_depth) { // lestoroer#fix
	max_depth = 0.0;
	ivec2 max_pos = group_pos;

	depth_test_max(group_pos + kOffsets3x3[0], max_depth, max_pos);
	depth_test_max(group_pos + kOffsets3x3[1], max_depth, max_pos);
	depth_test_max(group_pos + kOffsets3x3[2], max_depth, max_pos);
	depth_test_max(group_pos + kOffsets3x3[3], max_depth, max_pos);
	depth_test_max(group_pos + kOffsets3x3[4], max_depth, max_pos);
	depth_test_max(group_pos + kOffsets3x3[5], max_depth, max_pos);
	depth_test_max(group_pos + kOffsets3x3[6], max_depth, max_pos);
	depth_test_max(group_pos + kOffsets3x3[7], max_depth, max_pos);
	depth_test_max(group_pos + kOffsets3x3[8], max_depth, max_pos);

	ivec2 vel_coord = clamp(group_origin + max_pos, ivec2(0), ivec2(params.resolution) - ivec2(1));
	velocity = imageLoad(velocity_buffer, vel_coord).xy;
}

/*------------------------------------------------------------------------------
							  HISTORY SAMPLING
------------------------------------------------------------------------------*/

// lestoroer#fix: Exact 12-tap bicubic (4x4 minus corners) over integer texelFetch with per-texel tonemap_taa
// BEFORE filtering, eliminating hardware linear-HDR bilinear energy inflation and 360-degree LED bloat on motion.
vec3 sample_catmull_rom_12(sampler2D stex, vec2 uv, vec2 resolution, out float out_subpixel_blur) {
	vec2 sample_pos = uv * resolution - 0.5f;
	ivec2 base_pos = ivec2(floor(sample_pos));
	vec2 f = sample_pos - vec2(base_pos);
	out_subpixel_blur = max(4.0f * f.x * (1.0f - f.x), 4.0f * f.y * (1.0f - f.y));

	// Slightly sharper bicubic (a = -0.65) preserves thin LED strips and fine details during subpixel motion.
	const float a = -0.65f;
	vec2 f2 = f * f;
	vec2 f3 = f2 * f;
	vec2 w0 = a * (f - 2.0f * f2 + f3);
	vec2 w1 = 1.0f - (a + 3.0f) * f2 + (a + 2.0f) * f3;
	vec2 w2 = -a * f + (2.0f * a + 3.0f) * f2 - (a + 2.0f) * f3;
	vec2 w3 = a * (-f2 + f3);

	ivec2 max_coord = ivec2(resolution) - ivec2(1);
	ivec2 x0 = clamp(base_pos + ivec2(-1, 0), ivec2(0), max_coord);
	ivec2 x1 = clamp(base_pos + ivec2(0, 0), ivec2(0), max_coord);
	ivec2 x2 = clamp(base_pos + ivec2(1, 0), ivec2(0), max_coord);
	ivec2 x3 = clamp(base_pos + ivec2(2, 0), ivec2(0), max_coord);
	int y0 = clamp(base_pos.y - 1, 0, max_coord.y);
	int y1 = clamp(base_pos.y, 0, max_coord.y);
	int y2 = clamp(base_pos.y + 1, 0, max_coord.y);
	int y3 = clamp(base_pos.y + 2, 0, max_coord.y);

	vec3 c10 = tonemap_taa(texelFetch(stex, ivec2(x1.x, y0), 0).rgb);
	vec3 c20 = tonemap_taa(texelFetch(stex, ivec2(x2.x, y0), 0).rgb);

	vec3 c01 = tonemap_taa(texelFetch(stex, ivec2(x0.x, y1), 0).rgb);
	vec3 c11 = tonemap_taa(texelFetch(stex, ivec2(x1.x, y1), 0).rgb);
	vec3 c21 = tonemap_taa(texelFetch(stex, ivec2(x2.x, y1), 0).rgb);
	vec3 c31 = tonemap_taa(texelFetch(stex, ivec2(x3.x, y1), 0).rgb);

	vec3 c02 = tonemap_taa(texelFetch(stex, ivec2(x0.x, y2), 0).rgb);
	vec3 c12 = tonemap_taa(texelFetch(stex, ivec2(x1.x, y2), 0).rgb);
	vec3 c22 = tonemap_taa(texelFetch(stex, ivec2(x2.x, y2), 0).rgb);
	vec3 c32 = tonemap_taa(texelFetch(stex, ivec2(x3.x, y2), 0).rgb);

	vec3 c13 = tonemap_taa(texelFetch(stex, ivec2(x1.x, y3), 0).rgb);
	vec3 c23 = tonemap_taa(texelFetch(stex, ivec2(x2.x, y3), 0).rgb);

	float w10 = w1.x * w0.y, w20 = w2.x * w0.y;
	float w01 = w0.x * w1.y, w11 = w1.x * w1.y, w21 = w2.x * w1.y, w31 = w3.x * w1.y;
	float w02 = w0.x * w2.y, w12 = w1.x * w2.y, w22 = w2.x * w2.y, w32 = w3.x * w2.y;
	float w13 = w1.x * w3.y, w23 = w2.x * w3.y;

	float wsum = w10 + w20 + w01 + w11 + w21 + w31 + w02 + w12 + w22 + w32 + w13 + w23;
	vec3 result = (c10 * w10 + c20 * w20
			+ c01 * w01 + c11 * w11 + c21 * w21 + c31 * w31
			+ c02 * w02 + c12 * w12 + c22 * w22 + c32 * w32
			+ c13 * w13 + c23 * w23) / max(wsum, 1e-4f);

	return clamp(result, vec3(0.0f), vec3(TAA_TONEMAP_LIMIT));
}

/*------------------------------------------------------------------------------
							  HISTORY CLIPPING
------------------------------------------------------------------------------*/

// lestoroer#fix: Branchless NaN-safe Playdead ray-AABB clip (safe for negative YCoCg and flat regions).
vec3 clip_aabb(vec3 aabb_min, vec3 aabb_max, vec3 p, vec3 q) {
	vec3 p_clip = 0.5f * (aabb_max + aabb_min);
	vec3 e_clip = 0.5f * max(aabb_max - aabb_min, vec3(0.0f)) + vec3(1e-6f);
	vec3 v_clip = q - p_clip;
	vec3 v_unit = v_clip / e_clip;
	vec3 a_unit = abs(v_unit);
	float ma_unit = max(a_unit.x, max(a_unit.y, a_unit.z));
	if (ma_unit > 1.0f) {
		return p_clip + v_clip / ma_unit;
	}
	return q;
}

// lestoroer#fix: Clip history in YCoCg space; round 3x3 with cross-5 during motion to prevent diagonal LED bloat.
vec3 clip_history_3x3(ivec2 group_pos, vec3 color_history, float motion_t, out float out_luma_span, out float out_nbr_max_tm) {
	vec3 r1 = load_color(group_pos + kOffsets3x3[0]);
	vec3 r2 = load_color(group_pos + kOffsets3x3[1]);
	vec3 r3 = load_color(group_pos + kOffsets3x3[2]);
	vec3 r4 = load_color(group_pos + kOffsets3x3[3]);
	vec3 r5 = load_color(group_pos + kOffsets3x3[4]);
	vec3 r6 = load_color(group_pos + kOffsets3x3[5]);
	vec3 r7 = load_color(group_pos + kOffsets3x3[6]);
	vec3 r8 = load_color(group_pos + kOffsets3x3[7]);
	vec3 r9 = load_color(group_pos + kOffsets3x3[8]);

	vec3 rgb_min_3 = min(min(min(r1, r2), min(r3, r4)), min(min(r5, r6), min(min(r7, r8), r9)));
	vec3 rgb_max_3 = max(max(max(r1, r2), max(r3, r4)), max(max(r5, r6), max(max(r7, r8), r9)));
	vec3 rgb_min_c = min(min(r2, r4), min(r5, min(r6, r8)));
	vec3 rgb_max_c = max(max(r2, r4), max(r5, max(r6, r8)));
	vec3 rgb_min = mix(rgb_min_3, 0.5f * (rgb_min_3 + rgb_min_c), motion_t);
	vec3 rgb_max = mix(rgb_max_3, 0.5f * (rgb_max_3 + rgb_max_c), motion_t);
	out_nbr_max_tm = max3(rgb_max_3);

	vec3 s1 = rgb_to_ycocg(r1);
	vec3 s2 = rgb_to_ycocg(r2);
	vec3 s3 = rgb_to_ycocg(r3);
	vec3 s4 = rgb_to_ycocg(r4);
	vec3 s5 = rgb_to_ycocg(r5);
	vec3 s6 = rgb_to_ycocg(r6);
	vec3 s7 = rgb_to_ycocg(r7);
	vec3 s8 = rgb_to_ycocg(r8);
	vec3 s9 = rgb_to_ycocg(r9);

	vec3 avg_3 = (s1 + s2 + s3 + s4 + s5 + s6 + s7 + s8 + s9) / 9.0f;
	vec3 avg2_3 = ((s1 * s1) + (s2 * s2) + (s3 * s3) + (s4 * s4) + (s5 * s5) + (s6 * s6) + (s7 * s7) + (s8 * s8) + (s9 * s9)) / 9.0f;
	vec3 min_3 = min(min(min(s1, s2), min(s3, s4)), min(min(s5, s6), min(min(s7, s8), s9)));
	vec3 max_3 = max(max(max(s1, s2), max(s3, s4)), max(max(s5, s6), max(max(s7, s8), s9)));
	out_luma_span = max(max_3.x / (1.0f + max(max_3.x, 0.0f)) - min_3.x / (1.0f + max(min_3.x, 0.0f)), 0.0f);

	vec3 avg_c = (s2 + s4 + s5 + s6 + s8) * 0.2f;
	vec3 avg2_c = (s2 * s2 + s4 * s4 + s5 * s5 + s6 * s6 + s8 * s8) * 0.2f;
	vec3 min_c = min(min(s2, s4), min(s5, min(s6, s8)));
	vec3 max_c = max(max(s2, s4), max(s5, max(s6, s8)));

	vec3 color_avg = mix(avg_3, 0.5f * (avg_3 + avg_c), motion_t);
	vec3 color_avg2 = mix(avg2_3, 0.5f * (avg2_3 + avg2_c), motion_t);
	vec3 min_box = mix(min_3, 0.5f * (min_3 + min_c), motion_t);
	vec3 max_box = mix(max_3, 0.5f * (max_3 + max_c), motion_t);

	float box_size = mix(params.variance_dynamic, 1.0f, motion_t);
	vec3 dev = sqrt(max(color_avg2 - (color_avg * color_avg), vec3(0.0f))) * box_size;
	vec3 p_center = clamp(color_avg, min_box, max_box);
	vec3 color_min = min(min(clamp(p_center - dev, min_box, max_box), p_center), s5);
	vec3 color_max = max(max(clamp(p_center + dev, min_box, max_box), p_center), s5);

	vec3 history_ycocg = rgb_to_ycocg(color_history);
	vec3 clipped_ycocg = clip_aabb(color_min, color_max, p_center, history_ycocg);
	return clamp(ycocg_to_rgb(clipped_ycocg), rgb_min, min(rgb_max, vec3(TAA_TONEMAP_LIMIT)));
}

/*------------------------------------------------------------------------------
									TAA
------------------------------------------------------------------------------*/

const vec3 lumCoeff = vec3(0.299f, 0.587f, 0.114f);

float luminance(vec3 color) {
	return max(dot(color, lumCoeff), 0.0001f);
}

// This is "velocity disocclusion" as described by https://www.elopezr.com/temporal-aa-and-the-quest-for-the-holy-trail/.
// We use texel space, so our scale and threshold differ.
float get_factor_disocclusion(vec2 uv_reprojected, vec2 velocity, out vec2 out_velocity_previous) {
	ivec2 prev_coord = clamp(ivec2(uv_reprojected * params.resolution), ivec2(0), ivec2(params.resolution) - ivec2(1));
	vec2 velocity_previous = imageLoad(last_velocity_buffer, prev_coord).xy;
	out_velocity_previous = velocity_previous;
	vec2 velocity_texels = velocity * params.resolution;
	vec2 prev_velocity_texels = velocity_previous * params.resolution;
	float disocclusion = length(prev_velocity_texels - velocity_texels) - params.disocclusion_threshold;
	return clamp(disocclusion * DISOCCLUSION_SCALE, 0.0, 1.0);
}

vec3 temporal_antialiasing(ivec2 pos_group_origin, ivec2 pos_group, ivec2 pos_screen, vec2 uv, sampler2D tex_history) {
	// lestoroer#fix: Reproject using properly aligned 3x3 closest-depth velocity (reverse-Z max depth) so foreground
	// silhouettes and prefiltered LED strips overhanging depth edges do not smear onto background walls during scroll.
	vec2 velocity_self = imageLoad(velocity_buffer, pos_screen).xy;
	vec2 velocity_closest = vec2(0.0);
	float closest_depth; // lestoroer#fix
	get_closest_pixel_velocity_3x3(pos_group, pos_group_origin, velocity_closest, closest_depth);

	vec2 uv_reprojected = uv + velocity_closest;
	vec3 color_input = load_color(pos_group);
	float subpixel_blur = 0.0f;
	vec3 color_history = sample_catmull_rom_12(tex_history, uv_reprojected, params.resolution, subpixel_blur);

	float vel_px = length(velocity_closest * params.resolution);
	float self_vel_px = length(velocity_self * params.resolution);
	float motion_t = smoothstep(0.25f, 3.0f, vel_px);
	float factor_screen = any(lessThan(uv_reprojected, vec2(0.0))) || any(greaterThan(uv_reprojected, vec2(1.0))) ? 1.0 : 0.0;
	vec2 velocity_previous = vec2(0.0);
	float factor_disocclusion = get_factor_disocclusion(uv_reprojected, velocity_closest, velocity_previous);
	float prev_vel_px = length(velocity_previous * params.resolution);
	// Static floor/desk pixel newly uncovered by a moving object: force hard clip and fast convergence (zero trail).
	float object_uncovered = smoothstep(0.35f, 1.5f, prev_vel_px) * (1.0f - smoothstep(0.15f, 0.75f, self_vel_px));
#ifdef USE_REFLECTION_HIT
	// lestoroer#gi: Mirror velocity misses motion of the reflected object.
	if (texelFetch(reflection_hit, pos_screen, 0).g < 0.0) {
		object_uncovered = 1.0;
	}
#endif
	float reset_factor = clamp(factor_screen + factor_disocclusion, 0.0, 1.0);

	float luma_span = 0.0f;
	float nbr_max_tm = 0.0f;
	vec3 clipped_history = clip_history_3x3(pos_group, color_history, motion_t, luma_span, nbr_max_tm);
	// lestoroer#fix: On HDR emissive neighborhoods (>~1.25 HDR, tm > 0.625), switch to full clip and
	// subpixel-phase-adaptive blend as soon as subpixel motion begins so thin LED diodes/strips neither
	// bloat nor lose bloom energy on slow or fast camera rotation.
	float hdr_nbr = smoothstep(0.62f, 0.92f, nbr_max_tm);
	// lestoroer#fix: An occluder moving for the first time has no previous velocity.
	// Reject its history only when the entire 3x3 footprint now lies behind it.
	if (hdr_nbr > 0.0f && max(self_vel_px, vel_px) < 0.05f && closest_depth > 0.0f) {
		float previous_depth = -texelFetch(tex_history, pos_screen, 0).a;
		if (previous_depth > closest_depth * 1.002f) {
			return tonemap_taa_inverse(color_input);
		}
	}
	float hdr_motion_t = smoothstep(0.05f, 0.75f, vel_px);
	float hdr_active = hdr_nbr * hdr_motion_t;
	// Hard clip during camera/object motion or disocclusion (no trailing smears); in stillness use
	// contrast-adaptive soft clip so static micro-geometry and dark night scenes stay calm.
	float still_clip = mix(0.60f, 0.20f, smoothstep(0.03f, 0.14f, luma_span));
	float clip_strength = mix(still_clip, 1.0f, max(max(max(motion_t, hdr_active), reset_factor), object_uncovered));
	color_history = mix(color_history, clipped_history, clip_strength);

	float hdr_blend = mix(0.35f, 0.78f, subpixel_blur);
	float base_blend = mix(RPC_16, 0.125f, motion_t);
	float blend_factor = clamp(mix(base_blend, max(base_blend, hdr_blend), hdr_active) + reset_factor + 0.35f * object_uncovered, 0.0, 1.0);

	// lestoroer#fix: Apply anti-flicker only on static, non-disoccluded, non-emissive pixels
	// so moving objects converge immediately with zero trail and bright emissives never pump on scroll.
	float hdr_emissive = smoothstep(0.95f, 1.15f, max(max3(color_input), max3(color_history)));
	float lum_color = luminance(color_input) / TAA_TONEMAP_KNEE;
	float lum_history = luminance(color_history) / TAA_TONEMAP_KNEE;
	float diff = abs(lum_color - lum_history) / max(max(lum_color, lum_history), 0.1f);
	float stability = clamp(1.0f - diff, 0.0f, 1.0f);
	float anti_flicker = mix(0.25f, 1.0f, stability * stability);
	float still_mask = (1.0f - max(motion_t, hdr_active)) * (1.0f - reset_factor) * (1.0f - object_uncovered) * (1.0f - hdr_emissive);
	blend_factor *= mix(1.0f, anti_flicker, still_mask);

	vec3 color_resolved = mix(color_history, color_input, blend_factor);
	return tonemap_taa_inverse(color_resolved);
}

void main() {
	populate_group_shared_memory(gl_WorkGroupID.xy, gl_LocalInvocationIndex);

	// Out of bounds check
	if (any(greaterThanEqual(vec2(gl_GlobalInvocationID.xy), params.resolution))) {
		return;
	}

	const ivec2 pos_group = ivec2(gl_LocalInvocationID.xy);
	const ivec2 pos_group_origin = ivec2(gl_WorkGroupID.xy) * kGroupSize;
	const ivec2 pos_screen = ivec2(gl_GlobalInvocationID.xy);
	const vec2 uv = (vec2(gl_GlobalInvocationID.xy) + 0.5f) / params.resolution;

	vec3 result = temporal_antialiasing(pos_group_origin, pos_group, pos_screen, uv, history_buffer);
	// lestoroer#fix: Negative reverse-Z distinguishes history from the initial color copy.
	imageStore(output_buffer, pos_screen, vec4(result, -load_depth(pos_group)));
}
