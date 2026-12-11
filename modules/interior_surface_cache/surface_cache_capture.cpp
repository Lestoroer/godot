// lestoroer#gi
#include "surface_cache_capture.h"

#include "servers/rendering/rendering_server.h"

namespace SurfaceCache {

bool MaterialCapture::allocate(RD *p_device, const Vector2i &p_size) {
	free_resources(p_device);
	size = p_size;
	RD::TextureFormat color_format;
	color_format.texture_type = RD::TEXTURE_TYPE_2D_ARRAY;
	color_format.width = p_size.x;
	color_format.height = p_size.y;
	color_format.array_layers = 1;
	color_format.format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
	color_format.usage_bits = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
	Vector<RID> attachments;
	attachments.resize(6);
	for (int i = 0; i < 4; ++i) {
		textures[i] = p_device->texture_create(color_format, RD::TextureView());
		if (!textures[i].is_valid()) {
			free_resources(p_device);
			return false;
		}
		views[i] = p_device->texture_create_shared_from_slice(RD::TextureView(), textures[i], 0, 0);
		if (!views[i].is_valid()) {
			free_resources(p_device);
			return false;
		}
		attachments.write[i] = views[i];
	}
	RD::TextureFormat depth_color_format;
	depth_color_format.width = p_size.x;
	depth_color_format.height = p_size.y;
	depth_color_format.format = RD::DATA_FORMAT_R32_SFLOAT;
	depth_color_format.usage_bits = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT;
	depth_color = p_device->texture_create(depth_color_format, RD::TextureView());
	if (!depth_color.is_valid()) {
		free_resources(p_device);
		return false;
	}
	attachments.write[4] = depth_color;
	RD::TextureFormat depth_format;
	depth_format.width = p_size.x;
	depth_format.height = p_size.y;
	depth_format.format = RD::DATA_FORMAT_D32_SFLOAT;
	depth_format.usage_bits = RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
	depth = p_device->texture_create(depth_format, RD::TextureView());
	if (!depth.is_valid()) {
		free_resources(p_device);
		return false;
	}
	attachments.write[5] = depth;
	framebuffer = p_device->framebuffer_create(attachments);
	if (!framebuffer.is_valid()) {
		free_resources(p_device);
		return false;
	}
	return true;
}

bool MaterialCapture::ensure_allocated(RD *p_device, const Vector2i &p_dimensions, double &r_allocate_ms) {
	if (size == p_dimensions) {
		return true;
	}
	ScopeTimer allocation_timer(r_allocate_ms);
	return allocate(p_device, p_dimensions);
}

void MaterialCapture::free_resources(RD *p_device) {
	if (!p_device) {
		size = Vector2i();
		return;
	}
	if (framebuffer.is_valid() && p_device->framebuffer_is_valid(framebuffer)) {
		p_device->free_rid(framebuffer);
	}
	framebuffer = RID();
	for (RID &view : views) {
		if (view.is_valid() && p_device->texture_is_valid(view)) {
			p_device->free_rid(view);
		}
		view = RID();
	}
	for (RID &tex : textures) {
		if (tex.is_valid() && p_device->texture_is_valid(tex)) {
			p_device->free_rid(tex);
		}
		tex = RID();
	}
	for (RID *tex : { &depth_color, &depth }) {
		if (tex->is_valid() && p_device->texture_is_valid(*tex)) {
			p_device->free_rid(*tex);
		}
		*tex = RID();
	}
	size = Vector2i();
	cached_set = RID();
	cached_materials = RID();
	cached_world_events = RID();
	cached_surface_flags = RID();
	cached_sample_uvs = RID();
}

void MaterialCapture::free_if_idle(RD *p_device, int64_t p_frame, int64_t p_idle_frames) {
	if (size != Vector2i() && p_frame - last_frame > p_idle_frames) {
		free_resources(p_device);
	}
}

void MaterialCapture::run(RD *p_device, const Kernel &p_kernel, RID p_source, RID p_chart, RID p_materials, RID p_world_events, RID p_surface_flags, RID p_sample_uvs, RID p_tex_set, int p_first_surface, int p_surface_count, int p_columns, int p_square, const Vector2i &p_geometry_size, int64_t p_frame, double &r_draw_ms, bool p_clear_flags) {
	last_frame = p_frame;
	if (p_clear_flags) {
		p_device->buffer_clear(p_surface_flags, p_first_surface * 4, p_surface_count * 4);
	}
	if (!cached_set.is_valid() || cached_materials != p_materials || cached_world_events != p_world_events || cached_surface_flags != p_surface_flags || cached_sample_uvs != p_sample_uvs || !p_device->uniform_set_is_valid(cached_set)) {
		LocalVector<RD::Uniform> bindings;
		bindings.reserve(8);
		for (RID rid : { p_materials, p_world_events, p_surface_flags }) {
			bindings.push_back(uniform(bindings.size(), RD::UNIFORM_TYPE_STORAGE_BUFFER, rid));
		}
		for (RID tex : textures) {
			bindings.push_back(uniform(bindings.size(), RD::UNIFORM_TYPE_IMAGE, tex));
		}
		bindings.push_back(uniform(bindings.size(), RD::UNIFORM_TYPE_STORAGE_BUFFER, p_sample_uvs));
		cached_set = cached(p_kernel, bindings);
		cached_materials = p_materials;
		cached_world_events = p_world_events;
		cached_surface_flags = p_surface_flags;
		cached_sample_uvs = p_sample_uvs;
	}
	{
		ScopeTimer draw_timer(r_draw_ms);
		RenderingServer::get_singleton()->instance_surface_cache_capture(p_source, p_chart, framebuffer, Rect2i(Vector2i(), p_geometry_size));
	}
	int32_t push[] = { p_first_surface, p_surface_count, p_columns, p_square };
	p_kernel.dispatch(cached_set, push, sizeof(push), Vector3i(p_surface_count, 1, 1), p_tex_set);
}

} // namespace SurfaceCache
