// lestoroer#gi
#include "surface_cache_changes.h"

#include "core/templates/sort_array.h"

#include <cstring>

namespace SurfaceCache {

namespace {

struct AreaCenterLess {
	int axis = 0;
	bool operator()(const AABB &p_a, const AABB &p_b) const {
		return p_a.position[axis] * 2 + p_a.size[axis] < p_b.position[axis] * 2 + p_b.size[axis];
	}
};

void append_tree(AABB *p_areas, uint32_t p_count, real_t p_margin, uint32_t p_tree_start, LocalVector<float> &r_data) {
	AABB bounds = p_areas[0];
	AABB centers(p_areas[0].get_center(), Vector3());
	for (uint32_t i = 1; i < p_count; ++i) {
		bounds.merge_with(p_areas[i]);
		centers.expand_to(p_areas[i].get_center());
	}
	bounds.grow_by(p_margin);
	const Vector3 end = bounds.get_end();
	const uint32_t node = r_data.size();
	for (float value : { float(bounds.position.x), float(bounds.position.y), float(bounds.position.z), 0.0f, float(end.x), float(end.y), float(end.z), p_count == 1 ? 1.0f : 0.0f }) {
		r_data.push_back(value);
	}
	if (p_count > 1) {
		SortArray<AABB, AreaCenterLess> sorter;
		sorter.compare.axis = centers.get_longest_axis_index();
		sorter.nth_element(0, p_count, p_count / 2, p_areas);
		append_tree(p_areas, p_count / 2, p_margin, p_tree_start, r_data);
		append_tree(p_areas + p_count / 2, p_count - p_count / 2, p_margin, p_tree_start, r_data);
	}
	r_data[node + 3] = float((r_data.size() - p_tree_start) / (ChangeTracker::NODE_BYTES / 4));
}

} // namespace

void ChangeTracker::configure(double p_seconds, double p_margin) {
	keep_seconds = p_seconds;
	margin = p_margin;
}

void ChangeTracker::note(RID p_source, const AABB &p_bounds) {
	pending.push_back({ p_source, p_bounds });
}

bool ChangeTracker::build(double p_world_seconds, int64_t p_resolve_count, LocalVector<float> &r_data, uint32_t &r_bytes) {
	if (p_resolve_count != last_resolve_count) {
		awaiting.clear();
		last_resolve_count = p_resolve_count;
	}
	for (const Pair<RID, AABB> &change : pending) {
		if (AABB *existing = awaiting.getptr(change.first)) {
			existing->merge_with(change.second);
		} else {
			awaiting.insert(change.first, change.second);
		}
		LocalVector<Entry> &list = remembered[change.first];
		if (!list.is_empty() && list[list.size() - 1].seconds == p_world_seconds) {
			list[list.size() - 1].bounds.merge_with(change.second);
		} else {
			list.push_back({ change.second, p_world_seconds });
		}
	}
	pending.clear();

	LocalVector<AABB> awaiting_areas, remembered_areas;
	for (const KeyValue<RID, AABB> &entry : awaiting) {
		awaiting_areas.push_back(entry.value);
	}
	LocalVector<RID> forgotten;
	for (KeyValue<RID, LocalVector<Entry>> &entry : remembered) {
		LocalVector<Entry> &list = entry.value;
		uint32_t expired = 0;
		while (expired < list.size() && p_world_seconds - list[expired].seconds >= keep_seconds) {
			++expired;
		}
		for (uint32_t i = expired; i < list.size(); ++i) {
			list[i - expired] = list[i];
		}
		list.resize(list.size() - expired);
		if (list.is_empty()) {
			forgotten.push_back(entry.key);
			continue;
		}
		AABB bounds = list[0].bounds;
		for (uint32_t i = 1; i < list.size(); ++i) {
			bounds.merge_with(list[i].bounds);
		}
		remembered_areas.push_back(bounds);
	}
	for (RID source : forgotten) {
		remembered.erase(source);
	}

	const uint32_t counts[] = {
		awaiting_areas.is_empty() ? 0u : awaiting_areas.size() * 2 - 1,
		remembered_areas.is_empty() ? 0u : remembered_areas.size() * 2 - 1,
		0u,
		0u
	};
	const uint32_t nodes = counts[0] + counts[1];
	if (nodes == 0 && node_count == 0) {
		return false;
	}

	r_data.clear();
	r_data.resize(HEADER_BYTES / 4);
	const float margin_header[] = { float(margin), 0.0f, 0.0f, 0.0f };
	memcpy(r_data.ptr(), counts, sizeof(counts));
	memcpy(r_data.ptr() + 4, margin_header, sizeof(margin_header));
	for (LocalVector<AABB> *areas : { &awaiting_areas, &remembered_areas }) {
		if (!areas->is_empty()) {
			append_tree(areas->ptr(), areas->size(), margin, r_data.size(), r_data);
		}
	}
	node_count = nodes;
	byte_size = HEADER_BYTES + nodes * NODE_BYTES;
	r_bytes = byte_size;
	return true;
}

} // namespace SurfaceCache
