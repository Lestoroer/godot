// lestoroer#gi
#include "surface_cache_moved.h"

#include "core/math/math_funcs.h"
#include "core/math/quaternion.h"
#include "core/math/vector3i.h"
#include "core/templates/hash_map.h"
#include "core/templates/hashfuncs.h"

#include <cmath>
#include <cstring>

namespace SurfaceCache {

namespace {

struct ShiftKey {
	int32_t x = 0, y = 0, z = 0;
	bool operator==(const ShiftKey &p_other) const {
		return x == p_other.x && y == p_other.y && z == p_other.z;
	}
};

struct ShiftKeyHasher {
	static _FORCE_INLINE_ uint32_t hash(const ShiftKey &p_k) {
		uint32_t h = hash_murmur3_one_32(uint32_t(p_k.x));
		h = hash_murmur3_one_32(uint32_t(p_k.y), h);
		h = hash_murmur3_one_32(uint32_t(p_k.z), h);
		return hash_fmix32(h);
	}
};

struct MotionKey {
	ShiftKey s, bx, by, bz;
	bool operator==(const MotionKey &p_other) const {
		return s == p_other.s && bx == p_other.bx && by == p_other.by && bz == p_other.bz;
	}
};

struct MotionKeyHasher {
	static _FORCE_INLINE_ uint32_t hash(const MotionKey &p_k) {
		uint32_t h = ShiftKeyHasher::hash(p_k.s);
		h = hash_murmur3_one_32(ShiftKeyHasher::hash(p_k.bx), h);
		h = hash_murmur3_one_32(ShiftKeyHasher::hash(p_k.by), h);
		h = hash_murmur3_one_32(ShiftKeyHasher::hash(p_k.bz), h);
		return hash_fmix32(h);
	}
};

_FORCE_INLINE_ ShiftKey quantize_vec(const Vector3 &p_v, double p_inv_step) {
	return {
		int32_t(Math::round(double(p_v.x) * p_inv_step)),
		int32_t(Math::round(double(p_v.y) * p_inv_step)),
		int32_t(Math::round(double(p_v.z) * p_inv_step)),
	};
}

struct BvhNode {
	Vector3 lo;
	uint32_t skip = 0;
	Vector3 hi;
	int32_t leaf = -1;
};

void build_moved_bvh(uint32_t *p_indices, uint32_t p_start, uint32_t p_end, const LocalVector<AABB> &p_aabbs, const LocalVector<Vector3> &p_centers, LocalVector<BvhNode> &r_nodes) {
	if (p_end - p_start == 1) {
		const uint32_t idx = p_indices[p_start];
		const uint32_t next = r_nodes.size() + 1;
		r_nodes.push_back({ p_aabbs[idx].position, next, p_aabbs[idx].get_end(), int32_t(idx) });
		return;
	}
	AABB merged = p_aabbs[p_indices[p_start]];
	Vector3 cmin = p_centers[p_indices[p_start]];
	Vector3 cmax = cmin;
	for (uint32_t i = p_start + 1; i < p_end; ++i) {
		const uint32_t idx = p_indices[i];
		merged.merge_with(p_aabbs[idx]);
		const Vector3 &c = p_centers[idx];
		cmin = cmin.min(c);
		cmax = cmax.max(c);
	}
	const Vector3 span = cmax - cmin;
	int axis = 0;
	if (span.y > span.x && span.y >= span.z) {
		axis = 1;
	} else if (span.z > span.x && span.z > span.y) {
		axis = 2;
	}
	const real_t mid_val = real_t(0.5) * (cmin[axis] + cmax[axis]);
	uint32_t split = p_start;
	for (uint32_t j = p_start; j < p_end; ++j) {
		if (p_centers[p_indices[j]][axis] < mid_val) {
			SWAP(p_indices[split], p_indices[j]);
			++split;
		}
	}
	if (split == p_start || split == p_end) {
		split = (p_start + p_end) >> 1;
	}
	const uint32_t node_idx = r_nodes.size();
	r_nodes.push_back({ merged.position, 0, merged.get_end(), -1 });
	build_moved_bvh(p_indices, p_start, split, p_aabbs, p_centers, r_nodes);
	build_moved_bvh(p_indices, split, p_end, p_aabbs, p_centers, r_nodes);
	r_nodes[node_idx].skip = r_nodes.size();
}

_FORCE_INLINE_ void store_projection(float r_dst[16], const Projection &p_proj) {
	for (int c = 0; c < 4; ++c) {
		r_dst[c * 4 + 0] = float(p_proj.columns[c].x);
		r_dst[c * 4 + 1] = float(p_proj.columns[c].y);
		r_dst[c * 4 + 2] = float(p_proj.columns[c].z);
		r_dst[c * 4 + 3] = float(p_proj.columns[c].w);
	}
}

} // namespace

void MovedGroupsBuilder::build(LocalVector<uint8_t> &r_bytes, uint32_t &r_group_count, uint32_t &r_node_count) {
	if (items.is_empty()) {
		r_group_count = 0;
		r_node_count = 0;
		r_bytes.resize(HEADER_BYTES);
		memset(r_bytes.ptr(), 0, HEADER_BYTES);
		last_byte_size = HEADER_BYTES;
		return;
	}

	LocalVector<Group> pool;
	pool.reserve(items.size());
	uint32_t alive_count = 0;
	HashMap<ShiftKey, LocalVector<uint32_t>, ShiftKeyHasher> by_shift;
	HashMap<MotionKey, LocalVector<uint32_t>, MotionKeyHasher> by_motion;
	const double inv_step = 1.0 / MOTION_KEY_STEP;
	const Basis identity_basis;

	for (const MoveItem &move : items) {
		const Transform3D back = move.from * move.to.affine_inverse();
		const Basis &basis = back.basis;
		const bool is_shift = basis.is_equal_approx(identity_basis);
		const ShiftKey shift_key = quantize_vec(back.origin, inv_step);

		LocalVector<uint32_t> *bucket = nullptr;
		MotionKey motion_key;
		if (is_shift) {
			bucket = by_shift.getptr(shift_key);
		} else {
			motion_key = {
				shift_key,
				quantize_vec(basis.get_column(0), inv_step),
				quantize_vec(basis.get_column(1), inv_step),
				quantize_vec(basis.get_column(2), inv_step),
			};
			bucket = by_motion.getptr(motion_key);
		}

		AABB probe_box = move.bounds.grow(MOTION_MERGE_GAP);
		int32_t target = -1;
		if (bucket) {
			uint32_t i = 0;
			while (i < bucket->size()) {
				const uint32_t cand_idx = (*bucket)[i];
				Group &cand = pool[cand_idx];
				if (cand.bounds.intersects(probe_box)) {
					if (target < 0) {
						cand.bounds.merge_with(move.bounds);
						probe_box = cand.bounds.grow(MOTION_MERGE_GAP);
						target = int32_t(cand_idx);
						++i;
					} else {
						pool[uint32_t(target)].bounds.merge_with(cand.bounds);
						probe_box = pool[uint32_t(target)].bounds.grow(MOTION_MERGE_GAP);
						cand.alive = false;
						--alive_count;
						bucket->remove_at(i);
					}
				} else {
					++i;
				}
			}
		}

		if (target < 0 && alive_count < MAX_GROUPS) {
			const uint32_t new_idx = pool.size();
			pool.push_back({ back, move.bounds, true });
			++alive_count;
			if (!bucket) {
				if (is_shift) {
					bucket = &by_shift[shift_key];
				} else {
					bucket = &by_motion[motion_key];
				}
			}
			bucket->push_back(new_idx);
		}
	}

	LocalVector<uint32_t> active;
	active.reserve(alive_count);
	for (uint32_t i = 0; i < pool.size(); ++i) {
		if (pool[i].alive) {
			active.push_back(i);
		}
	}
	const uint32_t count = MIN(active.size(), MAX_GROUPS);
	if (count == 0) {
		r_group_count = 0;
		r_node_count = 0;
		r_bytes.resize(HEADER_BYTES);
		memset(r_bytes.ptr(), 0, HEADER_BYTES);
		last_byte_size = HEADER_BYTES;
		return;
	}

	LocalVector<AABB> aabbs;
	LocalVector<Vector3> centers;
	aabbs.resize(count);
	centers.resize(count);
	for (uint32_t i = 0; i < count; ++i) {
		const AABB grown = pool[active[i]].bounds.grow(real_t(0.01));
		aabbs[i] = grown;
		centers[i] = grown.get_center();
	}

	LocalVector<BvhNode> nodes;
	nodes.reserve(count * 2);
	if (count <= 4) {
		for (uint32_t i = 0; i < count; ++i) {
			nodes.push_back({ aabbs[i].position, i + 1, aabbs[i].get_end(), int32_t(i) });
		}
	} else {
		LocalVector<uint32_t> indices;
		indices.resize(count);
		for (uint32_t i = 0; i < count; ++i) {
			indices[i] = i;
		}
		build_moved_bvh(indices.ptr(), 0, count, aabbs, centers, nodes);
	}

	const uint32_t node_count = nodes.size();
	const uint32_t group_vec4_offset = node_count * 2u;
	const uint32_t byte_size = HEADER_BYTES + group_vec4_offset * 16u + count * STRIDE_BYTES;
	r_bytes.resize(byte_size);
	uint8_t *dst = r_bytes.ptr();

	const uint32_t header[4] = { count, node_count, group_vec4_offset, 0u };
	memcpy(dst, header, sizeof(header));

	for (uint32_t n = 0; n < node_count; ++n) {
		const BvhNode &nd = nodes[n];
		uint8_t *p = dst + HEADER_BYTES + n * NODE_BYTES;
		const float lo[3] = { float(nd.lo.x), float(nd.lo.y), float(nd.lo.z) };
		const float hi[3] = { float(nd.hi.x), float(nd.hi.y), float(nd.hi.z) };
		memcpy(p + 0, lo, 12);
		memcpy(p + 12, &nd.skip, 4);
		memcpy(p + 16, hi, 12);
		memcpy(p + 28, &nd.leaf, 4);
	}

	const uint32_t groups_base = HEADER_BYTES + group_vec4_offset * 16u;
	for (uint32_t g = 0; g < count; ++g) {
		const Group &grp = pool[active[g]];
		const AABB &b = aabbs[g];
		const Vector3 end = b.get_end();
		const Transform3D &back = grp.back;
		const Basis &basis = back.basis;
		float rotated = 0.0f;
		if (!basis.is_equal_approx(identity_basis)) {
			rotated = basis.orthonormalized().get_rotation_quaternion().get_angle() > (Math::PI / 90.0) ? 1.0f : 0.0f;
		}
		const Vector3 bx = basis.get_column(0);
		const Vector3 by = basis.get_column(1);
		const Vector3 bz = basis.get_column(2);
		const float rec[20] = {
			float(b.position.x), float(b.position.y), float(b.position.z), rotated,
			float(end.x), float(end.y), float(end.z), 0.0f,
			float(bx.x), float(by.x), float(bz.x), float(back.origin.x),
			float(bx.y), float(by.y), float(bz.y), float(back.origin.y),
			float(bx.z), float(by.z), float(bz.z), float(back.origin.z),
		};
		memcpy(dst + groups_base + g * STRIDE_BYTES, rec, sizeof(rec));
	}

	r_group_count = count;
	r_node_count = node_count;
	last_byte_size = byte_size;
}

Dictionary MovedGroupsBuilder::pack_from_dictionaries(const TypedArray<Dictionary> &p_moves) {
	MovedGroupsBuilder builder;
	builder.items.reserve(p_moves.size());
	for (int i = 0; i < p_moves.size(); ++i) {
		Dictionary d = p_moves[i];
		builder.add(d["from"], d["to"], d["bounds"]);
	}
	LocalVector<uint8_t> raw;
	uint32_t groups = 0, nodes = 0;
	builder.build(raw, groups, nodes);
	PackedByteArray bytes;
	bytes.resize(raw.size());
	if (!raw.is_empty()) {
		memcpy(bytes.ptrw(), raw.ptr(), raw.size());
	}
	Dictionary out;
	out["bytes"] = bytes;
	out["size"] = int(raw.size());
	out["groups"] = int(groups);
	out["nodes"] = int(nodes);
	return out;
}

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
		const PackedInt32Array &p_profile_ints) {
	ERR_FAIL_COND_V(p_profile_floats.size() < 15 || p_profile_ints.size() < 11, PackedByteArray());
	const float *pf = p_profile_floats.ptr();
	const int32_t *pi = p_profile_ints.ptr();

	const Projection inverse_projection = p_projection.inverse();
	const Projection camera_matrix(p_camera);
	const Projection inv_view_proj = camera_matrix * inverse_projection;
	const Projection prev_inv_view_proj = p_prev_view_proj.inverse();
	const double delta = p_time.x > 0.0f ? double(p_time.x) : (1.0 / 60.0);

	GatherViewParams out = {};
	store_projection(out.camera, camera_matrix);
	store_projection(out.previous_view_projection, p_prev_view_proj);
	out.size_frame_samples[0] = uint32_t(p_size_frame_div.x);
	out.size_frame_samples[1] = uint32_t(p_size_frame_div.y);
	out.size_frame_samples[2] = uint32_t(p_size_frame_div.z);
	out.size_frame_samples[3] = uint32_t(p_size_frame_div.w);
	out.sky[0] = pf[0];
	out.sky[1] = pf[1];
	out.sky[2] = pf[2];
	out.sky[3] = float(inverse_projection.columns[1].y);
	out.light_history[0] = uint32_t(p_counts_moved.x);
	out.light_history[1] = uint32_t(p_size_frame_div.z > 0 ? 1 : 0);
	out.light_history[2] = uint32_t(pi[0]);
	out.light_history[3] = uint32_t(pi[1]);
	out.temporal[0] = uint32_t(pi[2]);
	out.temporal[1] = uint32_t(pi[3]);
	out.temporal[2] = uint32_t(pi[4]);
	out.temporal[3] = uint32_t(p_state_flags.y);
	out.probe_settings[0] = uint32_t(pi[5]);
	out.probe_settings[1] = uint32_t(p_counts_moved.y);
	out.reflection_roughness[0] = pf[4];
	out.reflection_roughness[1] = p_state_flags.z ? 1.0f : 0.0f;
	out.probe_grid[0] = uint32_t(p_probe_grid.x);
	out.probe_grid[1] = uint32_t(p_probe_grid.y);
	out.probe_grid[2] = uint32_t(p_probe_grid.z);
	out.probe_grid[3] = uint32_t(p_probe_grid.w);
	out.world_settling = uint32_t(p_state_flags.x);
	out.importance_sample_near_panels = uint32_t(pi[6]);
	out.multisample_contact_relief = uint32_t(pi[7]);
	out.sky_ground_share = pf[3];
	store_projection(out.inverse_view_projection, inv_view_proj);
	store_projection(out.previous_inverse_view_projection, prev_inv_view_proj);
	out.moved_count[0] = uint32_t(p_counts_moved.z);
	out.moved_count[1] = uint32_t(p_counts_moved.w);
	out.moved_count[2] = 0u;
	out.moved_count[3] = 0u;
	out.temporal_settings[0] = pf[5];
	out.temporal_settings[1] = float(1.0 - std::exp(-delta / 0.2));
	out.temporal_settings[2] = float(1.0 - std::exp(-delta / 0.021));
	out.temporal_settings[3] = float(1.0 - std::exp(-delta / 0.016));
	out.time[0] = float(delta);
	out.time[1] = float(p_time.y);
	out.time[2] = float(p_time.z);
	out.time[3] = float(p_time.w);
	out.history_limits[0] = pf[6];
	out.history_limits[1] = pf[7];
	out.history_limits[2] = pf[8];
	out.history_limits[3] = 0.0f;
	out.history_rules[0] = pf[9];
	out.history_rules[1] = pf[10];
	out.history_rules[2] = pf[11];
	out.history_rules[3] = pf[12];
	out.reflection_limits[0] = pf[13];
	out.reflection_limits[1] = pf[14];
	out.reflection_limits[2] = 0.0f;
	out.reflection_limits[3] = 0.0f;
	out.debug[0] = uint32_t(pi[8]);
	out.debug[1] = uint32_t(pi[9]);
	out.debug[2] = uint32_t(pi[10]);
	out.debug[3] = uint32_t(p_state_flags.w);
	out.prev_camera_pos[0] = float(p_prev_camera_pos.x);
	out.prev_camera_pos[1] = float(p_prev_camera_pos.y);
	out.prev_camera_pos[2] = float(p_prev_camera_pos.z);
	out.prev_camera_pos[3] = 0.0f;

	PackedByteArray result;
	result.resize(sizeof(GatherViewParams));
	memcpy(result.ptrw(), &out, sizeof(GatherViewParams));
	return result;
}

} // namespace SurfaceCache
