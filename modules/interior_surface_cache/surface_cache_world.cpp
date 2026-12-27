// lestoroer#gi
#include "surface_cache_world.h"
#include "surface_cache_geometry.h"

#include "core/io/json.h"
#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "core/templates/sort_array.h"
#include "servers/rendering/renderer_compositor.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h" // lestoroer#gi
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/rendering_server.h"
#include "servers/rendering/rendering_server_globals.h"

#include <cstring>

using namespace SurfaceCache;

std::atomic<bool> SurfaceCacheWorldRD::measure_gpu_time{ false };
std::atomic<double> SurfaceCacheWorldRD::gpu_time_ms{ 0.0 };

static const char *buffer_names[] = { "surfaces", "materials", "lights", "world_events", "surface_flags", "changes", "moved_groups", "surface_textures", "vertex_attrs", "tri_indices" };
static constexpr uint32_t WORLD_EVENTS_BYTES = 16, EVENT_NEVER = 0xFFFFFFFF;
static constexpr uint32_t MATERIAL_BYTES = 64, SURFACE_BYTES = 16;
static constexpr uint32_t SURFACE_TEXTURE_BYTES = 64, VERTEX_ATTR_BYTES = 12, TRI_INDEX_BYTES = 4;
static constexpr uint32_t TEX_FLAG_CUTOUT = 1u << 0;
static constexpr uint32_t TEX_FLAG_ALPHA_BLEND = 1u << 1;
static constexpr uint32_t TEX_FLAG_HAS_ALBEDO = 1u << 2;
static constexpr uint32_t TEX_FLAG_HAS_EMISSION = 1u << 3;
static constexpr uint32_t TEX_FLAG_PAINT_MASK = 1u << 4;
static constexpr uint32_t TEX_FLAG_RECOLOR_MASK_ALPHA = 1u << 5;
static constexpr uint32_t PAGE_BYTES = 2097152;
static constexpr uint32_t RAY_GEOMETRY_BITS = RD::BUFFER_CREATION_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT | RD::BUFFER_CREATION_DEVICE_ADDRESS_BIT;
static constexpr uint32_t POSED_VERTEX_BITS = RD::BUFFER_CREATION_AS_STORAGE_BIT | RAY_GEOMETRY_BITS;

static uint32_t round_up(uint32_t value, uint32_t step) {
	return ((value + step - 1) / step) * step;
}
static uint32_t page_size(uint32_t size) {
	return round_up(size, size > PAGE_BYTES ? PAGE_BYTES : 16);
}

void SurfaceCacheWorldRD::_bind_methods() {
	BIND_CONSTANT(CAPTURE_TEXEL_BYTES);
	BIND_CONSTANT(MAX_EMITTERS);
	ClassDB::bind_method(D_METHOD("attach", "world", "settings"), &SurfaceCacheWorldRD::attach);
	ClassDB::bind_method(D_METHOD("update_profile", "settings"), &SurfaceCacheWorldRD::update_profile);
	ClassDB::bind_method(D_METHOD("set_rooms", "rooms"), &SurfaceCacheWorldRD::set_rooms);
	ClassDB::bind_method(D_METHOD("set_emitters", "emitters"), &SurfaceCacheWorldRD::set_emitters);
	ClassDB::bind_method(D_METHOD("dispose"), &SurfaceCacheWorldRD::dispose);
	ClassDB::bind_method(D_METHOD("get_error"), &SurfaceCacheWorldRD::get_error);
	ClassDB::bind_method(D_METHOD("get_metrics"), &SurfaceCacheWorldRD::get_metrics);
	ClassDB::bind_method(D_METHOD("get_operations"), &SurfaceCacheWorldRD::get_operations);
	ClassDB::bind_method(D_METHOD("get_operation_ms"), &SurfaceCacheWorldRD::get_operation_ms);
	ClassDB::bind_method(D_METHOD("buffer_report"), &SurfaceCacheWorldRD::buffer_report);
	ClassDB::bind_method(D_METHOD("get_probe_resources"), &SurfaceCacheWorldRD::get_probe_resources);
	ClassDB::bind_method(D_METHOD("get_probe_instances"), &SurfaceCacheWorldRD::get_probe_instances);
	ClassDB::bind_static_method(get_class_static(), D_METHOD("pack_moved_groups", "moves"), &SurfaceCacheWorldRD::pack_moved_groups);
	ClassDB::bind_static_method(get_class_static(), D_METHOD("set_measure_gpu_time", "enabled"), &SurfaceCacheWorldRD::set_measure_gpu_time);
	ClassDB::bind_static_method(get_class_static(), D_METHOD("get_gpu_time_ms"), &SurfaceCacheWorldRD::get_gpu_time_ms);
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "error"), "", "get_error");
	ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "metrics"), "", "get_metrics");
	ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "operations"), "", "get_operations");
	ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "operation_ms"), "", "get_operation_ms");
}

Dictionary SurfaceCacheWorldRD::pack_moved_groups(const TypedArray<Dictionary> &p_moves) {
	return MovedGroupsBuilder::pack_from_dictionaries(p_moves);
}

void SurfaceCacheWorldRD::attach(RID world, const Ref<Resource> &settings) {
	ERR_FAIL_COND(initialized || disposed || settings.is_null());
	scenario = world;
	profile = settings;
	RenderingServer::get_singleton()->scenario_set_surface_cache_callback(world, callable_mp(this, &SurfaceCacheWorldRD::render_frame));
	RenderingServer::get_singleton()->scenario_set_surface_cache_view_callback(world, callable_mp(this, &SurfaceCacheWorldRD::render_view));
}

void SurfaceCacheWorldRD::update_profile(const Ref<Resource> &settings) {
	if (disposed) {
		return;
	}
	ERR_FAIL_COND(settings.is_null() || settings->call("layout_key") != profile->call("layout_key"));
	if (settings->get("sky_radiance") != profile->get("sky_radiance")) {
		light_store.mark_sky_changed();
	}
	profile = settings;
}

void SurfaceCacheWorldRD::set_rooms(const Array &p_rooms) {
	rooms = p_rooms;
	rooms_dirty = true;
}

void SurfaceCacheWorldRD::set_emitters(const Array &p_emitters) {
	if (light_store.set_emitters(p_emitters)) {
		capacity_dirty = true;
	}
}

bool SurfaceCacheWorldRD::initialize_gpu() {
	ScopeTimer timer(counters.initialize_ms);
	device = RenderingServer::get_singleton()->get_rendering_device();
	if (!device || !device->has_feature(RD::SUPPORTS_RAY_QUERY)) {
		return fail("Surface Cache requires hardware ray tracing in the isolated Forward+ renderer");
	}
	if (!device->has_feature(RD::SUPPORTS_RAY_TRACING_POSITION_FETCH)) {
		return fail("Surface Cache requires ray tracing position fetch (VK_KHR_ray_tracing_position_fetch)");
	}
	if (!device->has_feature(RD::SUPPORTS_BUFFER_DEVICE_ADDRESS)) {
		return fail("Surface Cache requires buffer device addresses");
	}
	if (!device->has_feature(RD::SUPPORTS_SAMPLED_IMAGE_ARRAY_NON_UNIFORM_INDEXING)) {
		return fail("Surface Cache requires non-uniform indexing of sampled image arrays");
	}
	const char *names[] = { "pose_vertices", "material_resolve" };
	for (int i = 0; i < PASS_COUNT; ++i) {
		if (!kernels[i].initialize(device, names[i])) {
			return fail(String("Surface Cache shader compilation failed: ") + names[i] + ": " + kernels[i].error);
		}
	}
	world_hash = script_object("world_hash_cache");
	gather = script_object("final_gather");
	if (world_hash.is_null() || gather.is_null()) {
		return fail("Cannot initialize Surface Cache helpers");
	}
	String init_failure;
	if (!bool(call_script(world_hash.ptr(), SNAME("initialize"), init_failure, device, profile))) {
		return fail(init_failure.is_empty() ? String(world_hash->get("error")) : init_failure);
	}
	const double change_seconds = world_hash->get("CHANGE_SECONDS");
	const double change_margin = world_hash->get("CHANGE_MARGIN");
	if (change_seconds <= 0 || change_margin <= 0 || world_hash->get("resolve_count").get_type() != Variant::INT) {
		return fail("Surface Cache world hash does not declare CHANGE_SECONDS, CHANGE_MARGIN and resolve_count");
	}
	change_tracker.configure(change_seconds, change_margin);
	if (!bool(call_script(gather.ptr(), SNAME("initialize"), init_failure, device, world_hash, profile))) {
		return fail(init_failure.is_empty() ? String(gather->get("error")) : init_failure);
	}
	{
		RD::TextureFormat tf;
		tf.texture_type = RD::TEXTURE_TYPE_2D;
		tf.width = 1;
		tf.height = 1;
		tf.format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
		tf.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_UPDATE_BIT;
		Vector<Vector<uint8_t>> init_data;
		Vector<uint8_t> white_px;
		white_px.resize(4);
		white_px.fill(255);
		init_data.push_back(white_px);
		dummy_white_tex = device->texture_create(tf, RD::TextureView(), init_data);
		if (!dummy_white_tex.is_valid()) {
			return fail("Surface Cache cannot create dummy white texture");
		}
		RD::SamplerState ss;
		ss.min_filter = RD::SAMPLER_FILTER_LINEAR;
		ss.mag_filter = RD::SAMPLER_FILTER_LINEAR;
		ss.mip_filter = RD::SAMPLER_FILTER_LINEAR;
		ss.repeat_u = RD::SAMPLER_REPEAT_MODE_REPEAT;
		ss.repeat_v = RD::SAMPLER_REPEAT_MODE_REPEAT;
		ss.repeat_w = RD::SAMPLER_REPEAT_MODE_REPEAT;
		ss.use_anisotropy = true;
		ss.anisotropy_max = 4.0f;
		linear_repeat_sampler = device->sampler_create(ss);
		if (!linear_repeat_sampler.is_valid()) {
			return fail("Surface Cache cannot create texture sampler");
		}
		const int64_t slot_count = gather->get("SURFACE_TEXTURE_COUNT");
		if (slot_count < 2 || slot_count > INT32_MAX) {
			return fail("Surface Cache requires a valid SURFACE_TEXTURE_COUNT including the white texture");
		}
		texture_slots.resize(uint32_t(slot_count));
		for (uint32_t i = 0; i < texture_slots.size(); ++i) {
			texture_slots[i].rd_texture = dummy_white_tex;
			texture_slots[i].ref_count = (i == 0) ? 1 : 0;
		}
		texture_table_dirty = true;
	}
	initialized = true;
	publish_snapshot();
	return true;
}

