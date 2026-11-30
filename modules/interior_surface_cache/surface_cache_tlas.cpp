// lestoroer#gi
#include "surface_cache_tlas.h"

#include "core/math/math_funcs.h"

namespace SurfaceCache {

RID AccelerationWorld::create_blas(RD *p_device, const LocalVector<SurfaceDesc> &p_surfaces, bool p_build, double &r_blas_ms, int64_t &r_blas_builds) {
	ScopeTimer timer(r_blas_ms);
	r_blas_builds += int(p_build);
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
	RID blas = p_device->blas_create(descriptions, RD::ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT | RD::ACCELERATION_STRUCTURE_ALLOW_DATA_ACCESS_BIT);
	if (!blas.is_valid()) {
		return RID();
	}
	if (p_build && p_device->blas_build(blas, false) != OK) {
		p_device->free_rid(blas);
		return RID();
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
}

void AccelerationWorld::write_instance(int p_index, const InstanceDesc &p_desc) {
	RD::AccelerationStructureInstance &instance = instances[p_index];
	instance.blas = p_desc.blas;
	instance.id = p_desc.first_surface;
	instance.transform = p_desc.transform;
	instance.flags = RD::ACCELERATION_STRUCTURE_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT |
			(p_desc.opaque ? RD::ACCELERATION_STRUCTURE_INSTANCE_FORCE_OPAQUE_BIT : RD::ACCELERATION_STRUCTURE_INSTANCE_FORCE_NO_OPAQUE_BIT);
}

bool AccelerationWorld::rebuild(RD *p_device, InstanceResolver p_resolve, const void *p_ctx, double &r_tlas_ms, int64_t &r_tlas_builds) {
	++r_tlas_builds;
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
	}
	for (const KeyValue<RID, bool> &entry : pending_update) {
		const int *found = owner_indices.getptr(entry.key);
		if (!found) {
			continue;
		}
		InstanceDesc desc;
		if (p_resolve(p_ctx, entry.key, desc)) {
			write_instance(*found, desc);
		}
	}
	pending_add.clear();
	pending_update.clear();

	if (int(instances.size()) > capacity) {
		if (tlas.is_valid()) {
			p_device->free_rid(tlas);
		}
		capacity = Math::nearest_power_of_2_templated(instances.size());
		tlas = p_device->tlas_create(capacity, RD::ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT);
	}
	const bool ok = tlas.is_valid() && p_device->tlas_build(tlas, instances) == OK;
	r_tlas_ms += milliseconds(start);
	return ok;
}

void AccelerationWorld::clear(RD *p_device) {
	if (p_device && tlas.is_valid()) {
		p_device->free_rid(tlas);
	}
	tlas = RID();
	capacity = 0;
	instances.clear();
	owners.clear();
	owner_indices.clear();
	pending_add.clear();
	pending_update.clear();
}

} // namespace SurfaceCache
