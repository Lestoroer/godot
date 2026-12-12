// lestoroer#gi
#include "surface_cache_world.h"
#include "surface_cache_geometry.h"

#include "core/io/json.h"
#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "core/templates/sort_array.h"
#include "servers/rendering/renderer_compositor.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h"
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
static constexpr uint32_t PAGE_BYTES = 2097152;
// Детерминированные бюджеты по объёму геометрии (вместо плавающего wall-clock EMA).
static constexpr int STARTUP_PREPARE_TRIANGLES = 1500000;
static constexpr int STARTUP_PREPARE_MESHES = 64;
static constexpr int STARTUP_CAPTURE_LIMIT = 128;
static constexpr int UPDATE_PREPARE_TRIANGLES = 35000;
static constexpr int UPDATE_PREPARE_MESHES = 2;
static constexpr int UPDATE_ADD_CAPTURE_LIMIT = 4;
static constexpr int UPDATE_RECAPTURE_LIMIT = 4;
static constexpr real_t SHELL_MIN_AREA = 8.0;
static constexpr real_t SHELL_MIN_EXTENT = 2.0;
static constexpr int SHELL_MAX_TRIANGLES = 50000;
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
static real_t bounds_area(const AABB &p_bounds) {
	const Vector3 &s = p_bounds.size;
	return real_t(2.0) * (s.x * s.y + s.y * s.z + s.z * s.x);
}
static real_t bounds_max_extent(const AABB &p_bounds) {
	const Vector3 &s = p_bounds.size;
	return MAX(s.x, MAX(s.y, s.z));
}
static int64_t quantize_mm(real_t p_v) {
	return int64_t(Math::round(double(p_v) * 1000.0));
}

struct DeterministicOrder {
	int tier = 2;
	int64_t primary = 0; // Положительное для возрастания (distance_sq), отрицательное для убывания (-area).
	int64_t px = 0, py = 0, pz = 0;
	int64_t sx = 0, sy = 0, sz = 0;
	int triangles = 0;
	uint64_t rid_id = 0;
	RID source;

	bool operator<(const DeterministicOrder &p_other) const {
		if (tier != p_other.tier) {
			return tier < p_other.tier;
		}
		if (primary != p_other.primary) {
			return primary < p_other.primary;
		}
		if (px != p_other.px) {
			return px < p_other.px;
		}
		if (py != p_other.py) {
			return py < p_other.py;
		}
		if (pz != p_other.pz) {
			return pz < p_other.pz;
		}
		if (sx != p_other.sx) {
			return sx > p_other.sx;
		}
		if (sy != p_other.sy) {
			return sy > p_other.sy;
		}
		if (sz != p_other.sz) {
			return sz > p_other.sz;
		}
		if (triangles != p_other.triangles) {
			return triangles < p_other.triangles;
		}
		return rid_id < p_other.rid_id;
	}
};

