// lestoroer#gi
#pragma once

#include "surface_cache_runtime.h"

namespace SurfaceCache {

class MaterialCapture {
	RID textures[4];
	RID views[4];
	RID depth_color;
	RID depth;
	RID framebuffer;
	RID cached_set;
	RID cached_materials;
	RID cached_world_events;
	RID cached_surface_flags;
	RID cached_sample_uvs;
	Vector2i size;
	int64_t last_frame = 0;

	bool allocate(RD *p_device, const Vector2i &p_size);

public:
	static constexpr int TEXEL_BYTES = 40;

	bool ensure_allocated(RD *p_device, const Vector2i &p_dimensions, double &r_allocate_ms);
	void free_resources(RD *p_device);
	void free_if_idle(RD *p_device, int64_t p_frame, int64_t p_idle_frames = 120);
	void run(RD *p_device, const Kernel &p_kernel, RID p_source, RID p_chart, RID p_materials, RID p_world_events, RID p_surface_flags, RID p_sample_uvs, RID p_tex_set, int p_first_surface, int p_surface_count, int p_columns, int p_square, const Vector2i &p_geometry_size, int64_t p_frame, double &r_draw_ms, bool p_clear_flags = true);
	uint64_t allocated_bytes() const { return uint64_t(size.x) * size.y * TEXEL_BYTES; }
	static uint64_t estimated_bytes(const Vector2i &p_dimensions) { return uint64_t(p_dimensions.x) * p_dimensions.y * TEXEL_BYTES; }
};

} // namespace SurfaceCache
