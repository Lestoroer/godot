// lestoroer#gi
#pragma once

#include "surface_cache_runtime.h"

#include "core/math/transform_3d.h"
#include "core/templates/hash_map.h"
#include "core/templates/local_vector.h"
#include "core/templates/rid.h"

namespace SurfaceCache {

// Изолированный слой BLAS/TLAS: граница для будущего программного пути RT и инкрементального refit.
class AccelerationWorld {
public:
	struct SurfaceDesc {
		RID vertex_buffer;
		RID index_buffer;
		uint32_t vertex_count = 0;
		uint32_t triangle_count = 0;
	};

	struct InstanceDesc {
		RID blas;
		uint32_t first_surface = 0;
		Transform3D transform;
		bool opaque = false;
		uint8_t mask = 0xFF;
	};

	typedef bool (*InstanceResolver)(const void *p_ctx, RID p_source, InstanceDesc &r_desc);

private:
	static constexpr uint32_t MAX_REFITS_BEFORE_REBUILD = 32;

	RID tlas;
	int capacity = 0;
	bool structure_dirty = true;
	uint32_t refit_count = 0;
	LocalVector<RD::AccelerationStructureInstance> instances;
	LocalVector<RID> owners;
	HashMap<RID, int> owner_indices;
	LocalVector<RID> pending_add;
	HashMap<RID, bool> pending_update;

	bool write_instance(int p_index, const InstanceDesc &p_desc);

public:
	static RID create_blas(RD *p_device, const LocalVector<SurfaceDesc> &p_surfaces, bool p_build, double &r_blas_ms, int64_t &r_blas_builds, bool p_dynamic = false);

	void queue_add(RID p_source);
	void queue_update(RID p_source);
	void remove(RID p_source);
	bool has_instance(RID p_source) const { return owner_indices.has(p_source); }
	bool has_pending_updates() const { return structure_dirty || !pending_add.is_empty() || !pending_update.is_empty(); }
	bool is_valid() const { return tlas.is_valid(); }
	RID get_tlas() const { return tlas; }
	bool rebuild(RD *p_device, InstanceResolver p_resolve, const void *p_ctx, double &r_tlas_ms, int64_t &r_tlas_builds, int64_t &r_tlas_refits);
	void clear(RD *p_device);
};

} // namespace SurfaceCache
