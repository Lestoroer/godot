// lestoroer#gi
#pragma once

#include "surface_cache_capture.h"
#include "surface_cache_changes.h"
#include "surface_cache_lights.h"
#include "surface_cache_moved.h"
#include "surface_cache_runtime.h"
#include "surface_cache_tlas.h"

#include "core/os/mutex.h"
#include "core/templates/hash_set.h"
#include "scene/resources/mesh.h"
#include "servers/rendering/rendering_server_types.h"

#include <atomic>

class SurfaceCacheWorldRD : public RefCounted {
	GDCLASS(SurfaceCacheWorldRD, RefCounted);
	enum Buffer { SURFACES,
		MATERIALS,
		LIGHTS,
		WORLD_EVENTS,
		SURFACE_FLAGS,
		CHANGES,
		MOVED_GROUPS,
		SURFACE_TEXTURES,
		VERTEX_ATTRS,
		TRI_INDICES,
		BUFFER_COUNT };
	enum Pass { POSE,
		MATERIAL,
		PASS_COUNT };
	enum AddResult { ADD_OK,
		ADD_SKIPPED,
		ADD_FAILED };
	struct Geometry {
		String key;
		int references = 0;
		uint64_t buffer_bytes = 0, vertex_bytes = 0;
		Ref<ArrayMesh> mesh;
		Vector2i size;
		int square = 0, columns = 0;
		struct Surface {
			int triangles = 0;
			int vertices = 0;
			int attr_offset = -1;
			int index_offset = -1;
			bool has_uv = false;
			bool has_normal = false;
			float uv_density = 0.0f;
			Vector<uint8_t> pending_attrs;
			Vector<uint8_t> pending_tri_indices;
		};
		LocalVector<Surface> surfaces;
		LocalVector<RID> vertices, indices;
		RID sample_uv_buffer;
		RID blas;
		bool attrs_uploaded = false;
	};
	struct Instance {
		RID source, base, chart;
		int64_t mesh_revision = 0;
		Geometry *shared = nullptr;
		AABB bounds;
		Transform3D transform;
		PackedInt32Array sides;
		PackedByteArray cpu_opaque;
		Vector<RID> materials;
		Vector2 print_scale = Vector2(1.0, 1.0);
		Vector2 print_offset = Vector2(0.0, 0.0);
		LocalVector<uint32_t> albedo_tex_slots;
		LocalVector<uint32_t> emission_tex_slots;
		bool deformed = false;
		bool emissive = false;
		uint8_t tlas_mask = 0x03;
		bool surfaces_written = false, pose_dirty = false, capture_dirty = true;
		uint64_t capture_serial = 0;
		PackedByteArray opaque;
		int first_surface = 0, triangle_count = 0;
		LocalVector<RID> vertices;
		RID blas;
		bool blas_built = false;
		uint32_t blas_refit_count = 0;
		bool blas_needs_settle_rebuild = false;
		int64_t last_pose_frame = -1;
	};
	struct Counters {
		int64_t captures = 0, geometry_updates = 0, blas_builds = 0, blas_refits = 0, tlas_builds = 0, tlas_refits = 0, layouts = 0;
		double frame_ms = 0, layouts_ms = 0, captures_ms = 0, tlas_ms = 0, gather_ms = 0;
		double queue_selection_ms = 0, surface_upload_ms = 0, attribute_upload_ms = 0, change_upload_ms = 0;
		double initialize_ms = 0, mesh_prepare_ms = 0, blas_ms = 0, capacity_ms = 0, geometry_ms = 0;
		double mesh_read_ms = 0, mesh_layout_ms = 0, mesh_pack_ms = 0, capture_mesh_ms = 0, capture_allocate_ms = 0, capture_draw_ms = 0;
	};
	struct Snapshot {
		bool initialized = false;
		int instance_count = 0;
		int pending_geometry = 0, pending_captures = 0, pending_opacity = 0;
		int surface_extent = 0;
		int64_t triangle_total = 0;
		int64_t world_frames = 0;
		int active_emitters = 0;
		double cpu_submit_ms = 0.0;
		uint64_t gpu_buffer_bytes = 0;
		uint64_t geometry_bytes = 0;
		uint64_t gather_bytes = 0;
		uint64_t capture_texture_bytes = 0;
		uint64_t world_hash_bytes = 0;
		double view_resource_ms = 0.0;
		Counters counters;
		uint32_t capacities[BUFFER_COUNT] = {};
		RID buffers[BUFFER_COUNT];
		RID tlas;
		Ref<RefCounted> world_hash;
		Ref<RefCounted> gather;
	};

