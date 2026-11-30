// lestoroer#gi
#pragma once

#include "core/math/aabb.h"
#include "core/math/projection.h"
#include "core/math/transform_3d.h"
#include "core/math/vector3.h"
#include "core/math/vector4.h"
#include "core/math/vector4i.h"
#include "core/templates/local_vector.h"
#include "core/variant/dictionary.h"
#include "core/variant/typed_array.h"

namespace SurfaceCache {

class MovedGroupsBuilder {
public:
	static constexpr uint32_t INITIAL_GROUPS = 64;
	static constexpr uint32_t MAX_GROUPS = 4096;
	static constexpr uint32_t HEADER_BYTES = 16;
	static constexpr uint32_t NODE_BYTES = 32;
	static constexpr uint32_t STRIDE_VEC4 = 5;
	static constexpr uint32_t STRIDE_BYTES = STRIDE_VEC4 * 16;
	static constexpr double MOTION_KEY_STEP = 5e-5;
	static constexpr real_t MOTION_MERGE_GAP = 0.05;

	struct MoveItem {
		Transform3D from;
		Transform3D to;
		AABB bounds;
	};

	struct Group {
		Transform3D back;
		AABB bounds;
		bool alive = true;
	};

private:
	LocalVector<MoveItem> items;
	uint32_t last_byte_size = HEADER_BYTES;

public:
	static constexpr uint32_t bytes_for_capacity(uint32_t p_groups) {
		const uint32_t cap = p_groups > 0 ? p_groups : 1u;
		return HEADER_BYTES + (cap * 2u) * NODE_BYTES + cap * STRIDE_BYTES;
	}

	void clear() { items.clear(); }
	void add(const Transform3D &p_from, const Transform3D &p_to, const AABB &p_bounds) {
		items.push_back({ p_from, p_to, p_bounds });
	}
	bool is_empty() const { return items.is_empty(); }
	uint32_t required_bytes() const { return MAX(bytes_for_capacity(INITIAL_GROUPS), last_byte_size); }

	void build(LocalVector<uint8_t> &r_bytes, uint32_t &r_group_count, uint32_t &r_node_count);
	static Dictionary pack_from_dictionaries(const TypedArray<Dictionary> &p_moves);
};

// Точная бинарная раскладка struct GatherView (496 байт, std430) в cache_types.glsl.template.
// Соответствие полям проверяется автотестом surface_cache_contract_test.gd.
struct GatherViewParams {
	float camera[16];
	float previous_view_projection[16];
	uint32_t size_frame_samples[4];
	float sky[4];
	uint32_t light_history[4];
	uint32_t temporal[4];
	uint32_t probe_settings[2];
	float reflection_roughness[2];
	uint32_t probe_grid[4];
	uint32_t world_settling;
	uint32_t importance_sample_near_panels;
	uint32_t multisample_contact_relief;
	float sky_ground_share;
	float inverse_view_projection[16];
	float previous_inverse_view_projection[16];
	uint32_t moved_count[4];
	float temporal_settings[4];
	float time[4];
	float history_limits[4];
	float history_rules[4];
	float reflection_limits[4];
	uint32_t debug[4];
	float prev_camera_pos[4];
};
static_assert(sizeof(GatherViewParams) == 496, "GatherViewParams must match cache_types.glsl.template (496 bytes)");

PackedByteArray pack_gather_view(
		const Projection &p_projection,
		const Transform3D &p_camera,
		const Projection &p_prev_view_proj,
		const Vector3 &p_prev_camera_pos,
		const Vector4i &p_size_frame_div,
		const Vector4i &p_probe_grid,
		const Vector4i &p_counts_moved,
		const Vector4i &p_state_flags,
		const Vector4 &p_time,
		const PackedFloat32Array &p_profile_floats,
		const PackedInt32Array &p_profile_ints);

} // namespace SurfaceCache