void SurfaceCacheWorldRD::render_frame() {
	if (disposed || has_error() || (!initialized && !initialize_gpu())) {
		return;
	}
	const double frame_seconds = RSG::rasterizer->get_frame_delta_time();
	world_seconds += frame_seconds;
	world_hash->call("begin_frame", frame_seconds, world_seconds);
	if (rooms_dirty) {
		world_hash->call("set_rooms", rooms);
		rooms_dirty = false;
	}
	if (measure_gpu_time.load(std::memory_order_relaxed)) {
		read_gpu_time();
	}
	uint64_t start = OS::get_singleton()->get_ticks_usec();
	int64_t previous_frame = frame;
	update_world();
	cpu_submit_ms = milliseconds(start);
	counters.frame_ms += cpu_submit_ms;
	publish_snapshot();
	if (previous_frame == 0 && frame == 1) {
		print_line("SURFACE_CACHE_WORLD_READY " + JSON::stringify(get_metrics()));
	}
}

void SurfaceCacheWorldRD::update_world() {
	moved_builder.clear();
	frame_moved_counts = Vector2i();
	HashSet<RID> dirty_sources;
	poll_scene(dirty_sources);
	LocalVector<RID> selected;
	if (!pending_geometry.is_empty() || !deferred_recaptures.is_empty()) {
		ScopeTimer timer(counters.queue_selection_ms);
		select_recaptures(dirty_sources);
		selected = select_geometry();
	}
	if (!install_geometry(selected, dirty_sources)) {
		return;
	}

	if (instances.is_empty()) {
		RenderingServer::get_singleton()->scenario_set_surface_cache_buffers(scenario, TypedArray<RID>());
		if (acceleration.is_valid()) {
			gather->call("release_views");
		}
		material_capture.free_resources(device);
		acceleration.clear(device);
		world_starting = false;
		return;
	}
	// Разрешаем RID в указатели только после всех удалений и замен этого кадра.
	LocalVector<Instance *> dirty;
	dirty.reserve(dirty_sources.size());
	for (RID source : dirty_sources) {
		if (Instance **state = instances.getptr(source)) {
			dirty.push_back(*state);
		}
	}
	update_resources(dirty);
}

void SurfaceCacheWorldRD::update_resources(const LocalVector<Instance *> &dirty) {
	if (!ensure_capacity()) {
		return;
	}
	const uint64_t upload_started = OS::get_singleton()->get_ticks_usec();
	upload_pending_geometry_attrs(dirty);
	const uint32_t world_milliseconds = uint32_t(uint64_t(world_seconds * 1000.0));
	device->buffer_update(buffers[WORLD_EVENTS], 0, sizeof(world_milliseconds), &world_milliseconds);
	mark("SurfaceCache update begin", true);
	write_surfaces_batch(dirty);
	clear_capture_flags_batch(dirty);
	for (Instance *state : dirty) {
		if (state->capture_dirty) {
			update_instance_textures(*state);
		}
	}
	if (!ensure_texture_table_ready()) {
		return;
	}
	counters.surface_upload_ms += milliseconds(upload_started);
	periodic_blas_rebuilds_in_frame = 0;
	for (Instance *state : dirty) {
		if (state->pose_dirty) {
			update_pose(*state);
		}
		if (state->capture_dirty) {
			capture_material(*state);
		}
		if (has_error()) {
			return;
		}
	}
	if (!pending_settle_rebuilds.is_empty()) {
		LocalVector<RID> stale_sources;
		LocalVector<RID> settle_sources;
		settle_sources.reserve(MAX_BLAS_SETTLE_REBUILDS_PER_FRAME);
		for (RID source : pending_settle_rebuilds) {
			Instance **found = instances.getptr(source);
			if (!found) {
				stale_sources.push_back(source);
				continue;
			}
			if (pending_geometry.has(source)) {
				// Источник уже отдаёт вершины новой модели, а индексы здесь ещё от прежней.
				continue;
			}
			const Instance &state = **found;
			if (state.blas_needs_settle_rebuild && !state.pose_dirty && frame - state.last_pose_frame >= BLAS_SETTLE_DELAY_FRAMES) {
				settle_sources.push_back(source);
				if (settle_sources.size() >= MAX_BLAS_SETTLE_REBUILDS_PER_FRAME) {
					break;
				}
			}
		}
		for (RID source : stale_sources) {
			pending_settle_rebuilds.erase(source);
		}
		for (RID source : settle_sources) {
			Instance **found = instances.getptr(source);
			if (!found) {
				pending_settle_rebuilds.erase(source);
				continue;
			}
			update_pose(**found, true);
			if (has_error()) {
				return;
			}
		}
	}
	material_capture.free_if_idle(device, frame);
	if (!queued_opacity.is_empty() && !opacity_pending) {
		request_opacity();
	}
	mark("SurfaceCache capture end");
	if (!acceleration.is_valid() || acceleration.has_pending_updates()) {
		if (!acceleration.rebuild(device, &SurfaceCacheWorldRD::resolve_tlas_instance, this, counters.tlas_ms, counters.tlas_builds, counters.tlas_refits)) {
			fail("Surface Cache TLAS update failed");
			return;
		}
	}
	mark("SurfaceCache tlas end", true);
	publish_world_changes(world_milliseconds);
}

void SurfaceCacheWorldRD::publish_world_changes(uint32_t world_milliseconds) {
	if (light_store.sync_emitters(&SurfaceCacheWorldRD::resolve_emitter, this) && frame > 0) {
		emission_change_pending = true;
	}
	if (emission_change_pending) {
		device->buffer_update(buffers[WORLD_EVENTS], 4, sizeof(world_milliseconds), &world_milliseconds);
		emission_change_pending = false;
	}
	if (light_store.is_dirty()) {
		upload_lights();
		light_store.clear_dirty();
	}
	if (has_error()) {
		return;
	}
	RenderingServer::get_singleton()->scenario_set_surface_cache_buffers(scenario, world_hash->call("engine_buffers"));
	const bool objects_changed = change_tracker.has_pending();
	{
		ScopeTimer timer(counters.change_upload_ms);
		if (!write_changes() || !write_moved_groups()) {
			return;
		}
	}
	world_starting = (frame == 0 && !pending_geometry.is_empty());
	TypedArray<PackedByteArray> light_changes;
	bool sun_or_sky_changed = false;
	light_store.consume_changes(light_changes, sun_or_sky_changed);
	world_hash->call("note_changes", objects_changed, light_changes, sun_or_sky_changed, world_starting);
	if (frame > 0 || pending_geometry.is_empty()) {
		++frame;
	}
}