	Counters counters;
	RID scenario;
	Ref<Resource> profile;
	RD *device = nullptr;
	HashMap<RID, Instance *> instances;
	HashMap<String, Geometry *> geometries;
	HashSet<String> unsupported_geometries;
	SurfaceCache::Ranges surface_ranges;
	SurfaceCache::Ranges attr_ranges;
	SurfaceCache::Ranges index_ranges;
	struct TextureSlot {
		RID rd_texture;
		int ref_count = 0;
	};
	LocalVector<TextureSlot> texture_slots;
	HashMap<RID, uint32_t> rd_tex_to_slot;
	RID dummy_white_tex;
	RID linear_repeat_sampler;
	RID material_tex_set;
	RID material_tex_set_buffer;
	TypedArray<RID> mirror_tex_rids;
	bool texture_table_dirty = true;
	uint64_t mirror_tex_version = 0;
	int64_t triangle_total = 0;
	RID buffers[BUFFER_COUNT];
	uint32_t capacities[BUFFER_COUNT] = {};
	uint64_t scene_buffer_bytes = 0;
	uint64_t geometry_buffer_bytes = 0;
	bool capacity_dirty = true;
	Ref<RefCounted> world_hash, gather;
	SurfaceCache::Kernel kernels[PASS_COUNT];
	SurfaceCache::MaterialCapture material_capture;
	SurfaceCache::ChangeTracker change_tracker;
	SurfaceCache::MovedGroupsBuilder moved_builder;
	LocalVector<uint8_t> moved_bytes;
	Vector2i frame_moved_counts;
	uint32_t uploaded_moved_groups = 0;
	SurfaceCache::LightStore light_store;
	SurfaceCache::AccelerationWorld acceleration;
	Vector2i capture_dimensions;
	Array rooms;
	bool rooms_dirty = false;
	// Установленные ресурсы остаются в instances до допуска новой геометрии по бюджету.
	// Последняя версия данных сохраняет место первой ещё не обслуженной заявки.
	struct PendingGeometry {
		RenderingServerTypes::SurfaceCacheChange change;
		int64_t first_frame;
	};
	HashMap<RID, PendingGeometry> pending_geometry;
	struct PendingCapture {
		int64_t first_frame;
		Vector<RID> captured_materials;
		bool parameters_pending;
	};
	HashMap<RID, PendingCapture> deferred_recaptures;
	static constexpr uint32_t MAX_BLAS_REFITS_BEFORE_REBUILD = 32;
	static constexpr uint32_t MAX_BLAS_PERIODIC_REBUILDS_PER_FRAME = 2;
	static constexpr int64_t BLAS_SETTLE_DELAY_FRAMES = 4;
	static constexpr uint32_t MAX_BLAS_SETTLE_REBUILDS_PER_FRAME = 2;

	HashSet<RID> pending_settle_rebuilds;
	uint32_t periodic_blas_rebuilds_in_frame = 0;
	HashMap<RID, uint64_t> queued_opacity;
	HashMap<RID, uint64_t> in_flight_opacity;
	bool initialized = false, disposed = false, opacity_pending = false, emission_change_pending = false, world_starting = false;
	uint64_t capture_serial = 0;
	int64_t frame = 0;
	double world_seconds = 0;
	Vector3 view_origin;
	bool has_view = false;
	double cpu_submit_ms = 0;
	double view_resource_ms = 0;
	Mutex state_mutex;
	String error;
	Snapshot snapshot;
	static std::atomic<bool> measure_gpu_time;
	static std::atomic<double> gpu_time_ms;

