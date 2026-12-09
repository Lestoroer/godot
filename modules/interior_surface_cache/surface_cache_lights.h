// lestoroer#gi
#pragma once

#include "core/math/transform_3d.h"
#include "core/templates/hash_map.h"
#include "core/templates/hash_set.h"
#include "core/templates/local_vector.h"
#include "core/templates/rid.h"
#include "core/variant/array.h"
#include "core/variant/typed_array.h"
#include "servers/rendering/rendering_server_types.h"

namespace SurfaceCache {

class LightStore {
public:
	static constexpr uint32_t LIGHT_BYTES = 64;
	static constexpr float LIGHT_EMITTER = 4.0f;
	static constexpr int MAX_EMITTERS = 64;

	struct Emitter {
		RID instance;
		int surface = 0;
		Transform3D rect;
	};

	typedef bool (*EmitterResolver)(const void *p_ctx, RID p_instance, int p_surface, Transform3D &r_transform, uint32_t &r_surface_index);

private:
	HashMap<RID, PackedByteArray> lights;
	HashMap<RID, PackedByteArray> flushed_directional;
	LocalVector<Emitter> emitters;
	HashSet<RID> emitter_instances;
	PackedByteArray emitter_records;
	int active_emitters = 0;
	TypedArray<PackedByteArray> pending_changes;
	bool dirty = true;
	bool sun_changed = false;
	bool sky_changed = false;

	PackedByteArray encode_light(const RenderingServerTypes::SurfaceCacheChange &p_light) const;
	void note_light_change(RID p_source, const PackedByteArray &p_previous, const PackedByteArray &p_current);

public:
	bool set_emitters(const Array &p_emitters);
	bool has_emitter_instance(RID p_instance) const { return emitter_instances.has(p_instance); }
	bool remove_light(RID p_source);
	bool upsert_light(RID p_source, const RenderingServerTypes::SurfaceCacheChange &p_change);
	void mark_sky_changed() { sky_changed = true; }
	bool sync_emitters(EmitterResolver p_resolve, const void *p_ctx);
	bool is_dirty() const { return dirty; }
	void clear_dirty() { dirty = false; }
	PackedByteArray build_gpu_buffer() const;
	uint32_t required_bytes() const;
	int total_count() const { return active_emitters + int(lights.size()); }
	int emitter_count() const { return active_emitters; }
	void consume_changes(TypedArray<PackedByteArray> &r_light_changes, bool &r_sun_or_sky_changed);
};

} // namespace SurfaceCache