String SurfaceCacheWorldRD::render_view(RenderData *data) {
	if (data && data->get_render_scene_data()) {
		view_origin = data->get_render_scene_data()->get_cam_transform().origin;
		has_view = true;
	}
	if (disposed || has_error() || !initialized || !acceleration.is_valid() || instances.is_empty() || !data) {
		return String();
	}
	Ref<RenderSceneBuffers> view = data->get_render_scene_buffers();
	if (view.is_null()) {
		return String();
	}
	String suffix = " " + itos(int64_t(view->get_instance_id()));
	mark("SurfaceCache gather begin" + suffix, true);
	uint64_t start = OS::get_singleton()->get_ticks_usec();
	Dictionary scene;
	// lestoroer#gi: Per-surface capture flags are also read by the optional thin-sheet pass.
	for (Buffer buffer : { SURFACES, MATERIALS, LIGHTS, WORLD_EVENTS, SURFACE_FLAGS, CHANGES, MOVED_GROUPS }) {
		scene[buffer_names[buffer]] = buffers[buffer];
	}
	scene["tlas"] = acceleration.get_tlas();
	Dictionary frame_data;
	// lestoroer#gi
	if (const RenderSceneDataRD *scene_data = Object::cast_to<RenderSceneDataRD>(data->get_render_scene_data())) {
		frame_data["surface_material"] = scene_data->surface_cache_material;
		frame_data["thin_sheet"] = scene_data->surface_cache_thin_sheet;
	}
	frame_data["moved_counts"] = frame_moved_counts;
	frame_data["light_count"] = light_store.total_count();
	frame_data["emitter_count"] = light_store.emitter_count();
	frame_data["seconds"] = RSG::rasterizer->get_frame_delta_time();
	frame_data["world_starting"] = world_starting;
	frame_data["scene_bytes"] = scene_buffer_bytes + geometry_buffer_bytes + material_capture.allocated_bytes();
	String gather_error;
	Dictionary mirror_resources;
	mirror_resources["surface_textures"] = buffers[SURFACE_TEXTURES];
	mirror_resources["vertex_attrs"] = buffers[VERTEX_ATTRS];
	mirror_resources["tri_indices"] = buffers[TRI_INDICES];
	mirror_resources["sampler"] = linear_repeat_sampler;
	mirror_resources["textures"] = mirror_tex_rids;
	mirror_resources["version"] = int64_t(mirror_tex_version);
	Variant texture = call_script(gather.ptr(), SNAME("render_view"), gather_error, data, profile, scene, frame_data, mirror_resources);
	counters.gather_ms += milliseconds(start);
	view_resource_ms = double(gather->get("resource_ms"));
	const uint64_t view_bytes = uint64_t(gather->get("resource_bytes"));
	{
		MutexLock lock(state_mutex);
		snapshot.counters.gather_ms = counters.gather_ms;
		snapshot.view_resource_ms = view_resource_ms;
		snapshot.gather_bytes = view_bytes;
	}
	mark("SurfaceCache gather end" + suffix, true);
	if (gather_error.is_empty()) {
		gather_error = gather->get("error");
	}
	if (!gather_error.is_empty()) {
		fail(gather_error);
		return String();
	}
	return texture;
}

LocalVector<RID> SurfaceCacheWorldRD::vertex_buffers(const TypedArray<PackedByteArray> &p_vertex_data) {
	LocalVector<RID> result;
	for (int i = 0; i < p_vertex_data.size(); ++i) {
		PackedByteArray data = p_vertex_data[i];
		result.push_back(device->vertex_buffer_create(data.size(), data, RAY_GEOMETRY_BITS));
	}
	return result;
}

LocalVector<RID> SurfaceCacheWorldRD::index_buffers(const TypedArray<PackedByteArray> &p_index_data, const Geometry &p_geometry) {
	LocalVector<RID> result;
	for (int i = 0; i < p_index_data.size(); ++i) {
		PackedByteArray data = p_index_data[i];
		const uint32_t count = p_geometry.surfaces[i].triangles * 3;
		result.push_back(device->index_buffer_create(count, data.size() / count == 2 ? RD::INDEX_BUFFER_FORMAT_UINT16 : RD::INDEX_BUFFER_FORMAT_UINT32, data, false, RAY_GEOMETRY_BITS));
	}
	return result;
}

LocalVector<RID> SurfaceCacheWorldRD::copy_vertex_buffers(const Geometry &geometry) {
	LocalVector<RID> result;
	for (uint32_t i = 0; i < geometry.surfaces.size(); ++i) {
		const uint32_t size = geometry.surfaces[i].vertices * 12;
		RID copy = device->vertex_buffer_create(size, Span<uint8_t>(), POSED_VERTEX_BITS);
		device->buffer_copy(geometry.vertices[i], copy, 0, 0, size);
		result.push_back(copy);
	}
	return result;
}

RID SurfaceCacheWorldRD::build_blas(const LocalVector<RID> &p_vertices, const Geometry &p_geometry, bool p_build, bool p_dynamic) {
	LocalVector<AccelerationWorld::SurfaceDesc> surfaces;
	surfaces.reserve(p_vertices.size());
	for (uint32_t i = 0; i < p_vertices.size(); ++i) {
		surfaces.push_back({ p_vertices[i], p_geometry.indices[i], uint32_t(p_geometry.surfaces[i].vertices), uint32_t(p_geometry.surfaces[i].triangles) });
	}
	RID blas = AccelerationWorld::create_blas(device, surfaces, p_build, counters.blas_ms, counters.blas_builds, p_dynamic);
	if (!blas.is_valid()) {
		fail("Surface Cache BLAS creation failed");
	}
	return blas;
}

SurfaceCacheWorldRD::AddResult SurfaceCacheWorldRD::add_instance(const RenderingServerTypes::SurfaceCacheChange &change, const HashMap<RID, Vector<RenderingServerTypes::SurfaceData>> &sources) {
	String key = geometry_key(change);
	if (unsupported_geometries.has(key)) {
		return ADD_SKIPPED;
	}
	if (!geometries.has(key)) {
		++counters.layouts;
		uint64_t start = OS::get_singleton()->get_ticks_usec();
		const Vector<RenderingServerTypes::SurfaceData> *source = sources.getptr(change.base);
		Dictionary prepared = source ? SurfaceCacheGeometry::prepare_from_surfaces(change.base, *source, change.surface_sides) : SurfaceCacheGeometry::prepare_from_rid(change.base, change.surface_sides);
		if (prepared.is_empty()) {
			unsupported_geometries.insert(key);
			WARN_PRINT_ONCE("Surface Cache: skipping unsupported mesh geometry.");
			return ADD_SKIPPED;
		}
		Dictionary preparation = prepared["operation_ms"];
		counters.mesh_read_ms += double(preparation["mesh_read"]);
		counters.mesh_layout_ms += double(preparation["mesh_layout"]);
		counters.mesh_pack_ms += double(preparation["mesh_pack"]);
		counters.capture_mesh_ms += double(preparation["capture_mesh"]);
		const double prepare_ms = milliseconds(start);
		counters.mesh_prepare_ms += prepare_ms;
		counters.layouts_ms += prepare_ms;
		Dictionary layout = prepared["layout"];
		Geometry *geometry = memnew(Geometry);
		geometry->key = key;
		geometry->mesh = prepared["mesh"];
		geometry->size = layout["size"];
		geometry->square = layout["capture_size"];
		geometry->columns = geometry->size.x / geometry->square;
		TypedArray<PackedByteArray> vertex_data = prepared["vertex_data"];
		TypedArray<PackedByteArray> index_data = prepared["index_data"];
		TypedArray<PackedByteArray> attr_data = prepared["attr_data"];
		TypedArray<PackedByteArray> tri_index_data = prepared["tri_index_data"];
		PackedByteArray sample_uvs = prepared["sample_uvs"];
		Array layout_surfaces = layout["surfaces"];
		geometry->buffer_bytes = uint64_t(prepared["capture_mesh_bytes"]) + MAX(16, int(sample_uvs.size()));
		for (int i = 0; i < vertex_data.size(); ++i) {
			const Dictionary surf_info = layout_surfaces[i];
			const int index_size = surf_info["index_size"];
			const int tri_count = int(PackedByteArray(index_data[i]).size() / (3 * index_size));
			const PackedByteArray vertices = vertex_data[i];
			const int vert_count = int(vertices.size() / 12);
			geometry->vertex_bytes += vertices.size();
			geometry->buffer_bytes += vertices.size() + PackedByteArray(index_data[i]).size();
			Geometry::Surface gs;
			gs.triangles = tri_count;
			gs.vertices = vert_count;
			gs.has_uv = bool(surf_info["has_uv"]);
			gs.has_normal = bool(surf_info["has_normal"]);
			gs.uv_density = float(surf_info["uv_density"]);
			gs.attr_offset = attr_ranges.allocate(MAX(1, vert_count));
			gs.index_offset = index_ranges.allocate(MAX(3, tri_count * 3));
			gs.pending_attrs = attr_data[i];
			gs.pending_tri_indices = tri_index_data[i];
			geometry->surfaces.push_back(gs);
		}
		geometry->sample_uv_buffer = device->storage_buffer_create(MAX(16, int(sample_uvs.size())), sample_uvs);
		geometry->vertices = vertex_buffers(vertex_data);
		geometry->indices = index_buffers(index_data, *geometry);
		geometry_buffer_bytes += geometry->buffer_bytes;
		geometries.insert(key, geometry);
	}
	Geometry &geometry = *geometries[key];
	if (!change.deformed && !geometry.blas.is_valid()) {
		geometry.blas = build_blas(geometry.vertices, geometry);
		if (!geometry.blas.is_valid()) {
			if (geometry.references == 0) {
				release_geometry(&geometry);
			}
			return ADD_FAILED;
		}
	}
	++geometry.references;
	Instance *state = memnew(Instance);
	state->mesh_revision = change.mesh_revision;
	state->sides = change.surface_sides;
	state->materials = change.surface_materials;
	state->print_scale = change.print_scale;
	state->print_offset = change.print_offset;
	state->tlas_mask = change.tlas_mask;
	if (change.surface_opaque.size() == int(geometry.surfaces.size())) {
		// Проставляем FORCE_OPAQUE_BIT сразу на старте для явно непрозрачных материалов, без ожидания async readback.
		state->cpu_opaque = change.surface_opaque;
		state->opaque = change.surface_opaque;
	}
	state->bounds = change.bounds;
	state->base = change.base;
	state->source = change.instance;
	state->transform = change.transform;
	state->shared = &geometry;
	state->deformed = change.deformed;
	state->pose_dirty = change.deformed;
	if (change.deformed) {
		state->blas = build_blas(geometry.vertices, geometry, false, true);
		if (!state->blas.is_valid()) {
			memdelete(state);
			if (--geometry.references == 0) {
				release_geometry(&geometry);
			}
			return ADD_FAILED;
		}
	}
	state->first_surface = surface_ranges.allocate(geometry.surfaces.size());
	for (const Geometry::Surface &surface : geometry.surfaces) {
		state->triangle_count += surface.triangles;
	}
	triangle_total += state->triangle_count;
	state->chart = RenderingServer::get_singleton()->instance_create();
	RenderingServer::get_singleton()->instance_set_base(state->chart, geometry.mesh->get_rid());
	PackedInt32Array marker;
	marker.push_back(change.tlas_mask == 0x01u ? 2 : 1);
	RenderingServer::get_singleton()->instance_set_surface_cache_ids(state->source, marker);
	acceleration.queue_add(state->source);
	change_tracker.note(state->source, state->bounds);
	instances.insert(state->source, state);
	capacity_dirty = true;
	return has_error() ? ADD_FAILED : ADD_OK;
}