	static void _bind_methods();
	static bool resolve_tlas_instance(const void *p_ctx, RID p_source, SurfaceCache::AccelerationWorld::InstanceDesc &r_desc);
	static bool resolve_emitter(const void *p_ctx, RID p_instance, int p_surface, Transform3D &r_transform, uint32_t &r_surface_index);
	void render_frame();
	void update_world();
	void poll_scene(HashSet<RID> &r_dirty);
	void apply_mesh_change(RenderingServerTypes::SurfaceCacheChange &r_change, HashSet<RID> &r_dirty);
	void update_motion(Instance &p_state, const RenderingServerTypes::SurfaceCacheChange &p_change, bool p_update_pose, HashSet<RID> &r_dirty);
	bool update_surface_materials(Instance &p_state, const RenderingServerTypes::SurfaceCacheChange &p_change);
	static String geometry_key(const RenderingServerTypes::SurfaceCacheChange &p_change);
	LocalVector<RID> select_geometry() const;
	void select_recaptures(HashSet<RID> &r_dirty);
	bool install_geometry(const LocalVector<RID> &p_selected, HashSet<RID> &r_dirty);
	void update_resources(const LocalVector<Instance *> &p_dirty);
	void publish_world_changes(uint32_t p_world_milliseconds);
	String render_view(RenderData *p_data);
	int triangle_count(RID p_base) const;
	bool initialize_gpu();
	AddResult add_instance(const RenderingServerTypes::SurfaceCacheChange &p_change, const HashMap<RID, Vector<RenderingServerTypes::SurfaceData>> &p_sources);
	void remove_instance(RID p_source);
	void release_geometry(Geometry *p_geometry);
	LocalVector<RID> vertex_buffers(const TypedArray<PackedByteArray> &p_vertex_data);
	LocalVector<RID> index_buffers(const TypedArray<PackedByteArray> &p_index_data, const Geometry &p_geometry);
	LocalVector<RID> copy_vertex_buffers(const Geometry &p_geometry);
	RID build_blas(const LocalVector<RID> &p_vertices, const Geometry &p_geometry, bool p_build = true, bool p_dynamic = false);
	bool ensure_capacity();
	void required_sizes(uint32_t *r_sizes) const;
	void update_pose(Instance &r_state, bool p_settle_rebuild = false);
	void write_surfaces_batch(const LocalVector<Instance *> &p_dirty);
	void clear_capture_flags_batch(const LocalVector<Instance *> &p_dirty);
	void upload_pending_geometry_attrs(const LocalVector<Instance *> &p_dirty);
	uint32_t acquire_texture(RID p_tex_rid, bool p_srgb);
	void release_texture(uint32_t p_slot);
	void release_instance_textures(Instance &r_state);
	void update_instance_textures(Instance &r_state);
	bool ensure_texture_table_ready();
	void capture_material(Instance &r_state);
	bool write_changes();
	bool write_moved_groups();
	void upload_lights();
	void apply_opacity(Instance &p_state, const PackedByteArray &p_opaque);
	void request_opacity();
	void receive_opacity(const PackedByteArray &p_data);
	void publish_snapshot();
	bool has_error() const;
	bool fail(const String &p_message);
	void mark(const String &p_name, bool p_boundary = false);
	void read_gpu_time();

public:
	static constexpr int CAPTURE_TEXEL_BYTES = SurfaceCache::MaterialCapture::TEXEL_BYTES;
	static constexpr int MAX_EMITTERS = SurfaceCache::LightStore::MAX_EMITTERS;
	void attach(RID p_world, const Ref<Resource> &p_settings);
	void update_profile(const Ref<Resource> &p_settings);
	void set_rooms(const Array &p_rooms);
	void set_emitters(const Array &p_emitters);
	void dispose();
	String get_error() const;
	Dictionary get_metrics() const;
	Dictionary get_operations() const;
	Dictionary get_operation_ms() const;
	Dictionary buffer_report() const;
	Dictionary get_probe_resources() const;
	Dictionary get_probe_instances() const;
	static Dictionary pack_moved_groups(const TypedArray<Dictionary> &p_moves);
	static void set_measure_gpu_time(bool p_enabled) { measure_gpu_time.store(p_enabled, std::memory_order_relaxed); }
	static double get_gpu_time_ms() { return gpu_time_ms.load(std::memory_order_relaxed); }
};
