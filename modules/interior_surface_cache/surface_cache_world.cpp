// lestoroer#gi
#include "surface_cache_world.h"
#include "surface_cache_geometry.h"

#include "core/io/json.h"
#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "servers/rendering/renderer_compositor.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h"
#include "servers/rendering/rendering_server.h"
#include "servers/rendering/rendering_server_globals.h"

#include <cstring>

using namespace SurfaceCache;

std::atomic<bool> SurfaceCacheWorldRD::measure_gpu_time{ false };
std::atomic<double> SurfaceCacheWorldRD::gpu_time_ms{ 0.0 };

static const char *buffer_names[] = { "surfaces", "materials", "lights", "world_events", "surface_flags", "changes" };
static constexpr uint32_t WORLD_EVENTS_BYTES = 16, EVENT_NEVER = 0xFFFFFFFF;
static constexpr uint32_t MATERIAL_BYTES = 64, SURFACE_BYTES = 16;
static constexpr uint32_t PAGE_BYTES = 2097152;
static constexpr double STARTUP_BUDGET_MS = 33.0, UPDATE_BUDGET_MS = 4.0;
static constexpr int UPDATE_CAPTURE_LIMIT = 4;
static constexpr uint32_t RAY_GEOMETRY_BITS = RD::BUFFER_CREATION_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT;
static constexpr uint32_t POSED_VERTEX_BITS = RD::BUFFER_CREATION_AS_STORAGE_BIT | RAY_GEOMETRY_BITS;