bool SurfaceCacheWorldRD::ensure_capacity() {
	if (!capacity_dirty) {
		return true;
	}
	ScopeTimer timer(counters.capacity_ms);
	uint32_t sizes[BUFFER_COUNT];
	required_sizes(sizes);
	capture_dimensions = Vector2i();
	for (const KeyValue<String, Geometry *> &entry : geometries) {
		capture_dimensions = capture_dimensions.max(entry.value->size);
	}
	uint64_t capture_bytes = MaterialCapture::estimated_bytes(capture_dimensions);
	uint64_t requested = capture_bytes;
	for (uint32_t size : sizes) {
		requested += size;
	}
	uint64_t limit = uint64_t(int(profile->get("memory_limit_mib"))) * 1024 * 1024;
	if (requested > limit) {
		return fail(vformat("Surface Cache capacity exceeds the profile memory limit: %d MiB", (requested + 1048575) / 1048576));
	}
	uint32_t targets[BUFFER_COUNT];
	uint64_t total = capture_bytes;
	for (int i = 0; i < BUFFER_COUNT; ++i) {
		targets[i] = capacities[i] >= sizes[i] ? capacities[i] : page_size(MAX(sizes[i], capacities[i] * 3 / 2));
		total += targets[i];
	}
	if (total > limit) {
		for (int i = 0; i < BUFFER_COUNT; ++i) {
			if (capacities[i] < sizes[i]) {
				targets[i] = page_size(sizes[i]);
			}
		}
	}
	for (int i = 0; i < BUFFER_COUNT; ++i) {
		uint32_t size = targets[i], current = capacities[i];
		if (current >= size) {
			continue;
		}
		RID replacement = device->storage_buffer_create(size);
		if (!replacement.is_valid()) {
			return fail(String("Cannot allocate Surface Cache buffer: ") + buffer_names[i]);
		}
		if (buffers[i].is_valid()) {
			device->buffer_copy(buffers[i], replacement, 0, 0, current);
			device->free_rid(buffers[i]);
		}
		device->buffer_clear(replacement, current, size - current);
		if (i == WORLD_EVENTS && current == 0) {
			const uint32_t never[3] = { EVENT_NEVER, EVENT_NEVER, EVENT_NEVER };
			device->buffer_update(replacement, 4, sizeof(never), never);
		}
		buffers[i] = replacement;
		capacities[i] = size;
		if (i >= SURFACE_TEXTURES) {
			++mirror_tex_version;
		}
	}
	scene_buffer_bytes = 0;
	for (uint32_t size : capacities) {
		scene_buffer_bytes += size;
	}
	capacity_dirty = false;
	return true;
}

void SurfaceCacheWorldRD::required_sizes(uint32_t *r_sizes) const {
	const uint32_t surfaces = Math::nearest_power_of_2_templated(MAX(1u, uint32_t(surface_ranges.extent)));
	const uint32_t attrs = Math::nearest_power_of_2_templated(MAX(1u, uint32_t(attr_ranges.extent)));
	const uint32_t tri_idx = Math::nearest_power_of_2_templated(MAX(3u, uint32_t(index_ranges.extent)));
	const uint32_t sizes[BUFFER_COUNT] = {
		surfaces * SURFACE_BYTES,
		surfaces * MATERIAL_BYTES,
		light_store.required_bytes(),
		WORLD_EVENTS_BYTES,
		MAX(16u, surfaces * 4),
		change_tracker.required_bytes(),
		moved_builder.required_bytes(),
		surfaces * SURFACE_TEXTURE_BYTES,
		attrs * VERTEX_ATTR_BYTES,
		tri_idx * TRI_INDEX_BYTES
	};
	memcpy(r_sizes, sizes, sizeof(sizes));
}

void SurfaceCacheWorldRD::update_pose(Instance &state, bool p_settle_rebuild) {
	ScopeTimer timer(counters.geometry_ms);
	if (!p_settle_rebuild) {
		++counters.geometry_updates;
	}
	Geometry &geometry = *state.shared;
	LocalVector<RID> pose_buffers;
	pose_buffers.reserve(geometry.surfaces.size());
	for (uint32_t surface = 0; surface < geometry.surfaces.size(); ++surface) {
		Dictionary pose = RenderingServer::get_singleton()->instance_get_deformed_surface(state.source, surface);
		if (pose.is_empty()) {
			pose_buffers.push_back(geometry.vertices[surface]);
			continue;
		}
		if (int(pose["vertex_count"]) != geometry.surfaces[surface].vertices) {
			pending_settle_rebuilds.erase(state.source);
			ERR_FAIL_MSG("Surface Cache: the posed vertex buffer belongs to another mesh.");
		}
		const RID pose_buffer = RID(pose["vertex_buffer"]);
		const int stride_words = int(pose["vertex_stride_words"]);
		if (!pose_buffer.is_valid()) {
			pose_buffers.push_back(geometry.vertices[surface]);
			continue;
		}
		if (stride_words == 3) {
			pose_buffers.push_back(pose_buffer);
			continue;
		}
		// Запасной путь для нестандартного шага вершины за пределами 3-словного vec3 позиции.
		if (state.vertices.is_empty()) {
			state.vertices = copy_vertex_buffers(geometry);
			geometry_buffer_bytes += geometry.vertex_bytes;
		}
		RID set = cached_buffers(kernels[POSE], { pose_buffer, state.vertices[surface] });
		const int32_t push[] = { geometry.surfaces[surface].vertices, stride_words, 0, 0 };
		kernels[POSE].elements(set, push, sizeof(push), geometry.surfaces[surface].vertices);
		pose_buffers.push_back(state.vertices[surface]);
	}
	if (!pose_buffers.is_empty()) {
		const bool periodic_rebuild = !p_settle_rebuild && state.blas_built && state.blas_refit_count >= MAX_BLAS_REFITS_BEFORE_REBUILD && periodic_blas_rebuilds_in_frame < MAX_BLAS_PERIODIC_REBUILDS_PER_FRAME;
		const bool use_refit = !p_settle_rebuild && state.blas_built && !periodic_rebuild;
		if (device->blas_build_with_vertex_buffers(state.blas, pose_buffers, false, use_refit) != OK) {
			fail("Surface Cache BLAS pose update failed");
			return;
		}
		if (use_refit) {
			++state.blas_refit_count;
			++counters.blas_refits;
			state.blas_needs_settle_rebuild = true;
			pending_settle_rebuilds.insert(state.source);
		} else {
			if (periodic_rebuild) {
				++periodic_blas_rebuilds_in_frame;
			}
			state.blas_built = true;
			state.blas_refit_count = 0;
			state.blas_needs_settle_rebuild = false;
			pending_settle_rebuilds.erase(state.source);
			++counters.blas_builds;
		}
		if (p_settle_rebuild) {
			acceleration.queue_update(state.source);
		}
	} else if (p_settle_rebuild) {
		state.blas_needs_settle_rebuild = false;
		pending_settle_rebuilds.erase(state.source);
	}
	if (!p_settle_rebuild) {
		state.last_pose_frame = frame;
		state.pose_dirty = false;
	}
}