static DeterministicOrder make_order(RID p_source, const AABB &p_bounds, int p_tier, bool p_by_distance, const Vector3 &p_view_origin, int p_triangles) {
	DeterministicOrder o;
	o.tier = p_tier;
	const real_t area = bounds_area(p_bounds);
	if (p_by_distance) {
		o.primary = quantize_mm(p_bounds.get_center().distance_squared_to(p_view_origin));
	} else {
		o.primary = -quantize_mm(area);
	}
	o.px = quantize_mm(p_bounds.position.x);
	o.py = quantize_mm(p_bounds.position.y);
	o.pz = quantize_mm(p_bounds.position.z);
	o.sx = quantize_mm(p_bounds.size.x);
	o.sy = quantize_mm(p_bounds.size.y);
	o.sz = quantize_mm(p_bounds.size.z);
	o.triangles = p_triangles;
	o.rid_id = p_source.get_id();
	o.source = p_source;
	return o;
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
	ClassDB::bind_static_method(get_class_static(), D_METHOD("pack_moved_groups", "moves"), &SurfaceCacheWorldRD::pack_moved_groups);
	ClassDB::bind_static_method(get_class_static(), D_METHOD("pack_gather_view", "projection", "camera", "prev_view_proj", "prev_camera_pos", "size_frame_div", "probe_grid", "counts_moved", "state_flags", "time", "profile_floats", "profile_ints"), &SurfaceCacheWorldRD::pack_gather_view);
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

PackedByteArray SurfaceCacheWorldRD::pack_gather_view(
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
	return SurfaceCache::pack_gather_view(p_projection, p_camera, p_prev_view_proj, p_prev_camera_pos, p_size_frame_div, p_probe_grid, p_counts_moved, p_state_flags, p_time, p_profile_floats, p_profile_ints);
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
	world_hash_buffer_bytes = uint64_t(MAX(int64_t(world_hash->call("buffer_bytes")), int64_t(0)));
	if (!bool(call_script(gather.ptr(), SNAME("initialize"), init_failure, device, world_hash, profile))) {
		return fail(init_failure.is_empty() ? String(gather->get("error")) : init_failure);
	}
	dummy = device->storage_buffer_create(64);
	device->buffer_clear(dummy, 0, 64);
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
		texture_slots.resize(MAX_SURFACE_TEXTURES);
		for (uint32_t i = 0; i < MAX_SURFACE_TEXTURES; ++i) {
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
	bool geometry_changed = false;
	LocalVector<Instance *> dirty;
	HashSet<Instance *> dirty_set;
	auto mark_dirty = [&](Instance *p_inst) {
		if (p_inst && !dirty_set.has(p_inst)) {
			dirty_set.insert(p_inst);
			dirty.push_back(p_inst);
		}
	};

	// 1. Разбираем свежий опрос сцены: REMOVE, LIGHT и MOVE_OR_POSE применяются немедленно,
	// а ADD/REPLACE и RECAPTURE попадают в свои раздельные очереди.
	Vector<RenderingServerTypes::SurfaceCacheChange> polled = RenderingServer::get_singleton()->scenario_surface_cache_poll(scenario);
	for (int i = 0; i < polled.size(); ++i) {
		RenderingServerTypes::SurfaceCacheChange change = polled[i];
		RID source = change.instance;
		if (!change.active) {
			deferred_adds.erase(source);
			deferred_recaptures.erase(source);
			if (instances.has(source)) {
				remove_instance(source);
				geometry_changed = true;
			}
			if (light_store.remove_light(source)) {
				capacity_dirty = true;
			}
			continue;
		}
		if (change.type == RSE::INSTANCE_LIGHT) {
			if (light_store.upsert_light(source, change)) {
				capacity_dirty = true;
			}
			continue;
		}
		if (change.shader_displacement) {
			WARN_PRINT_ONCE("Surface Cache: skipping instance with shader vertex displacement; use mesh, skin or morph geometry.");
			deferred_adds.erase(source);
			deferred_recaptures.erase(source);
			if (instances.has(source)) {
				remove_instance(source);
				geometry_changed = true;
			}
			continue;
		}

		if (Instance **existing_ptr = instances.getptr(source)) {
			Instance &state = **existing_ptr;
			const bool sides_changed = !change.surface_sides.is_empty() && state.sides != change.surface_sides;
			const bool is_replace = state.base != change.base || state.mesh_revision != change.mesh_revision || sides_changed;
			if (is_replace) {
				deferred_recaptures.erase(source);
				if (change.surface_sides.is_empty()) {
					change.surface_sides = state.sides;
					change.surface_opaque = state.cpu_opaque;
					change.surface_materials = state.materials;
					change.print_scale = state.print_scale;
					change.print_offset = state.print_offset;
				}
				if (RenderingServerTypes::SurfaceCacheChange *prev = deferred_adds.getptr(source)) {
					change.changes |= prev->changes;
					if (change.surface_sides.is_empty()) {
						change.surface_sides = prev->surface_sides;
						change.surface_opaque = prev->surface_opaque;
						change.surface_materials = prev->surface_materials;
						change.print_scale = prev->print_scale;
						change.print_offset = prev->print_offset;
					}
					*prev = change;
				} else {
					deferred_adds.insert(source, change);
				}
				continue;
			}

			// Если на объекте уже висит отложенный REPLACE, обновляем его трансформ, не теряя метаданных замены.
			if (RenderingServerTypes::SurfaceCacheChange *pending_replace = deferred_adds.getptr(source)) {
				pending_replace->transform = change.transform;
				pending_replace->bounds = change.bounds;
				pending_replace->changes |= change.changes;
				if (!change.surface_sides.is_empty()) {
					pending_replace->surface_sides = change.surface_sides;
					pending_replace->surface_opaque = change.surface_opaque;
					pending_replace->surface_materials = change.surface_materials;
					pending_replace->print_scale = change.print_scale;
					pending_replace->print_offset = change.print_offset;
				}
			}

			// MOVE_OR_POSE всегда применяется в текущем кадре — даже если объект стоит в очереди RECAPTURE.
			bool moved_or_posed = false;
			if (!state.transform.is_equal_approx(change.transform)) {
				moved_builder.add(state.transform, change.transform, change.bounds);
				change_tracker.note(source, state.bounds.merge(change.bounds));
				state.transform = change.transform;
				state.bounds = change.bounds;
				state.geometry_dirty = true;
				acceleration.queue_update(source);
				geometry_changed = true;
				moved_or_posed = true;
			} else if (state.bounds != change.bounds) {
				change_tracker.note(source, state.bounds.merge(change.bounds));
				state.bounds = change.bounds;
			}
			const uint32_t bits = change.changes;
			if ((bits & RenderingServerTypes::SURFACE_CACHE_DIRTY_POSE) != 0) {
				state.geometry_dirty = true;
				state.pose_dirty = true;
				acceleration.queue_update(source);
				geometry_changed = true;
				if (!moved_or_posed) {
					change_tracker.note(source, state.bounds);
				}
				moved_or_posed = true;
			}
			if (moved_or_posed) {
				mark_dirty(&state);
			}

			// Если на CPU сменился класс прозрачности материала (например, opaque <-> glass/cutout),
			// применяем его к TLAS сразу, не дожидаясь 2 кадров async readback.
			if (change.surface_opaque.size() == int(state.shared->surfaces.size()) && change.surface_opaque != state.cpu_opaque) {
				bool lost_opacity = false;
				for (int s = 0; s < change.surface_opaque.size(); ++s) {
					if (s < state.opaque.size() && state.opaque[s] == 1 && change.surface_opaque[s] == 0) {
						lost_opacity = true;
					}
				}
				state.cpu_opaque = change.surface_opaque;
				if (state.opaque != change.surface_opaque) {
					state.opaque = change.surface_opaque;
					acceleration.queue_update(source);
					geometry_changed = true;
					if (lost_opacity) {
						change_tracker.note(source, state.bounds);
					}
				}
			}

			if (state.tlas_mask != change.tlas_mask) {
				state.tlas_mask = change.tlas_mask;
				acceleration.queue_update(source);
				geometry_changed = true;
			}
			if (!change.surface_materials.is_empty() && change.surface_materials.size() == int(state.shared->surfaces.size())) {
				state.materials = change.surface_materials;
				state.print_scale = change.print_scale;
				state.print_offset = change.print_offset;
				state.tex_dirty = true;
			}
			const bool material_dirty = (bits & RenderingServerTypes::SURFACE_CACHE_DIRTY_MATERIAL) != 0 || state.capture_serial == 0 || state.capture_dirty;
			if (material_dirty && !deferred_adds.has(source)) {
				state.tex_dirty = true;
				if (state.deformed || frame == 0) {
					state.capture_dirty = true;
					mark_dirty(&state);
				} else {
					deferred_recaptures.insert(source);
				}
			}
		} else {
			if (RenderingServerTypes::SurfaceCacheChange *prev = deferred_adds.getptr(source)) {
				change.changes |= prev->changes;
				if (change.surface_sides.is_empty()) {
					change.surface_sides = prev->surface_sides;
					change.surface_opaque = prev->surface_opaque;
					change.surface_materials = prev->surface_materials;
					change.print_scale = prev->print_scale;
					change.print_offset = prev->print_offset;
				}
				*prev = change;
			} else {
				deferred_adds.insert(source, change);
			}
		}
	}

	// 2. Детерминированный отбор ADD/REPLACE по приоритетам и объёму геометрии.
	const bool is_startup = (frame == 0);
	LocalVector<RenderingServerTypes::SurfaceCacheChange> selected_adds;
	if (!deferred_adds.is_empty()) {
		LocalVector<DeterministicOrder> add_order;
		add_order.reserve(deferred_adds.size());
		for (const KeyValue<RID, RenderingServerTypes::SurfaceCacheChange> &entry : deferred_adds) {
			const RenderingServerTypes::SurfaceCacheChange &change = entry.value;
			const int tris = triangle_count(change.base);
			int tier = 2;
			if (is_startup) {
				if (light_store.has_emitter_instance(change.instance)) {
					tier = 0;
				} else if ((bounds_area(change.bounds) >= SHELL_MIN_AREA || bounds_max_extent(change.bounds) >= SHELL_MIN_EXTENT) && tris <= SHELL_MAX_TRIANGLES) {
					tier = 1;
				}
			}
			const bool by_distance = has_view && (!is_startup || tier >= 2);
			add_order.push_back(make_order(entry.key, change.bounds, tier, by_distance, view_origin, tris));
		}
		add_order.sort();

		const int tri_budget = is_startup ? STARTUP_PREPARE_TRIANGLES : UPDATE_PREPARE_TRIANGLES;
		const int mesh_budget = is_startup ? STARTUP_PREPARE_MESHES : UPDATE_PREPARE_MESHES;
		const int cap_budget = is_startup ? STARTUP_CAPTURE_LIMIT : UPDATE_ADD_CAPTURE_LIMIT;
		int added = 0;
		int unique_meshes = 0;
		int unique_tris = 0;
		HashSet<String> planned_keys;

		for (const DeterministicOrder &entry : add_order) {
			const RenderingServerTypes::SurfaceCacheChange &change = deferred_adds[entry.source];
			const String key = geometry_key(change);
			const bool prepares = !geometries.has(key) && !unsupported_geometries.has(key) && !planned_keys.has(key);
			const bool mandatory_shell = is_startup && (entry.tier == 0 || (entry.tier == 1 && unique_tris + entry.triangles <= STARTUP_PREPARE_TRIANGLES * 2));
			if (!mandatory_shell) {
				if (added >= cap_budget) {
					continue;
				}
				if (added > 0 && prepares && (unique_meshes >= mesh_budget || unique_tris + entry.triangles > tri_budget)) {
					continue;
				}
			}
			++added;
			if (prepares) {
				planned_keys.insert(key);
				++unique_meshes;
				unique_tris += entry.triangles;
			}
			selected_adds.push_back(change);
		}
		for (const RenderingServerTypes::SurfaceCacheChange &change : selected_adds) {
			deferred_adds.erase(change.instance);
		}
	}

	// 3. Детерминированный отбор RECAPTURE из отдельной очереди (не мешает MOVE_OR_POSE).
	if (!deferred_recaptures.is_empty()) {
		LocalVector<DeterministicOrder> rec_order;
		rec_order.reserve(deferred_recaptures.size());
		LocalVector<RID> stale;
		for (RID source : deferred_recaptures) {
			Instance **found = instances.getptr(source);
			if (!found) {
				stale.push_back(source);
				continue;
			}
			const Instance &state = **found;
			rec_order.push_back(make_order(source, state.bounds, 0, has_view, view_origin, state.triangle_count));
		}
		for (RID source : stale) {
			deferred_recaptures.erase(source);
		}
		rec_order.sort();
		const int rec_limit = is_startup ? int(rec_order.size()) : UPDATE_RECAPTURE_LIMIT;
		const int rec_take = MIN(int(rec_order.size()), rec_limit);
		for (int i = 0; i < rec_take; ++i) {
			RID source = rec_order[i].source;
			deferred_recaptures.erase(source);
			Instance *state = instances[source];
			state->capture_dirty = true;
			mark_dirty(state);
		}
	}

	// 4. Читаем данные поверхностей для отобранных ADD/REPLACE и регистрируем их.
	HashMap<RID, Vector<RenderingServerTypes::SurfaceData>> sources;
	if (!selected_adds.is_empty()) {
		RenderingServer *server = RenderingServer::get_singleton();
		for (const RenderingServerTypes::SurfaceCacheChange &change : selected_adds) {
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
		for (const RenderingServerTypes::SurfaceCacheChange &change : selected_adds) {
			RID source = change.instance;
			if (instances.has(source)) {
				Instance &old_state = *instances[source];
				change_tracker.note(source, old_state.bounds.merge(change.bounds));
				remove_instance(source);
				geometry_changed = true;
			}
			AddResult added = add_instance(change, sources);
			if (added == ADD_FAILED) {
				return;
			}
			if (added == ADD_SKIPPED) {
				continue;
			}
			geometry_changed = true;
			mark_dirty(instances[source]);
		}
	}

	if (instances.is_empty()) {
		RenderingServer::get_singleton()->scenario_set_surface_cache_buffers(scenario, TypedArray<RID>());
		acceleration.clear(device);
		world_starting = false;
		return;
	}
	if (!ensure_capacity()) {
		return;
	}
	upload_pending_geometry_attrs();
	const uint32_t world_milliseconds = uint32_t(uint64_t(world_seconds * 1000.0));
	device->buffer_update(buffers[WORLD_EVENTS], 0, sizeof(world_milliseconds), &world_milliseconds);
	mark("SurfaceCache update begin", true);
	write_surfaces_batch(dirty);
	clear_capture_flags_batch(dirty);
	for (Instance *state : dirty) {
		if (state->tex_dirty || state->capture_dirty) {
			update_instance_textures(*state);
		}
	}
	if (!ensure_texture_table_ready()) {
		return;
	}
	for (Instance *state : dirty) {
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
		if (!acceleration.rebuild(device, &SurfaceCacheWorldRD::resolve_tlas_instance, this, counters.tlas_ms, counters.tlas_builds, counters.tlas_refits)) {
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
	if (!write_moved_groups()) {
		return;
	}
	world_starting = (frame == 0 && !deferred_adds.is_empty());
	TypedArray<PackedByteArray> light_changes;
	bool sun_or_sky_changed = false;
	light_store.consume_changes(light_changes, sun_or_sky_changed);
	world_hash->call("note_changes", objects_changed, light_changes, sun_or_sky_changed, world_starting);
	if (frame > 0 || deferred_adds.is_empty()) {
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
	Dictionary mirror_resources;
	mirror_resources["surface_textures"] = buffers[SURFACE_TEXTURES];
	mirror_resources["vertex_attrs"] = buffers[VERTEX_ATTRS];
	mirror_resources["tri_indices"] = buffers[TRI_INDICES];
	mirror_resources["sampler"] = linear_repeat_sampler;
	mirror_resources["textures"] = mirror_tex_rids;
	mirror_resources["version"] = int64_t(mirror_tex_version);
	Variant texture = call_script(gather.ptr(), SNAME("render"), gather_error, data, profile, scene, acceleration.get_tlas(), buffers[WORLD_EVENTS], buffers[CHANGES], buffers[MOVED_GROUPS], frame_moved_counts, light_store.total_count(), light_store.emitter_count(), RSG::rasterizer->get_frame_delta_time(), taa_jitter, world_starting, mirror_resources);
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
		for (int i = 0; i < vertex_data.size(); ++i) {
			const Dictionary surf_info = layout_surfaces[i];
			const int index_size = surf_info["index_size"];
			const int tri_count = int(PackedByteArray(index_data[i]).size() / (3 * index_size));
			const int vert_count = int(PackedByteArray(vertex_data[i]).size() / 12);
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
		geometry->blas = build_blas(geometry->vertices, *geometry);
		if (!geometry->blas.is_valid()) {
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
	state->materials = change.surface_materials;
	state->print_scale = change.print_scale;
	state->print_offset = change.print_offset;
	state->tlas_mask = change.tlas_mask;
	state->tex_dirty = true;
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
				const uint32_t gflags = (gs.has_uv ? 1u : 0u) | (gs.has_normal ? 2u : 0u);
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

void SurfaceCacheWorldRD::upload_pending_geometry_attrs() {
	for (KeyValue<String, Geometry *> &entry : geometries) {
		Geometry *geo = entry.value;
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
	for (uint32_t i = 1; i < MAX_SURFACE_TEXTURES; ++i) {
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
	if (p_slot == 0u || p_slot >= MAX_SURFACE_TEXTURES) {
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
	r_state.tex_dirty = false;
}

bool SurfaceCacheWorldRD::ensure_texture_table_ready() {
	bool invalid_found = false;
	for (uint32_t i = 1; i < MAX_SURFACE_TEXTURES; ++i) {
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

	mirror_tex_rids.resize(MAX_SURFACE_TEXTURES);
	RD::Uniform u_buf = uniform(0, RD::UNIFORM_TYPE_STORAGE_BUFFER, buffers[SURFACE_TEXTURES]);
	RD::Uniform u_samp = uniform(1, RD::UNIFORM_TYPE_SAMPLER, linear_repeat_sampler);
	RD::Uniform u_tex;
	u_tex.binding = 2;
	u_tex.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
	for (uint32_t i = 0; i < MAX_SURFACE_TEXTURES; ++i) {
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
			state.first_surface, surface_count, geometry.columns, geometry.square, geometry.size, frame, counters.capture_draw_ms, false);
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
	deferred_adds.clear();
	deferred_recaptures.clear();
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