static uint32_t round_up(uint32_t value, uint32_t step) {
	return ((value + step - 1) / step) * step;
}
static uint32_t page_size(uint32_t size) {
	return round_up(size, size > PAGE_BYTES ? PAGE_BYTES : 16);
}
static String geometry_key(const RenderingServerTypes::SurfaceCacheChange &change) {
	return vformat("%s/%d/%s", change.base, change.mesh_revision, change.surface_sides);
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
	ClassDB::bind_static_method(get_class_static(), D_METHOD("set_measure_gpu_time", "enabled"), &SurfaceCacheWorldRD::set_measure_gpu_time);
	ClassDB::bind_static_method(get_class_static(), D_METHOD("get_gpu_time_ms"), &SurfaceCacheWorldRD::get_gpu_time_ms);
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "error"), "", "get_error");
	ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "metrics"), "", "get_metrics");
	ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "operations"), "", "get_operations");
	ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "operation_ms"), "", "get_operation_ms");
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
	if (!bool(world_hash->call("initialize", device))) {
		return fail(world_hash->get("error"));
	}
	const double change_seconds = world_hash->get("CHANGE_SECONDS");
	const double change_margin = world_hash->get("CHANGE_MARGIN");
	if (change_seconds <= 0 || change_margin <= 0 || world_hash->get("resolve_count").get_type() != Variant::INT) {
		return fail("Surface Cache world hash does not declare CHANGE_SECONDS, CHANGE_MARGIN and resolve_count");
	}
	change_tracker.configure(change_seconds, change_margin);
	world_hash_buffer_bytes = uint64_t(MAX(int64_t(world_hash->call("buffer_bytes")), int64_t(0)));
	String gather_failure;
	if (!bool(call_script(gather.ptr(), SNAME("initialize"), gather_failure, device, world_hash))) {
		return fail(gather_failure.is_empty() ? String(gather->get("error")) : gather_failure);
	}
	dummy = device->storage_buffer_create(64);
	device->buffer_clear(dummy, 0, 64);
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
	frame_moves.clear();
	const int capture_limit = frame > 0 ? UPDATE_CAPTURE_LIMIT : INT_MAX;
	const double budget_ms = frame > 0 ? UPDATE_BUDGET_MS : STARTUP_BUDGET_MS;
	Vector<RenderingServerTypes::SurfaceCacheChange> changes = take_changes();
	struct Pending {
		int index;
		real_t distance;
		bool operator<(const Pending &p_other) const { return distance < p_other.distance; }
	};
	LocalVector<Pending> pending;
	LocalVector<int> selected_indices;
	for (int i = 0; i < changes.size(); ++i) {
		const RenderingServerTypes::SurfaceCacheChange &change = changes[i];
		ChangeKind kind = change_kind(change);
		if (kind == ADD || kind == REPLACE || (kind == RECAPTURE && !instances[change.instance]->deformed)) {
			pending.push_back({ i, has_view ? change.bounds.get_center().distance_squared_to(view_origin) : real_t(0) });
		} else {
			selected_indices.push_back(i);
		}
	}
	pending.sort();
	int captures = 0;
	double estimate_ms = 0;
	HashSet<RID> estimated;
	for (const Pending &entry : pending) {
		const RenderingServerTypes::SurfaceCacheChange &change = changes[entry.index];
		ChangeKind kind = change_kind(change);
		const String key = geometry_key(change);
		const bool prepares = (kind == ADD || kind == REPLACE) && !geometries.has(key) && !unsupported_geometries.has(key) && !estimated.has(change.base);
		if (captures == capture_limit || (captures > 0 && prepares && estimate_ms >= budget_ms)) {
			deferred_changes.insert(change.instance, change);
			continue;
		}
		++captures;
		if (prepares) {
			estimated.insert(change.base);
			estimate_ms += triangle_count(change.base) * prepare_ms_per_triangle;
		}
		selected_indices.push_back(entry.index);
	}
	HashMap<RID, Vector<RenderingServerTypes::SurfaceData>> sources;
	{
		RenderingServer *server = RenderingServer::get_singleton();
		for (int index : selected_indices) {
			const RenderingServerTypes::SurfaceCacheChange &change = changes[index];
			ChangeKind kind = change_kind(change);
			if (kind != ADD && kind != REPLACE) {
				continue;
			}
			const String key = geometry_key(change);
			if (sources.has(change.base) || geometries.has(key) || unsupported_geometries.has(key)) {
				continue;
			}
			ScopeTimer read_timer(counters.mesh_read_ms);
			ScopeTimer layout_timer(counters.layouts_ms);
			Vector<RenderingServerTypes::SurfaceData> &surfaces = sources[change.base];
			for (int surface = 0; surface < server->mesh_get_surface_count(change.base); ++surface) {
				surfaces.push_back(RendererRD::MeshStorage::get_singleton()->mesh_get_surface(change.base, surface, false));
			}
		}
	}
	bool geometry_changed = false;
	LocalVector<Instance *> dirty;
	for (int index : selected_indices) {
		const RenderingServerTypes::SurfaceCacheChange &change = changes[index];
		RID source = change.instance;
		ChangeKind kind = change_kind(change);
		if (kind == REMOVE) {
			if (instances.has(source)) {
				remove_instance(source);
				geometry_changed = true;
			}
			if (light_store.remove_light(source)) {
				capacity_dirty = true;
			}
			continue;
		}
		if (kind == LIGHT) {
			if (light_store.upsert_light(source, change)) {
				capacity_dirty = true;
			}
			continue;
		}
		if (change.shader_displacement) {
			WARN_PRINT_ONCE("Surface Cache: skipping instance with shader vertex displacement; use mesh, skin or morph geometry.");
			if (instances.has(source)) {
				remove_instance(source);
				geometry_changed = true;
			}
			continue;
		}
		if (kind == ADD) {
			AddResult added = add_instance(change, sources);
			if (added == ADD_FAILED) {
				return;
			}
			if (added == ADD_SKIPPED) {
				continue;
			}
			geometry_changed = true;
		} else {
			Instance &state = *instances[source];
			change_tracker.note(source, state.bounds.merge(change.bounds));
			state.bounds = change.bounds;
			if (kind == REPLACE) {
				remove_instance(source);
				geometry_changed = true;
				AddResult added = add_instance(change, sources);
				if (added == ADD_FAILED) {
					return;
				}
				if (added == ADD_SKIPPED) {
					continue;
				}
			} else {
				if (kind == RECAPTURE) {
					state.capture_dirty = true;
				}
				if (!state.transform.is_equal_approx(change.transform)) {
					Dictionary move;
					move["from"] = state.transform;
					move["to"] = change.transform;
					move["bounds"] = change.bounds;
					frame_moves.push_back(move);
				}
				state.transform = change.transform;
				const uint32_t bits = change.changes;
				state.geometry_dirty |= (bits & (RenderingServerTypes::SURFACE_CACHE_DIRTY_TRANSFORM | RenderingServerTypes::SURFACE_CACHE_DIRTY_POSE)) != 0;
				state.pose_dirty |= (bits & RenderingServerTypes::SURFACE_CACHE_DIRTY_POSE) != 0;
				if (state.geometry_dirty) {
					acceleration.queue_update(source);
					geometry_changed = true;
				}
			}
		}
		dirty.push_back(instances[source]);
	}
	if (instances.is_empty()) {
		RenderingServer::get_singleton()->scenario_set_surface_cache_buffers(scenario, TypedArray<RID>());
		acceleration.clear(device);
		return;
	}
	if (!ensure_capacity()) {
		return;
	}
	const uint32_t world_milliseconds = uint32_t(uint64_t(world_seconds * 1000.0));
	device->buffer_update(buffers[WORLD_EVENTS], 0, sizeof(world_milliseconds), &world_milliseconds);
	mark("SurfaceCache update begin", true);
	for (Instance *state : dirty) {
		if (!state->surfaces_written) {
			write_surfaces(*state);
		}
		if (state->geometry_dirty) {
			update_geometry(*state);
		}
		if (state->capture_dirty) {
			capture_material(*state);
		}
		if (has_error()) {
			return;
		}
	}
	material_capture.free_if_idle(device, frame);
	if (opacity_requested && !opacity_pending) {
		request_opacity();
	}
	mark("SurfaceCache capture end");
	if (geometry_changed || !acceleration.is_valid() || acceleration.has_pending_updates()) {
		if (!acceleration.rebuild(device, &SurfaceCacheWorldRD::resolve_tlas_instance, this, counters.tlas_ms, counters.tlas_builds)) {
			fail("Surface Cache TLAS update failed");
			return;
		}
	}
	mark("SurfaceCache tlas end", true);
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
	if (!write_changes()) {
		return;
	}
	TypedArray<PackedByteArray> light_changes;
	bool sun_or_sky_changed = false;
	light_store.consume_changes(light_changes, sun_or_sky_changed);
	world_hash->call("note_changes", objects_changed, light_changes, sun_or_sky_changed);
	if (frame == 0 && deferred_changes.is_empty()) {
		fit_capacity();
	}
	if (frame > 0 || deferred_changes.is_empty()) {
		++frame;
	}
}

