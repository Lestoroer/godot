// lestoroer#gi
#include "surface_cache_tlas.h"

#include "core/math/math_funcs.h"

namespace SurfaceCache {

RID AccelerationWorld::create_blas(RD *p_device, const LocalVector<SurfaceDesc> &p_surfaces, bool p_build, double &r_blas_ms, int64_t &r_blas_builds, bool p_dynamic) {
	ScopeTimer timer(r_blas_ms);
	LocalVector<RD::AccelerationStructureGeometry> descriptions;
	descriptions.reserve(p_surfaces.size());
	for (const SurfaceDesc &surface : p_surfaces) {
		RD::AccelerationStructureGeometry description;
		description.vertex_buffer = surface.vertex_buffer;
		description.vertex_stride = 12;
		description.vertex_count = surface.vertex_count;
		description.vertex_format = RD::DATA_FORMAT_R32G32B32_SFLOAT;
		description.index_buffer = surface.index_buffer;
		description.index_count = surface.triangle_count * 3;
		descriptions.push_back(description);
	}
	BitField<RD::AccelerationStructureFlagBits> flags = RD::ACCELERATION_STRUCTURE_ALLOW_DATA_ACCESS_BIT;
	if (p_dynamic) {
		flags.set_flag(RD::ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT);
		flags.set_flag(RD::ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT);
	} else {
		flags.set_flag(RD::ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT);
	}
	RID blas = p_device->blas_create(descriptions, flags);
	if (!blas.is_valid()) {
		return RID();
	}
	if (p_build) {
		if (p_device->blas_build(blas, false, false) != OK) {
			p_device->free_rid(blas);
			return RID();
		}
		++r_blas_builds;
	}
	return blas;
}

void AccelerationWorld::queue_add(RID p_source) {
	pending_add.push_back(p_source);
}

void AccelerationWorld::queue_update(RID p_source) {
	pending_update.insert(p_source, true);
}

void AccelerationWorld::remove(RID p_source) {
	pending_update.erase(p_source);
	const int *found = owner_indices.getptr(p_source);
	if (!found) {
		return;
	}
	const int index = *found;
	const int last = int(instances.size()) - 1;
	if (index != last) {
		instances[index] = instances[last];
		owners[index] = owners[last];
		owner_indices[owners[index]] = index;
	}
	instances.resize(last);
	owners.resize(last);
	owner_indices.erase(p_source);
	structure_dirty = true;
}

bool AccelerationWorld::write_instance(int p_index, const InstanceDesc &p_desc) {
	RD::AccelerationStructureInstance &instance = instances[p_index];
	const BitField<RD::AccelerationStructureInstanceFlagBits> new_flags = RD::ACCELERATION_STRUCTURE_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT |
			(p_desc.opaque ? RD::ACCELERATION_STRUCTURE_INSTANCE_FORCE_OPAQUE_BIT : RD::ACCELERATION_STRUCTURE_INSTANCE_FORCE_NO_OPAQUE_BIT);
	const bool layout_changed = instance.blas != p_desc.blas || instance.id != p_desc.first_surface || instance.flags != new_flags || instance.mask != p_desc.mask;
	instance.blas = p_desc.blas;
	instance.id = p_desc.first_surface;
	instance.mask = p_desc.mask;
	instance.transform = p_desc.transform;
	instance.flags = new_flags;
	return layout_changed;
}

bool AccelerationWorld::rebuild(RD *p_device, InstanceResolver p_resolve, const void *p_ctx, double &r_tlas_ms, int64_t &r_tlas_builds, int64_t &r_tlas_refits) {
	uint64_t start = OS::get_singleton()->get_ticks_usec();
	for (RID source : pending_add) {
		if (owner_indices.has(source)) {
			continue;
		}
		InstanceDesc desc;
		if (!p_resolve(p_ctx, source, desc)) {
			continue;
		}
		const int index = int(instances.size());
		instances.push_back(RD::AccelerationStructureInstance());
		owners.push_back(source);
		owner_indices.insert(source, index);
		write_instance(index, desc);
		structure_dirty = true;
	}
	for (const KeyValue<RID, bool> &entry : pending_update) {
		const int *found = owner_indices.getptr(entry.key);
		if (!found) {
			continue;
		}
		InstanceDesc desc;
		if (p_resolve(p_ctx, entry.key, desc)) {
			if (write_instance(*found, desc)) {
				structure_dirty = true;
			}
		}
	}
	pending_add.clear();
	pending_update.clear();

	if (int(instances.size()) > capacity) {
		if (tlas.is_valid()) {
			p_device->free_rid(tlas);
		}
		capacity = Math::nearest_power_of_2_templated(instances.size());
		tlas = p_device->tlas_create(capacity, RD::ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT | RD::ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT);
		structure_dirty = true;
	}
	const bool use_refit = !structure_dirty && tlas.is_valid() && !instances.is_empty() && refit_count < MAX_REFITS_BEFORE_REBUILD;
	const bool ok = tlas.is_valid() && p_device->tlas_build(tlas, instances, use_refit) == OK;
	if (ok) {
		if (use_refit) {
			++refit_count;
			++r_tlas_refits;
		} else {
			refit_count = 0;
			structure_dirty = false;
			++r_tlas_builds;
		}
	}
	r_tlas_ms += milliseconds(start);
	return ok;
}

void AccelerationWorld::clear(RD *p_device) {
	if (p_device && tlas.is_valid()) {
		p_device->free_rid(tlas);
	}
	tlas = RID();
	capacity = 0;
	structure_dirty = true;
	refit_count = 0;
	instances.clear();
	owners.clear();
	owner_indices.clear();
	pending_add.clear();
	pending_update.clear();
}

} // namespace SurfaceCache