void SurfaceCacheWorldRD::write_surfaces_batch(const LocalVector<Instance *> &p_dirty) {
	struct SurfaceOrder {
		bool operator()(const Instance *p_a, const Instance *p_b) const {
			return p_a->first_surface < p_b->first_surface;
		}
	};
	LocalVector<Instance *> pending;
	for (Instance *state : p_dirty) {
		if (!state->surfaces_written) {
			pending.push_back(state);
		}
	}
	if (pending.is_empty()) {
		return;
	}
	SortArray<Instance *, SurfaceOrder> sorter;
	sorter.sort(pending.ptr(), pending.size());

	LocalVector<int32_t> batch;
	uint32_t idx = 0;
	while (idx < pending.size()) {
		const int span_start = pending[idx]->first_surface;
		int span_end = span_start;
		batch.clear();
		while (idx < pending.size() && pending[idx]->first_surface == span_end) {
			Instance *state = pending[idx];
			const uint32_t count = state->shared->surfaces.size();
			for (uint32_t s = 0; s < count; ++s) {
				const Geometry::Surface &gs = state->shared->surfaces[s];
				const uint32_t attr_off = gs.attr_offset >= 0 ? uint32_t(gs.attr_offset) : 0xFFFFFFFFu;
				const uint32_t idx_off = gs.index_offset >= 0 ? uint32_t(gs.index_offset) : 0xFFFFFFFFu;
				const uint32_t gflags = (gs.has_uv ? 1u : 0u) | ((!state->deformed && gs.has_normal) ? 2u : 0u);
				batch.push_back(state->sides[s]);
				batch.push_back(int32_t(attr_off));
				batch.push_back(int32_t(idx_off));
				batch.push_back(int32_t(gflags));
			}
			span_end += int(count);
			state->surfaces_written = true;
			++idx;
		}
		if (!batch.is_empty()) {
			device->buffer_update(buffers[SURFACES], uint32_t(span_start) * SURFACE_BYTES, uint32_t(batch.size()) * sizeof(int32_t), batch.ptr());
		}
	}
}

void SurfaceCacheWorldRD::clear_capture_flags_batch(const LocalVector<Instance *> &p_dirty) {
	struct SpanRange {
		int start = 0;
		int end = 0;
		bool operator<(const SpanRange &p_other) const { return start < p_other.start; }
	};
	LocalVector<SpanRange> spans;
	for (Instance *state : p_dirty) {
		if (state->capture_dirty) {
			spans.push_back({ state->first_surface, state->first_surface + int(state->shared->surfaces.size()) });
		}
	}
	if (spans.is_empty()) {
		return;
	}
	spans.sort();
	int cur_start = spans[0].start;
	int cur_end = spans[0].end;
	for (uint32_t i = 1; i < spans.size(); ++i) {
		if (spans[i].start <= cur_end) {
			cur_end = MAX(cur_end, spans[i].end);
		} else {
			device->buffer_clear(buffers[SURFACE_FLAGS], uint32_t(cur_start) * 4u, uint32_t(cur_end - cur_start) * 4u);
			cur_start = spans[i].start;
			cur_end = spans[i].end;
		}
	}
	device->buffer_clear(buffers[SURFACE_FLAGS], uint32_t(cur_start) * 4u, uint32_t(cur_end - cur_start) * 4u);
}

void SurfaceCacheWorldRD::upload_pending_geometry_attrs(const LocalVector<Instance *> &p_dirty) {
	ScopeTimer timer(counters.attribute_upload_ms);
	for (Instance *state : p_dirty) {
		Geometry *geo = state->shared;
		if (geo->attrs_uploaded) {
			continue;
		}
		for (Geometry::Surface &gs : geo->surfaces) {
			if (!gs.pending_attrs.is_empty() && gs.attr_offset >= 0) {
				device->buffer_update(buffers[VERTEX_ATTRS], uint32_t(gs.attr_offset) * VERTEX_ATTR_BYTES, uint32_t(gs.pending_attrs.size()), gs.pending_attrs.ptr());
				gs.pending_attrs.clear();
			}
			if (!gs.pending_tri_indices.is_empty() && gs.index_offset >= 0) {
				device->buffer_update(buffers[TRI_INDICES], uint32_t(gs.index_offset) * TRI_INDEX_BYTES, uint32_t(gs.pending_tri_indices.size()), gs.pending_tri_indices.ptr());
				gs.pending_tri_indices.clear();
			}
		}
		geo->attrs_uploaded = true;
	}
}

uint32_t SurfaceCacheWorldRD::acquire_texture(RID p_tex_rid, bool p_srgb) {
	if (!p_tex_rid.is_valid()) {
		return 0u;
	}
	RendererRD::TextureStorage *ts = RendererRD::TextureStorage::get_singleton();
	if (!ts) {
		return 0u;
	}
	RID rd_tex = ts->texture_get_rd_texture(p_tex_rid, p_srgb);
	if (!rd_tex.is_valid() || !device->texture_is_valid(rd_tex)) {
		return 0u;
	}
	const RD::TextureFormat fmt = device->texture_get_format(rd_tex);
	if (fmt.texture_type != RD::TEXTURE_TYPE_2D || (fmt.usage_bits & RD::TEXTURE_USAGE_SAMPLING_BIT) == 0) {
		return 0u;
	}
	if (uint32_t *existing = rd_tex_to_slot.getptr(rd_tex)) {
		texture_slots[*existing].ref_count++;
		return *existing;
	}
	for (uint32_t i = 1; i < texture_slots.size(); ++i) {
		if (texture_slots[i].ref_count == 0) {
			texture_slots[i].rd_texture = rd_tex;
			texture_slots[i].ref_count = 1;
			rd_tex_to_slot.insert(rd_tex, i);
			texture_table_dirty = true;
			return i;
		}
	}
	return 0u;
}

void SurfaceCacheWorldRD::release_texture(uint32_t p_slot) {
	if (p_slot == 0u || p_slot >= texture_slots.size()) {
		return;
	}
	TextureSlot &slot = texture_slots[p_slot];
	if (slot.ref_count <= 0) {
		return;
	}
	if (--slot.ref_count == 0) {
		rd_tex_to_slot.erase(slot.rd_texture);
		slot.rd_texture = dummy_white_tex;
		texture_table_dirty = true;
	}
}

void SurfaceCacheWorldRD::release_instance_textures(Instance &r_state) {
	for (uint32_t slot : r_state.albedo_tex_slots) {
		release_texture(slot);
	}
	for (uint32_t slot : r_state.emission_tex_slots) {
		release_texture(slot);
	}
	r_state.albedo_tex_slots.clear();
	r_state.emission_tex_slots.clear();
}