int SurfaceCacheWorldRD::triangle_count(RID p_base) const {
	RendererRD::MeshStorage *storage = RendererRD::MeshStorage::get_singleton();
	int corners = 0;
	for (int surface = 0; surface < storage->mesh_get_surface_count(p_base); ++surface) {
		corners += storage->mesh_surface_get_vertices_drawn_count(storage->mesh_get_surface(p_base, uint32_t(surface)));
	}
	return corners / 3;
}

Vector<RenderingServerTypes::SurfaceCacheChange> SurfaceCacheWorldRD::take_changes() {
	Vector<RenderingServerTypes::SurfaceCacheChange> fresh;
	Vector<RenderingServerTypes::SurfaceCacheChange> polled = RenderingServer::get_singleton()->scenario_surface_cache_poll(scenario);
	for (int i = 0; i < polled.size(); ++i) {
		RenderingServerTypes::SurfaceCacheChange change = polled[i];
		if (change.active && deferred_changes.has(change.instance)) {
			change.changes |= deferred_changes[change.instance].changes;
			deferred_changes[change.instance] = change;
		} else {
			deferred_changes.erase(change.instance);
			fresh.push_back(change);
		}
	}
	Vector<RenderingServerTypes::SurfaceCacheChange> result;
	result.reserve(deferred_changes.size() + fresh.size());
	for (const KeyValue<RID, RenderingServerTypes::SurfaceCacheChange> &entry : deferred_changes) {
		result.push_back(entry.value);
	}
	deferred_changes.clear();
	result.append_array(fresh);
	return result;
}

