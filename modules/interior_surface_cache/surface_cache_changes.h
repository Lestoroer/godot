// lestoroer#gi
#pragma once

#include "core/math/aabb.h"
#include "core/templates/hash_map.h"
#include "core/templates/local_vector.h"
#include "core/templates/pair.h"
#include "core/templates/rid.h"

namespace SurfaceCache {

class ChangeTracker {
	struct Entry {
		AABB bounds;
		double seconds = 0.0;
	};

	LocalVector<Pair<RID, AABB>> pending;
	HashMap<RID, AABB> awaiting;
	HashMap<RID, LocalVector<Entry>> remembered;
	double keep_seconds = 0.0;
	double margin = 0.0;
	int64_t last_resolve_count = 0;
	uint32_t node_count = 0;
	uint32_t byte_size = 0;

public:
	static constexpr uint32_t HEADER_BYTES = 32;
	static constexpr uint32_t NODE_BYTES = 32;

	void configure(double p_seconds, double p_margin);
	void note(RID p_source, const AABB &p_bounds);
	bool has_pending() const { return !pending.is_empty(); }
	uint32_t required_bytes() const { return MAX(HEADER_BYTES, byte_size); }
	bool build(double p_world_seconds, int64_t p_resolve_count, LocalVector<float> &r_data, uint32_t &r_bytes);
};

} // namespace SurfaceCache