void SurfaceCacheWorldRD::update_instance_textures(Instance &r_state) {
	release_instance_textures(r_state);
	const Geometry &geo = *r_state.shared;
	const uint32_t count = geo.surfaces.size();
	r_state.albedo_tex_slots.resize(count);
	r_state.emission_tex_slots.resize(count);

	struct SurfaceTexUpload {
		uint32_t albedo_tex = 0;
		uint32_t emission_tex = 0;
		uint32_t flags = 0;
		uint32_t alpha_thresh_bits = 0;
		float uv_scale_x = 1.0f, uv_scale_y = 1.0f, uv_off_x = 0.0f, uv_off_y = 0.0f;
		float alb_inv_r = 0.0f, alb_inv_g = 0.0f, alb_inv_b = 0.0f, detail_strength = 0.0f;
		float em_inv_r = 0.0f, em_inv_g = 0.0f, em_inv_b = 0.0f, uv_density = 0.0f;
	};
	static_assert(sizeof(SurfaceTexUpload) == SURFACE_TEXTURE_BYTES, "SurfaceTexUpload size mismatch");

	LocalVector<SurfaceTexUpload> uploads;
	uploads.resize(count);
	RendererMaterialStorage *ms = RSG::material_storage;

	for (uint32_t s = 0; s < count; ++s) {
		SurfaceTexUpload u;
		const Geometry::Surface &gs = geo.surfaces[s];
		u.uv_density = gs.uv_density;
		float alpha_thresh = 0.5f;
		RID mat = (int(s) < r_state.materials.size()) ? r_state.materials[s] : RID();
		uint32_t a_slot = 0u;
		uint32_t e_slot = 0u;

		if (mat.is_valid() && ms) {
			Variant use_accent = ms->material_get_param(mat, SNAME("use_accent"));
			const bool is_accent = (use_accent.get_type() == Variant::BOOL && bool(use_accent));
			Variant use_style_paint = ms->material_get_param(mat, SNAME("use_style_paint"));
			const bool is_style_paint = (use_style_paint.get_type() == Variant::BOOL && bool(use_style_paint));

			Variant use_alb = ms->material_get_param(mat, SNAME("use_albedo_texture"));
			const bool allow_alb = !is_accent && !is_style_paint && (use_alb.get_type() != Variant::BOOL || bool(use_alb));
			if (allow_alb && gs.has_uv) {
				Variant alb_v = ms->material_get_param(mat, SNAME("albedo_texture"));
				if (alb_v.get_type() != Variant::RID) {
					alb_v = ms->material_get_param(mat, SNAME("texture_albedo"));
				}
				if (alb_v.get_type() == Variant::RID) {
					a_slot = acquire_texture(RID(alb_v), true);
					if (a_slot > 0u) {
						u.flags |= TEX_FLAG_HAS_ALBEDO;
						Variant rma = ms->material_get_param(mat, SNAME("recolor_mask_alpha"));
						if (rma.get_type() == Variant::BOOL && bool(rma)) {
							u.flags |= TEX_FLAG_RECOLOR_MASK_ALPHA;
						}
					}
				}
			}

			Variant use_em = ms->material_get_param(mat, SNAME("use_emission_texture"));
			const bool allow_em = (use_em.get_type() != Variant::BOOL || bool(use_em));
			if (allow_em && gs.has_uv) {
				Variant em_v = ms->material_get_param(mat, SNAME("emission_texture"));
				if (em_v.get_type() != Variant::RID) {
					em_v = ms->material_get_param(mat, SNAME("texture_emission"));
				}
				if (em_v.get_type() == Variant::RID) {
					e_slot = acquire_texture(RID(em_v), true);
					if (e_slot > 0u) {
						u.flags |= TEX_FLAG_HAS_EMISSION;
					}
				}
			}
			// Для покрасочных обоев (paint_paper) привязываем paint_color_map в свободный слот e_slot,
			// чтобы при заливке стены краской узор обоев в зеркале плавно скрывался под краской.
			if (a_slot > 0u && e_slot == 0u) {
				Variant paint_en = ms->material_get_param(mat, SNAME("paint_enabled"));
				if (paint_en.get_type() == Variant::BOOL && bool(paint_en)) {
					Variant pcm = ms->material_get_param(mat, SNAME("paint_color_map"));
					if (pcm.get_type() == Variant::RID) {
						e_slot = acquire_texture(RID(pcm), false);
						if (e_slot > 0u) {
							u.flags |= TEX_FLAG_PAINT_MASK;
						}
					}
				}
			}

			Vector2 uv_scale(1.0f, 1.0f);
			Vector2 uv_offset(0.0f, 0.0f);
			Variant us = ms->material_get_param(mat, SNAME("uv_scale"));
			if (us.get_type() == Variant::VECTOR2) {
				uv_scale = us;
			}
			Variant uo = ms->material_get_param(mat, SNAME("uv_offset"));
			if (uo.get_type() == Variant::VECTOR2) {
				uv_offset = uo;
			}
			uv_scale *= r_state.print_scale;
			uv_offset = uv_offset * r_state.print_scale + r_state.print_offset;
			u.uv_scale_x = uv_scale.x;
			u.uv_scale_y = uv_scale.y;
			u.uv_off_x = uv_offset.x;
			u.uv_off_y = uv_offset.y;
			u.uv_density = gs.uv_density * Math::sqrt(Math::abs(uv_scale.x * uv_scale.y));

			Variant ast = ms->material_get_param(mat, SNAME("alpha_scissor_threshold"));
			if (ast.get_type() == Variant::FLOAT) {
				alpha_thresh = float(ast);
				u.flags |= TEX_FLAG_CUTOUT;
			}
		}

		memcpy(&u.alpha_thresh_bits, &alpha_thresh, 4);
		u.albedo_tex = a_slot;
		u.emission_tex = e_slot;
		r_state.albedo_tex_slots[s] = a_slot;
		r_state.emission_tex_slots[s] = e_slot;
		uploads[s] = u;
	}

	device->buffer_update(buffers[SURFACE_TEXTURES], uint32_t(r_state.first_surface) * SURFACE_TEXTURE_BYTES, uint32_t(count) * SURFACE_TEXTURE_BYTES, uploads.ptr());
}

bool SurfaceCacheWorldRD::ensure_texture_table_ready() {
	bool invalid_found = false;
	for (uint32_t i = 1; i < texture_slots.size(); ++i) {
		TextureSlot &slot = texture_slots[i];
		if (slot.ref_count > 0 && !device->texture_is_valid(slot.rd_texture)) {
			rd_tex_to_slot.erase(slot.rd_texture);
			slot.rd_texture = dummy_white_tex;
			invalid_found = true;
		}
	}
	if (!texture_table_dirty && !invalid_found && material_tex_set.is_valid() && material_tex_set_buffer == buffers[SURFACE_TEXTURES] && device->uniform_set_is_valid(material_tex_set)) {
		return true;
	}
	if (material_tex_set.is_valid() && device->uniform_set_is_valid(material_tex_set)) {
		device->free_rid(material_tex_set);
	}
	material_tex_set = RID();

	mirror_tex_rids.resize(texture_slots.size());
	RD::Uniform u_buf = uniform(0, RD::UNIFORM_TYPE_STORAGE_BUFFER, buffers[SURFACE_TEXTURES]);
	RD::Uniform u_samp = uniform(1, RD::UNIFORM_TYPE_SAMPLER, linear_repeat_sampler);
	RD::Uniform u_tex;
	u_tex.binding = 2;
	u_tex.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
	for (uint32_t i = 0; i < texture_slots.size(); ++i) {
		RID tid = texture_slots[i].rd_texture.is_valid() ? texture_slots[i].rd_texture : dummy_white_tex;
		u_tex.append_id(tid);
		mirror_tex_rids[i] = tid;
	}
	Vector<RD::Uniform> set1;
	set1.push_back(u_buf);
	set1.push_back(u_samp);
	set1.push_back(u_tex);
	material_tex_set = device->uniform_set_create(set1, kernels[MATERIAL].shader, 1);
	if (!material_tex_set.is_valid()) {
		return fail("Surface Cache cannot create material texture descriptor set");
	}
	material_tex_set_buffer = buffers[SURFACE_TEXTURES];
	texture_table_dirty = false;
	++mirror_tex_version;
	return true;
}

void SurfaceCacheWorldRD::capture_material(Instance &state) {
	++counters.captures;
	uint64_t start = OS::get_singleton()->get_ticks_usec();
	if (!material_capture.ensure_allocated(device, capture_dimensions, counters.capture_allocate_ms)) {
		fail("Surface Cache capture allocation failed");
		return;
	}
	Geometry &geometry = *state.shared;
	const int surface_count = int(geometry.surfaces.size());
	material_capture.run(device, kernels[MATERIAL], state.source, state.chart, buffers[MATERIALS], buffers[WORLD_EVENTS], buffers[SURFACE_FLAGS],
			geometry.sample_uv_buffer, material_tex_set,
			state.first_surface, surface_count, geometry.columns, geometry.square, geometry.size, frame, counters.capture_draw_ms);
	state.capture_dirty = false;
	state.capture_serial = ++capture_serial;
	queued_opacity.insert(state.source, state.capture_serial);
	counters.captures_ms += milliseconds(start);
}

bool SurfaceCacheWorldRD::resolve_tlas_instance(const void *p_ctx, RID p_source, AccelerationWorld::InstanceDesc &r_desc) {
	const SurfaceCacheWorldRD *self = static_cast<const SurfaceCacheWorldRD *>(p_ctx);
	Instance *const *found = self->instances.getptr(p_source);
	if (!found) {
		return false;
	}
	const Instance &state = **found;
	r_desc.blas = state.deformed ? state.blas : state.shared->blas;
	r_desc.first_surface = uint32_t(state.first_surface);
	r_desc.transform = state.transform;
	bool opaque = state.opaque.size() == int(state.shared->surfaces.size());
	for (int i = 0; opaque && i < state.opaque.size(); ++i) {
		opaque &= state.opaque[i] != 0;
	}
	r_desc.opaque = opaque;
	r_desc.mask = state.tlas_mask;
	return true;
}

bool SurfaceCacheWorldRD::resolve_emitter(const void *p_ctx, RID p_instance, int p_surface, Transform3D &r_transform, uint32_t &r_surface_index) {
	const SurfaceCacheWorldRD *self = static_cast<const SurfaceCacheWorldRD *>(p_ctx);
	Instance *const *found = self->instances.getptr(p_instance);
	if (!found || !self->acceleration.has_instance(p_instance) || (*found)->capture_serial == 0 || p_surface < 0 || p_surface >= int((*found)->shared->surfaces.size())) {
		return false;
	}
	r_transform = (*found)->transform;
	r_surface_index = uint32_t((*found)->first_surface + p_surface);
	return true;
}