SurfaceCacheWorldRD::ChangeKind SurfaceCacheWorldRD::change_kind(const RenderingServerTypes::SurfaceCacheChange &change) const {
	if (!change.active) {
		return REMOVE;
	}
	if (change.type == RSE::INSTANCE_LIGHT) {
		return LIGHT;
	}
	if (!instances.has(change.instance)) {
		return ADD;
	}
	const Instance &state = *instances[change.instance];
	if (state.base != change.base || state.mesh_revision != change.mesh_revision || state.sides != change.surface_sides) {
		return REPLACE;
	}
	const uint32_t bits = change.changes;
	constexpr uint32_t MOVE_OR_POSE_MASK = RenderingServerTypes::SURFACE_CACHE_DIRTY_TRANSFORM | RenderingServerTypes::SURFACE_CACHE_DIRTY_POSE;
	if ((bits & ~MOVE_OR_POSE_MASK) == 0 && state.capture_serial > 0 && !state.capture_dirty && (state.deformed || bits == RenderingServerTypes::SURFACE_CACHE_DIRTY_TRANSFORM)) {
		return MOVE_OR_POSE;
	}
	return RECAPTURE;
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
	TypedArray<RID> scene;
	for (Buffer buffer : { SURFACES, MATERIALS, LIGHTS }) {
		scene.push_back(buffers[buffer]);
	}
	Vector2 taa_jitter;
	if (const RenderSceneDataRD *scene_data = Object::cast_to<RenderSceneDataRD>(data->get_render_scene_data())) {
		taa_jitter = scene_data->taa_jitter;
	}
	String gather_error;
	Variant texture = call_script(gather.ptr(), SNAME("render"), gather_error, data, profile, scene, acceleration.get_tlas(), buffers[WORLD_EVENTS], buffers[CHANGES], light_store.total_count(), light_store.emitter_count(), frame_moves, RSG::rasterizer->get_frame_delta_time(), taa_jitter);
	counters.gather_ms += milliseconds(start);
	view_resource_ms = double(gather->get("resource_ms"));
	{
		MutexLock lock(state_mutex);
		snapshot.counters.gather_ms = counters.gather_ms;
		snapshot.view_resource_ms = view_resource_ms;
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

RID SurfaceCacheWorldRD::build_blas(const LocalVector<RID> &p_vertices, const Geometry &p_geometry, bool p_build) {
	LocalVector<AccelerationWorld::SurfaceDesc> surfaces;
	surfaces.reserve(p_vertices.size());
	for (uint32_t i = 0; i < p_vertices.size(); ++i) {
		surfaces.push_back({ p_vertices[i], p_geometry.indices[i], uint32_t(p_geometry.surfaces[i].vertices), uint32_t(p_geometry.surfaces[i].triangles) });
	}
	RID blas = AccelerationWorld::create_blas(device, surfaces, p_build, counters.blas_ms, counters.blas_builds);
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
		prepared_triangles += triangle_count(change.base);
		prepare_ms_per_triangle = counters.mesh_prepare_ms / MAX(prepared_triangles, int64_t(1));
		Dictionary layout = prepared["layout"];
		Geometry *geometry = memnew(Geometry);
		geometry->key = key;
		geometry->mesh = prepared["mesh"];
		geometry->size = layout["size"];
		geometry->square = layout["capture_size"];
		geometry->columns = geometry->size.x / geometry->square;
		TypedArray<PackedByteArray> vertex_data = prepared["vertex_data"];
		TypedArray<PackedByteArray> index_data = prepared["index_data"];
		Array layout_surfaces = layout["surfaces"];
		for (int i = 0; i < vertex_data.size(); ++i) {
			const int index_size = Dictionary(layout_surfaces[i])["index_size"];
			geometry->surfaces.push_back({ int(PackedByteArray(index_data[i]).size() / (3 * index_size)), int(PackedByteArray(vertex_data[i]).size() / 12) });
		}
		geometry->vertices = vertex_buffers(vertex_data);
		geometry->indices = index_buffers(index_data, *geometry);
		geometry->blas = build_blas(geometry->vertices, *geometry);
		if (!geometry->blas.is_valid()) {
			for (RID rid : geometry->vertices) {
				device->free_rid(rid);
			}
			for (RID rid : geometry->indices) {
				device->free_rid(rid);
			}
			memdelete(geometry);
			return ADD_FAILED;
		}
		capture_dimensions = capture_dimensions.max(geometry->size);
		geometries.insert(key, geometry);
	}
	Geometry &geometry = *geometries[key];
	++geometry.references;
	Instance *state = memnew(Instance);
	state->generation = ++next_generation;
	state->mesh_revision = change.mesh_revision;
	state->sides = change.surface_sides;
	state->bounds = change.bounds;
	state->base = change.base;
	state->source = change.instance;
	state->transform = change.transform;
	state->shared = &geometry;
	state->deformed = change.deformed;
	if (change.deformed) {
		state->vertices = copy_vertex_buffers(geometry);
		state->blas = build_blas(state->vertices, geometry, false);
		if (!state->blas.is_valid()) {
			for (RID rid : state->vertices) {
				device->free_rid(rid);
			}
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
	marker.push_back(1);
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
			device->buffer_update(replacement, 4, sizeof(EVENT_NEVER), &EVENT_NEVER);
		}
		buffers[i] = replacement;
		capacities[i] = size;
	}
	world_hash_buffer_bytes = uint64_t(MAX(int64_t(world_hash->call("buffer_bytes")), int64_t(0)));
	buffer_memory_bytes = world_hash_buffer_bytes;
	for (uint32_t size : capacities) {
		buffer_memory_bytes += size;
	}
	capacity_dirty = false;
	return true;
}

void SurfaceCacheWorldRD::required_sizes(uint32_t *r_sizes) const {
	const uint32_t surfaces = Math::nearest_power_of_2_templated(MAX(1u, uint32_t(surface_ranges.extent)));
	const uint32_t sizes[BUFFER_COUNT] = {
		surfaces * SURFACE_BYTES,
		surfaces * MATERIAL_BYTES,
		light_store.required_bytes(),
		WORLD_EVENTS_BYTES,
		MAX(16u, surfaces * 4),
		change_tracker.required_bytes()
	};
	memcpy(r_sizes, sizes, sizeof(sizes));
}

void SurfaceCacheWorldRD::fit_capacity() {
	ScopeTimer timer(counters.capacity_ms);
	uint32_t sizes[BUFFER_COUNT];
	required_sizes(sizes);
	for (int i = 0; i < BUFFER_COUNT; ++i) {
		const uint32_t size = page_size(sizes[i]);
		if (!buffers[i].is_valid() || capacities[i] <= size) {
			continue;
		}
		RID replacement = device->storage_buffer_create(size);
		if (!replacement.is_valid()) {
			fail(String("Cannot allocate Surface Cache buffer: ") + buffer_names[i]);
			return;
		}
		device->buffer_copy(buffers[i], replacement, 0, 0, size);
		device->free_rid(buffers[i]);
		buffers[i] = replacement;
		capacities[i] = size;
	}
	world_hash_buffer_bytes = uint64_t(MAX(int64_t(world_hash->call("buffer_bytes")), int64_t(0)));
	buffer_memory_bytes = world_hash_buffer_bytes;
	for (uint32_t size : capacities) {
		buffer_memory_bytes += size;
	}
}

void SurfaceCacheWorldRD::update_geometry(Instance &state) {
	ScopeTimer timer(counters.geometry_ms);
	++counters.geometry_updates;
	state.geometry_dirty = false;
	if (!state.deformed || !state.pose_dirty) {
		return;
	}
	Geometry &geometry = *state.shared;
	for (uint32_t surface = 0; surface < geometry.surfaces.size(); ++surface) {
		Dictionary pose = RenderingServer::get_singleton()->instance_get_deformed_surface(state.source, surface);
		if (pose.is_empty()) {
			continue;
		}
		RID set = cached_buffers(kernels[POSE], { RID(pose["vertex_buffer"]), state.vertices[surface] });
		const int32_t push[] = { geometry.surfaces[surface].vertices, int(pose["vertex_stride_words"]), 0, 0 };
		kernels[POSE].elements(set, push, sizeof(push), geometry.surfaces[surface].vertices);
	}
	device->blas_build(state.blas);
	++counters.blas_builds;
	state.pose_dirty = false;
}

void SurfaceCacheWorldRD::write_surfaces(Instance &state) {
	Geometry &geometry = *state.shared;
	for (uint32_t surface = 0; surface < geometry.surfaces.size(); ++surface) {
		const int32_t mapping[] = { state.sides[surface], 0, 0, 0 };
		device->buffer_update(buffers[SURFACES], (state.first_surface + surface) * SURFACE_BYTES, sizeof(mapping), mapping);
	}
	state.surfaces_written = true;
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
			state.first_surface, surface_count, geometry.columns, geometry.square, geometry.size, frame, counters.capture_draw_ms);
	state.capture_dirty = false;
	state.capture_serial = ++capture_serial;
	Array pending;
	pending.push_back(state.source);
	pending.push_back(state.generation);
	opacity_states.push_back(pending);
	opacity_requested = true;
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

void SurfaceCacheWorldRD::request_opacity() {
	opacity_requested = false;
	opacity_pending = true;
	Callable callback = callable_mp(this, &SurfaceCacheWorldRD::receive_opacity).bind(capture_serial, opacity_states);
	if (device->buffer_get_data_async(buffers[SURFACE_FLAGS], callback, 0, capacities[SURFACE_FLAGS]) != OK) {
		fail("Cannot read Surface Cache surface opacity asynchronously");
	}
	opacity_states = Array();
}

void SurfaceCacheWorldRD::receive_opacity(const PackedByteArray &data, uint64_t serial, const Array &states) {
	opacity_pending = false;
	if (disposed) {
		return;
	}
	const uint64_t data_bytes = uint64_t(data.size());
	for (int i = 0; i < states.size(); ++i) {
		Array entry = states[i];
		RID source = entry[0];
		if (!instances.has(source)) {
			continue;
		}
		Instance &state = *instances[source];
		if (state.generation != uint64_t(entry[1]) || state.capture_serial > serial || state.opacity_serial >= state.capture_serial) {
			continue;
		}
		const int surface_count = int(state.shared->surfaces.size());
		if (state.first_surface < 0 || uint64_t(state.first_surface + surface_count) * 4 > data_bytes) {
			opacity_requested = true;
			Array retry;
			retry.push_back(source);
			retry.push_back(state.generation);
			opacity_states.push_back(retry);
			continue;
		}
		state.opacity_serial = state.capture_serial;
		PackedByteArray opaque;
		opaque.resize(surface_count);
		bool lost = false;
		bool any_emissive = false;
		for (int surface = 0; surface < opaque.size(); ++surface) {
			uint32_t flags = 0;
			memcpy(&flags, data.ptr() + uint64_t(state.first_surface + surface) * 4, 4);
			opaque.set(surface, (flags & 1u) == 0u);
			any_emissive |= (flags & 2u) != 0u;
			lost |= surface < state.opaque.size() && state.opaque[surface] == 1 && opaque[surface] == 0;
		}
		state.emissive = any_emissive;
		if (opaque != state.opaque) {
			state.opaque = opaque;
			acceleration.queue_update(source);
			if (lost) {
				change_tracker.note(source, state.bounds);
			}
		}
	}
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

void SurfaceCacheWorldRD::upload_lights() {
	PackedByteArray data = light_store.build_gpu_buffer();
	device->buffer_update(buffers[LIGHTS], 0, data.size(), data.ptr());
}

void SurfaceCacheWorldRD::remove_instance(RID source) {
	Instance *state = instances[source];
	const int surface_count = int(state->shared->surfaces.size());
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
	if (geometry->blas.is_valid()) {
		device->free_rid(geometry->blas);
	}
	for (RID rid : geometry->vertices) {
		device->free_rid(rid);
	}
	for (RID rid : geometry->indices) {
		device->free_rid(rid);
	}
	geometries.erase(geometry->key);
	memdelete(geometry);
	capture_dimensions = Vector2i();
	for (const KeyValue<String, Geometry *> &entry : geometries) {
		capture_dimensions = capture_dimensions.max(entry.value->size);
	}
}

void SurfaceCacheWorldRD::publish_snapshot() {
	MutexLock lock(state_mutex);
	snapshot.initialized = initialized;
	snapshot.instance_count = int(instances.size());
	snapshot.surface_extent = surface_ranges.extent;
	snapshot.triangle_total = triangle_total;
	snapshot.world_frames = frame;
	snapshot.active_emitters = light_store.emitter_count();
	snapshot.cpu_submit_ms = cpu_submit_ms;
	snapshot.gpu_buffer_bytes = buffer_memory_bytes;
	snapshot.capture_texture_bytes = material_capture.allocated_bytes();
	snapshot.world_hash_bytes = world_hash_buffer_bytes;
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
	result["surfaces"] = snapshot.surface_extent;
	result["triangles"] = snapshot.triangle_total;
	result["world_frames"] = snapshot.world_frames;
	result["emitters"] = snapshot.active_emitters;
	result["cpu_submit_ms"] = snapshot.cpu_submit_ms;
	result["gpu_buffer_bytes"] = snapshot.gpu_buffer_bytes;
	result["capture_texture_bytes"] = snapshot.capture_texture_bytes;
	return result;
}

Dictionary SurfaceCacheWorldRD::get_operations() const {
	MutexLock lock(state_mutex);
	Dictionary result;
	result["captures"] = snapshot.counters.captures;
	result["geometry_updates"] = snapshot.counters.geometry_updates;
	result["blas_builds"] = snapshot.counters.blas_builds;
	result["tlas_builds"] = snapshot.counters.tlas_builds;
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
	while (!instances.is_empty()) {
		remove_instance(instances.begin()->key);
	}
	if (device) {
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
		if (dummy.is_valid()) {
			device->free_rid(dummy);
			dummy = RID();
		}
	}
	MutexLock lock(state_mutex);
	snapshot.initialized = false;
	snapshot.instance_count = 0;
	snapshot.capture_texture_bytes = 0;
	for (int i = 0; i < BUFFER_COUNT; ++i) {
		snapshot.buffers[i] = RID();
		snapshot.capacities[i] = 0;
	}
	snapshot.tlas = RID();
	snapshot.world_hash.unref();
	snapshot.gather.unref();
}
