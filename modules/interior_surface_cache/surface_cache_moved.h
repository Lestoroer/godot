// lestoroer#gi
#pragma once

#include "core/math/aabb.h"
#include "core/math/transform_3d.h"
#include "core/math/vector3.h"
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

} // namespace SurfaceCache