void SurfaceCacheWorldRD::apply_opacity(Instance &state, const PackedByteArray &opaque) {
	if (state.opaque == opaque) {
		return;
	}
	for (int surface = 0; surface < MIN(state.opaque.size(), opaque.size()); ++surface) {
		if (state.opaque[surface] && !opaque[surface]) {
			change_tracker.note(state.source, state.bounds);
			break;
		}
	}
	state.opaque = opaque;
	acceleration.queue_update(state.source);
}

void SurfaceCacheWorldRD::request_opacity() {
	opacity_pending = true;
	in_flight_opacity = std::move(queued_opacity);
	if (device->buffer_get_data_async(buffers[SURFACE_FLAGS], callable_mp(this, &SurfaceCacheWorldRD::receive_opacity), 0, capacities[SURFACE_FLAGS]) != OK) {
		opacity_pending = false;
		in_flight_opacity.clear();
		fail("Cannot read Surface Cache surface opacity asynchronously");
	}
}

void SurfaceCacheWorldRD::receive_opacity(const PackedByteArray &data) {
	opacity_pending = false;
	if (disposed) {
		return;
	}
	const uint64_t data_bytes = uint64_t(data.size());
	for (const KeyValue<RID, uint64_t> &entry : in_flight_opacity) {
		const RID source = entry.key;
		Instance **found = instances.getptr(source);
		// Номер захвата уникален для всего мира, включая повторное добавление того же RID.
		if (!found || (*found)->capture_serial != entry.value) {
			continue;
		}
		Instance &state = **found;
		const int surface_count = int(state.shared->surfaces.size());
		if (state.first_surface < 0 || uint64_t(state.first_surface + surface_count) * 4 > data_bytes) {
			queued_opacity.insert(source, state.capture_serial);
			continue;
		}
		PackedByteArray opaque;
		opaque.resize(surface_count);
		bool any_emissive = false;
		for (int surface = 0; surface < opaque.size(); ++surface) {
			uint32_t flags = 0;
			memcpy(&flags, data.ptr() + uint64_t(state.first_surface + surface) * 4, 4);
			opaque.set(surface, (flags & 1u) == 0u);
			any_emissive |= (flags & 2u) != 0u;
		}
		state.emissive = any_emissive;
		apply_opacity(state, opaque);
	}
	in_flight_opacity.clear();
}

bool SurfaceCacheWorldRD::write_changes() {
	const int64_t resolve_count = world_hash->get("resolve_count");
	LocalVector<float> data;
	uint32_t bytes = 0;
	if (!change_tracker.build(world_seconds, resolve_count, data, bytes)) {
		return true;
	}
	if (bytes > capacities[CHANGES]) {
		capacity_dirty = true;
		if (!ensure_capacity()) {
			return false;
		}
	}
	device->buffer_update(buffers[CHANGES], 0, bytes, data.ptr());
	return true;
}

bool SurfaceCacheWorldRD::write_moved_groups() {
	if (moved_builder.is_empty()) {
		frame_moved_counts = Vector2i();
		if (uploaded_moved_groups > 0) {
			device->buffer_clear(buffers[MOVED_GROUPS], 0, MovedGroupsBuilder::HEADER_BYTES);
			uploaded_moved_groups = 0;
		}
		return true;
	}
	uint32_t groups = 0, nodes = 0;
	moved_builder.build(moved_bytes, groups, nodes);
	if (moved_bytes.size() > capacities[MOVED_GROUPS]) {
		capacity_dirty = true;
		if (!ensure_capacity()) {
			return false;
		}
	}
	device->buffer_update(buffers[MOVED_GROUPS], 0, moved_bytes.size(), moved_bytes.ptr());
	frame_moved_counts = Vector2i(int(groups), int(nodes));
	uploaded_moved_groups = groups;
	return true;
}

void SurfaceCacheWorldRD::upload_lights() {
	PackedByteArray data = light_store.build_gpu_buffer();
	device->buffer_update(buffers[LIGHTS], 0, data.size(), data.ptr());
}

void SurfaceCacheWorldRD::remove_instance(RID source) {
	deferred_recaptures.erase(source);
	pending_settle_rebuilds.erase(source);
	queued_opacity.erase(source);
	in_flight_opacity.erase(source);
	Instance *state = instances[source];
	const int surface_count = int(state->shared->surfaces.size());
	release_instance_textures(*state);
	acceleration.remove(source);
	change_tracker.note(source, state->bounds);
	if (!disposed && device) {
		if (state->emissive) {
			emission_change_pending = true;
		}
		if (state->first_surface >= 0 && surface_count > 0) {
			const uint32_t mat_offset = uint32_t(state->first_surface) * MATERIAL_BYTES;
			const uint32_t mat_bytes = uint32_t(surface_count) * MATERIAL_BYTES;
			if (buffers[MATERIALS].is_valid() && mat_offset + mat_bytes <= capacities[MATERIALS]) {
				device->buffer_clear(buffers[MATERIALS], mat_offset, mat_bytes);
			}
			const uint32_t tex_offset = uint32_t(state->first_surface) * SURFACE_TEXTURE_BYTES;
			const uint32_t tex_bytes = uint32_t(surface_count) * SURFACE_TEXTURE_BYTES;
			if (buffers[SURFACE_TEXTURES].is_valid() && tex_offset + tex_bytes <= capacities[SURFACE_TEXTURES]) {
				device->buffer_clear(buffers[SURFACE_TEXTURES], tex_offset, tex_bytes);
			}
			const uint32_t flag_offset = uint32_t(state->first_surface) * 4;
			const uint32_t flag_bytes = uint32_t(surface_count) * 4;
			if (buffers[SURFACE_FLAGS].is_valid() && flag_offset + flag_bytes <= capacities[SURFACE_FLAGS]) {
				device->buffer_clear(buffers[SURFACE_FLAGS], flag_offset, flag_bytes);
			}
		}
	}
	RenderingServer::get_singleton()->instance_set_surface_cache_ids(source, PackedInt32Array());
	triangle_total -= state->triangle_count;
	surface_ranges.release(state->first_surface, surface_count);
	if (!state->vertices.is_empty()) {
		geometry_buffer_bytes -= state->shared->vertex_bytes;
	}
	if (state->blas.is_valid()) {
		device->free_rid(state->blas);
	}
	for (RID rid : state->vertices) {
		device->free_rid(rid);
	}
	RenderingServer::get_singleton()->free_rid(state->chart);
	instances.erase(source);
	if (--state->shared->references == 0) {
		release_geometry(state->shared);
	}
	memdelete(state);
	capacity_dirty = true;
}

void SurfaceCacheWorldRD::release_geometry(Geometry *geometry) {
	for (const Geometry::Surface &gs : geometry->surfaces) {
		if (gs.attr_offset >= 0) {
			attr_ranges.release(gs.attr_offset, MAX(1, gs.vertices));
		}
		if (gs.index_offset >= 0) {
			index_ranges.release(gs.index_offset, MAX(3, gs.triangles * 3));
		}
	}
	if (geometry->sample_uv_buffer.is_valid()) {
		device->free_rid(geometry->sample_uv_buffer);
	}
	if (geometry->blas.is_valid()) {
		device->free_rid(geometry->blas);
	}
	for (RID rid : geometry->vertices) {
		device->free_rid(rid);
	}
	for (RID rid : geometry->indices) {
		device->free_rid(rid);
	}
	if (geometries.erase(geometry->key)) {
		geometry_buffer_bytes -= geometry->buffer_bytes;
	}
	memdelete(geometry);
}

void SurfaceCacheWorldRD::publish_snapshot() {
	const uint64_t hash_bytes = uint64_t(world_hash->call("buffer_bytes"));
	const uint64_t view_bytes = uint64_t(gather->get("resource_bytes"));
	MutexLock lock(state_mutex);
	snapshot.initialized = initialized;
	snapshot.instance_count = int(instances.size());
	snapshot.pending_geometry = pending_geometry.size();
	snapshot.pending_captures = deferred_recaptures.size();
	snapshot.pending_opacity = queued_opacity.size() + in_flight_opacity.size();
	snapshot.surface_extent = surface_ranges.extent;
	snapshot.triangle_total = triangle_total;
	snapshot.world_frames = frame;
	snapshot.active_emitters = light_store.emitter_count();
	snapshot.cpu_submit_ms = cpu_submit_ms;
	snapshot.gpu_buffer_bytes = scene_buffer_bytes + geometry_buffer_bytes + hash_bytes;
	snapshot.capture_texture_bytes = material_capture.allocated_bytes();
	snapshot.geometry_bytes = geometry_buffer_bytes;
	snapshot.world_hash_bytes = hash_bytes;
	snapshot.gather_bytes = view_bytes;
	snapshot.view_resource_ms = view_resource_ms;
	snapshot.counters = counters;
	for (int i = 0; i < BUFFER_COUNT; ++i) {
		snapshot.capacities[i] = capacities[i];
		snapshot.buffers[i] = buffers[i];
	}
	snapshot.tlas = acceleration.get_tlas();
	snapshot.world_hash = world_hash;
	snapshot.gather = gather;
}

