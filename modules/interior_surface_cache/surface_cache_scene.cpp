// lestoroer#gi
#include "surface_cache_world.h"

#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/rendering_server.h"

using namespace SurfaceCache;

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

String SurfaceCacheWorldRD::geometry_key(const RenderingServerTypes::SurfaceCacheChange &change) {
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
	int64_t priority = 0; // На старте — класс объекта, далее — кадр первой заявки.
	bool replaces_material = false;
	int64_t primary = 0; // Положительное для возрастания (distance_sq), отрицательное для убывания (-area).
	int64_t px = 0, py = 0, pz = 0;
	int64_t sx = 0, sy = 0, sz = 0;
	int triangles = 0;
	RID source;

	bool operator<(const DeterministicOrder &p_other) const {
		if (priority != p_other.priority) {
			return priority < p_other.priority;
		}
		if (replaces_material != p_other.replaces_material) {
			return replaces_material;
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
		return source.get_id() < p_other.source.get_id();
	}
};

static DeterministicOrder make_order(RID p_source, const AABB &p_bounds, int64_t p_priority, bool p_by_distance, const Vector3 &p_view_origin, int p_triangles) {
	DeterministicOrder o;
	o.priority = p_priority;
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
	o.source = p_source;
	return o;
}

int SurfaceCacheWorldRD::triangle_count(RID p_base) const {
	RendererRD::MeshStorage *storage = RendererRD::MeshStorage::get_singleton();
	int corners = 0;
	for (int surface = 0; surface < storage->mesh_get_surface_count(p_base); ++surface) {
		corners += storage->mesh_surface_get_vertices_drawn_count(storage->mesh_get_surface(p_base, uint32_t(surface)));
	}
	return corners / 3;
}

void SurfaceCacheWorldRD::poll_scene(HashSet<RID> &r_dirty) {
	Vector<RenderingServerTypes::SurfaceCacheChange> changes = RenderingServer::get_singleton()->scenario_surface_cache_poll(scenario);
	for (int i = 0; i < changes.size(); ++i) {
		RenderingServerTypes::SurfaceCacheChange &change = changes.write[i];
		const RID source = change.instance;
		const bool light = change.active && change.type == RSE::INSTANCE_LIGHT;
		if (light) {
			capacity_dirty |= light_store.upsert_light(source, change);
		} else if (!change.active || (change.changes & RenderingServerTypes::SURFACE_CACHE_DIRTY_BASE) != 0) {
			capacity_dirty |= light_store.remove_light(source);
		}
		if (!change.active || light || change.shader_displacement) {
			if (change.shader_displacement) {
				WARN_PRINT_ONCE("Surface Cache: skipping instance with shader vertex displacement; use mesh, skin or morph geometry.");
			}
			pending_geometry.erase(source);
			if (instances.has(source)) {
				remove_instance(source);
			}
			continue;
		}
		apply_mesh_change(change, r_dirty);
	}
}

void SurfaceCacheWorldRD::apply_mesh_change(RenderingServerTypes::SurfaceCacheChange &change, HashSet<RID> &r_dirty) {
	const RID source = change.instance;
	Instance **found = instances.getptr(source);
	Instance *live = found ? *found : nullptr;
	const bool same_geometry = live && live->base == change.base && live->mesh_revision == change.mesh_revision && live->deformed == change.deformed;
	const bool has_surfaces = !change.surface_sides.is_empty();

	// При движении и смене позы опрос пропускает материалы. Берём их у последней
	// заказанной модели, даже если у установленной тот же mesh, но другие стороны.
	PendingGeometry *pending = pending_geometry.getptr(source);
	if (!has_surfaces) {
		if (pending && pending->change.base == change.base) {
			change.surface_sides = pending->change.surface_sides;
			change.surface_opaque = pending->change.surface_opaque;
			change.surface_materials = pending->change.surface_materials;
			change.print_scale = pending->change.print_scale;
			change.print_offset = pending->change.print_offset;
		} else if (!same_geometry && live && live->base == change.base) {
			change.surface_sides = live->sides;
			change.surface_opaque = live->cpu_opaque;
			change.surface_materials = live->materials;
			change.print_scale = live->print_scale;
			change.print_offset = live->print_offset;
		}
	}

	const bool needs_geometry = !same_geometry || (!change.surface_sides.is_empty() && live->sides != change.surface_sides);
	if (live) {
		// При отмене замены поза могла измениться, пока новая сетка ждала своей очереди.
		const bool restore_pose = pending && !needs_geometry;
		const bool pose_changed = (change.changes & RenderingServerTypes::SURFACE_CACHE_DIRTY_POSE) != 0;
		update_motion(*live, change, same_geometry && (pose_changed || restore_pose), r_dirty);
	}
	if (needs_geometry) {
		deferred_recaptures.erase(source);
		if (pending) {
			pending->change = change;
		} else {
			pending_geometry.insert(source, { change, frame });
		}
		return;
	}

	const bool canceled = pending_geometry.erase(source);
	const Vector<RID> previous_materials = live->materials;
	const bool materials_changed = has_surfaces && update_surface_materials(*live, change);
	if (canceled || materials_changed || (change.changes & RenderingServerTypes::SURFACE_CACHE_DIRTY_MATERIAL) != 0) {
		// Пока новый материал ждёт захвата, флаги прежнего уже недостоверны.
		in_flight_opacity.erase(source);
		queued_opacity.erase(source);
		// Даже при прежнем RID прозрачность могла измениться. Снимаем повышение
		// до FORCE_OPAQUE сразу, пока ответа о новом содержимом ещё нет.
		apply_opacity(*live, live->cpu_opaque);
		if (live->deformed || frame == 0) {
			live->capture_dirty = true;
			r_dirty.insert(source);
		} else if (PendingCapture *capture = deferred_recaptures.getptr(source)) {
			// При первой отмене остаётся проверка параметров. Сохраняем её возраст
			// при следующих заменах, иначе чередование двух RID вытесняет дальние объекты.
			if (!capture->parameters_pending && capture->captured_materials == live->materials) {
				capture->parameters_pending = true;
				capture->first_frame = frame;
			}
		} else {
			deferred_recaptures.insert(source, { frame, previous_materials, previous_materials == live->materials });
		}
	}
}

void SurfaceCacheWorldRD::update_motion(Instance &state, const RenderingServerTypes::SurfaceCacheChange &change, bool p_update_pose, HashSet<RID> &r_dirty) {
	const RID source = state.source;
	const bool moved = !state.transform.is_equal_approx(change.transform);
	const bool mask_changed = state.tlas_mask != change.tlas_mask;
	const bool posed = p_update_pose && state.deformed;
	if (moved) {
		moved_builder.add(state.transform, change.transform, change.bounds);
		state.transform = change.transform;
	}
	if (moved || posed || mask_changed || state.bounds != change.bounds) {
		change_tracker.note(source, state.bounds.merge(change.bounds));
		state.bounds = change.bounds;
	}
	if (posed) {
		state.pose_dirty = true;
		r_dirty.insert(source);
	}
	if (moved || posed || mask_changed) {
		state.tlas_mask = change.tlas_mask;
		acceleration.queue_update(source);
	}
}

bool SurfaceCacheWorldRD::update_surface_materials(Instance &state, const RenderingServerTypes::SurfaceCacheChange &change) {
	const int surface_count = int(state.shared->surfaces.size());
	const bool opacity_changed = change.surface_opaque.size() == surface_count && change.surface_opaque != state.cpu_opaque;
	if (opacity_changed) {
		state.cpu_opaque = change.surface_opaque;
	}
	const bool inputs_changed = change.surface_materials.size() == surface_count &&
			(state.materials != change.surface_materials || state.print_scale != change.print_scale || state.print_offset != change.print_offset);
	if (inputs_changed) {
		state.materials = change.surface_materials;
		state.print_scale = change.print_scale;
		state.print_offset = change.print_offset;
	}
	return opacity_changed || inputs_changed;
}

LocalVector<RID> SurfaceCacheWorldRD::select_geometry() const {
	LocalVector<RID> selected;
	if (pending_geometry.is_empty()) {
		return selected;
	}
	const bool is_startup = frame == 0;
	LocalVector<DeterministicOrder> add_order;
	add_order.reserve(pending_geometry.size());
	for (const KeyValue<RID, PendingGeometry> &entry : pending_geometry) {
		const RenderingServerTypes::SurfaceCacheChange &change = entry.value.change;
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
		add_order.push_back(make_order(entry.key, change.bounds, is_startup ? tier : entry.value.first_frame, by_distance, view_origin, tris));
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
		const bool mandatory_shell = is_startup && (entry.priority == 0 || (entry.priority == 1 && unique_tris + entry.triangles <= STARTUP_PREPARE_TRIANGLES * 2));
		if (!mandatory_shell && added >= cap_budget) {
			if (!is_startup || entry.priority >= 2) {
				break;
			}
			continue;
		}
		const RenderingServerTypes::SurfaceCacheChange &change = pending_geometry[entry.source].change;
		const String key = geometry_key(change);
		const bool prepares = !geometries.has(key) && !unsupported_geometries.has(key) && !planned_keys.has(key);
		if (!mandatory_shell && added > 0 && prepares && (unique_meshes >= mesh_budget || unique_tris + entry.triangles > tri_budget)) {
			continue;
		}
		++added;
		if (prepares) {
			planned_keys.insert(key);
			++unique_meshes;
			unique_tris += entry.triangles;
		}
		selected.push_back(entry.source);
	}
	return selected;
}

void SurfaceCacheWorldRD::select_recaptures(HashSet<RID> &r_dirty) {
	if (deferred_recaptures.is_empty()) {
		return;
	}
	LocalVector<DeterministicOrder> order;
	order.reserve(deferred_recaptures.size());
	for (const KeyValue<RID, PendingCapture> &entry : deferred_recaptures) {
		const Instance &state = *instances[entry.key];
		DeterministicOrder request = make_order(entry.key, state.bounds, entry.value.first_frame, has_view, view_origin, state.triangle_count);
		request.replaces_material = entry.value.captured_materials != state.materials;
		order.push_back(request);
	}
	order.sort();
	const int take = MIN(int(order.size()), UPDATE_RECAPTURE_LIMIT);
	for (int i = 0; i < take; ++i) {
		const RID source = order[i].source;
		deferred_recaptures.erase(source);
		instances[source]->capture_dirty = true;
		r_dirty.insert(source);
	}
}

bool SurfaceCacheWorldRD::install_geometry(const LocalVector<RID> &p_selected, HashSet<RID> &r_dirty) {
	HashMap<RID, Vector<RenderingServerTypes::SurfaceData>> sources;
	RenderingServer *server = RenderingServer::get_singleton();
	for (RID source : p_selected) {
		const auto &change = pending_geometry[source].change;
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
	for (RID source : p_selected) {
		const auto &change = pending_geometry[source].change;
		if (instances.has(source)) {
			change_tracker.note(source, instances[source]->bounds.merge(change.bounds));
			remove_instance(source);
		}
		const AddResult added = add_instance(change, sources);
		pending_geometry.erase(source);
		if (added == ADD_FAILED) {
			return false;
		}
		if (added == ADD_OK) {
			r_dirty.insert(source);
		}
	}
	return true;
}