bool SurfaceCacheWorldRD::has_error() const {
	MutexLock lock(state_mutex);
	return !error.is_empty();
}

String SurfaceCacheWorldRD::get_error() const {
	MutexLock lock(state_mutex);
	return error;
}

bool SurfaceCacheWorldRD::fail(const String &message) {
	RenderingServer::get_singleton()->scenario_set_surface_cache_buffers(scenario, TypedArray<RID>());
	{
		MutexLock lock(state_mutex);
		error = message;
	}
	ERR_PRINT(message);
	return false;
}

void SurfaceCacheWorldRD::mark(const String &name, bool boundary) {
	if (bool(profile->get("gpu_markers")) || (boundary && measure_gpu_time.load(std::memory_order_relaxed))) {
		device->capture_timestamp(name);
	}
}

void SurfaceCacheWorldRD::read_gpu_time() {
	uint64_t total = 0, begin = 0;
	bool active = false;
	for (uint32_t i = 0; i < device->get_captured_timestamps_count(); ++i) {
		String name = device->get_captured_timestamp_name(i);
		if (name == "SurfaceCache update begin" || name.begins_with("SurfaceCache gather begin ")) {
			begin = device->get_captured_timestamp_gpu_time(i);
			active = true;
		} else if (active && (name == "SurfaceCache tlas end" || name.begins_with("SurfaceCache gather end "))) {
			total += device->get_captured_timestamp_gpu_time(i) - begin;
			active = false;
		}
	}
	gpu_time_ms.store(double(total) / 1000000.0, std::memory_order_relaxed);
}

Dictionary SurfaceCacheWorldRD::get_metrics() const {
	MutexLock lock(state_mutex);
	Dictionary result;
	if (!snapshot.initialized) {
		return result;
	}
	result["instances"] = snapshot.instance_count;
	result["pending_geometry"] = snapshot.pending_geometry;
	result["pending_captures"] = snapshot.pending_captures;
	result["pending_opacity"] = snapshot.pending_opacity;
	result["surfaces"] = snapshot.surface_extent;
	result["triangles"] = snapshot.triangle_total;
	result["world_frames"] = snapshot.world_frames;
	result["emitters"] = snapshot.active_emitters;
	result["cpu_submit_ms"] = snapshot.cpu_submit_ms;
	result["gpu_buffer_bytes"] = snapshot.gpu_buffer_bytes;
	result["capture_texture_bytes"] = snapshot.capture_texture_bytes;
	result["tracked_gpu_bytes"] = snapshot.gpu_buffer_bytes + snapshot.capture_texture_bytes + snapshot.gather_bytes;
	return result;
}

Dictionary SurfaceCacheWorldRD::get_operations() const {
	MutexLock lock(state_mutex);
	Dictionary result;
	result["captures"] = snapshot.counters.captures;
	result["geometry_updates"] = snapshot.counters.geometry_updates;
	result["blas_builds"] = snapshot.counters.blas_builds;
	result["blas_refits"] = snapshot.counters.blas_refits;
	result["tlas_builds"] = snapshot.counters.tlas_builds;
	result["tlas_refits"] = snapshot.counters.tlas_refits;
	result["layouts"] = snapshot.counters.layouts;
	return result;
}

Dictionary SurfaceCacheWorldRD::get_operation_ms() const {
	MutexLock lock(state_mutex);
	Dictionary result;
	result["frame"] = snapshot.counters.frame_ms;
	result["layouts"] = snapshot.counters.layouts_ms;
	result["captures"] = snapshot.counters.captures_ms;
	result["tlas_builds"] = snapshot.counters.tlas_ms;
	result["gather"] = snapshot.counters.gather_ms;
	result["initialize"] = snapshot.counters.initialize_ms;
	result["mesh_read"] = snapshot.counters.mesh_read_ms;
	result["mesh_layout"] = snapshot.counters.mesh_layout_ms;
	result["mesh_pack"] = snapshot.counters.mesh_pack_ms;
	result["capture_mesh"] = snapshot.counters.capture_mesh_ms;
	result["capture_allocate"] = snapshot.counters.capture_allocate_ms;
	result["capture_draw"] = snapshot.counters.capture_draw_ms;
	result["mesh_prepare"] = snapshot.counters.mesh_prepare_ms;
	result["blas_create_build"] = snapshot.counters.blas_ms;
	result["buffer_capacity"] = snapshot.counters.capacity_ms;
	result["queue_selection"] = snapshot.counters.queue_selection_ms;
	result["surface_upload"] = snapshot.counters.surface_upload_ms;
	result["attribute_upload"] = snapshot.counters.attribute_upload_ms;
	result["change_upload"] = snapshot.counters.change_upload_ms;
	result["geometry_upload"] = snapshot.counters.geometry_ms;
	result["view_resources"] = snapshot.view_resource_ms;
	return result;
}

Dictionary SurfaceCacheWorldRD::buffer_report() const {
	MutexLock lock(state_mutex);
	Dictionary result;
	for (int i = 0; i < BUFFER_COUNT; ++i) {
		result[buffer_names[i]] = snapshot.capacities[i];
	}
	result["capture"] = snapshot.capture_texture_bytes;
	result["world_hash"] = snapshot.world_hash_bytes;
	result["geometry"] = snapshot.geometry_bytes;
	result["gather"] = snapshot.gather_bytes;
	return result;
}

Dictionary SurfaceCacheWorldRD::get_probe_instances() const {
	ERR_FAIL_COND_V(!RenderingServer::get_singleton()->is_on_render_thread(), Dictionary());
	Dictionary result;
	for (const KeyValue<RID, Instance *> &entry : instances) {
		const Instance &state = *entry.value;
		Dictionary info;
		info["base"] = state.base;
		info["transform"] = state.transform;
		info["first_surface"] = state.first_surface;
		info["triangles"] = state.triangle_count;
		info["deformed"] = state.deformed;
		info["opaque"] = state.opaque;
		info["emissive"] = state.emissive;
		result[entry.key] = info;
	}
	return result;
}

Dictionary SurfaceCacheWorldRD::get_probe_resources() const {
	MutexLock lock(state_mutex);
	Dictionary resources, result;
	for (int i = 0; i < BUFFER_COUNT; ++i) {
		resources[buffer_names[i]] = snapshot.buffers[i];
	}
	result["buffers"] = resources;
	result["tlas"] = snapshot.tlas;
	result["hash"] = snapshot.world_hash;
	result["gather"] = snapshot.gather;
	return result;
}

void SurfaceCacheWorldRD::dispose() {
	if (disposed) {
		return;
	}
	disposed = true;
	gpu_time_ms.store(0.0, std::memory_order_relaxed);
	RenderingServer *server = RenderingServer::get_singleton();
	server->scenario_set_surface_cache_callback(scenario, Callable());
	server->scenario_set_surface_cache_view_callback(scenario, Callable());
	if (gather.is_valid()) {
		gather->call("dispose");
	}
	if (world_hash.is_valid()) {
		world_hash->call("dispose");
	}
	material_capture.free_resources(device);
	server->scenario_set_surface_cache_buffers(scenario, TypedArray<RID>());
	pending_geometry.clear();
	deferred_recaptures.clear();
	pending_settle_rebuilds.clear();
	queued_opacity.clear();
	in_flight_opacity.clear();
	while (!instances.is_empty()) {
		remove_instance(instances.begin()->key);
	}
	if (device) {
		if (material_tex_set.is_valid() && device->uniform_set_is_valid(material_tex_set)) {
			device->free_rid(material_tex_set);
		}
		material_tex_set = RID();
		material_tex_set_buffer = RID();
		mirror_tex_rids.clear();
		texture_slots.clear();
		rd_tex_to_slot.clear();
		if (linear_repeat_sampler.is_valid()) {
			device->free_rid(linear_repeat_sampler);
			linear_repeat_sampler = RID();
		}
		if (dummy_white_tex.is_valid()) {
			device->free_rid(dummy_white_tex);
			dummy_white_tex = RID();
		}
		for (RID &rid : buffers) {
			if (rid.is_valid()) {
				device->free_rid(rid);
				rid = RID();
			}
		}
		for (Kernel &kernel : kernels) {
			kernel.dispose();
		}
		acceleration.clear(device);
	}
	MutexLock lock(state_mutex);
	snapshot = Snapshot();
}
