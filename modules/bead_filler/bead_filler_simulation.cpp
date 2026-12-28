// lestoroer#bead-filler
#include "bead_filler_simulation.h"

#include "core/object/class_db.h"
#include "servers/physics_3d/physics_server_3d.h"
#include "servers/rendering/rendering_server.h"

#include <cstring>

namespace {

// Преобразование, цвет и пользовательские данные одного экземпляра MultiMesh.
const int INSTANCE_FLOATS = 20;
const double WALL_RESTITUTION = 0.55;
const double FLOOR_SEARCH_DEPTH = 5.0;
// Шарик, занявший место вылетевшего, переносится в глубину кучи сразу, без промежуточных положений.
// Порог выше пути самого быстрого шарика кучи за шаг: иначе он показывался бы на шаг впереди соседей.
const double BLEND_JUMP_LIMIT = 0.048;
// Преобразование одного экземпляра без цвета и данных.
const int SHADOW_FLOATS = 12;
// Пятно тени: зазор над опорой, размер у лежащего шарика в его радиусах, рост и исчезновение с высотой.
const double SHADOW_LIFT = 0.0012;
const double SHADOW_SIZE = 2.6;
const double SHADOW_GROWTH = 2.5;
const double SHADOW_FADE_HEIGHT = 0.28;

inline void write_instance(float *r_instance, float p_x, float p_y, float p_z, float p_radius, float p_red, float p_green, float p_blue, float p_occlusion) {
	r_instance[0] = p_radius;
	r_instance[1] = 0.0f;
	r_instance[2] = 0.0f;
	r_instance[3] = p_x;
	r_instance[4] = 0.0f;
	r_instance[5] = p_radius;
	r_instance[6] = 0.0f;
	r_instance[7] = p_y;
	r_instance[8] = 0.0f;
	r_instance[9] = 0.0f;
	r_instance[10] = p_radius;
	r_instance[11] = p_z;
	r_instance[12] = p_red;
	r_instance[13] = p_green;
	r_instance[14] = p_blue;
	r_instance[15] = 1.0f;
	r_instance[16] = p_occlusion;
	r_instance[17] = 0.0f;
	r_instance[18] = 0.0f;
	r_instance[19] = 0.0f;
}

} // namespace

void BeadFillerSimulation::_bind_methods() {
	ClassDB::bind_method(D_METHOD("setup", "inner_half", "rim_y", "outer_half", "outer_height", "seed", "floor_y", "fill_depth"), &BeadFillerSimulation::setup, DEFVAL(-1e6), DEFVAL(0.0));
	ClassDB::bind_method(D_METHOD("set_fill_depth", "depth"), &BeadFillerSimulation::set_fill_depth);
	ClassDB::bind_method(D_METHOD("get_pile_offset"), &BeadFillerSimulation::get_pile_offset);
	ClassDB::bind_method(D_METHOD("is_on_carton_floor"), &BeadFillerSimulation::is_on_carton_floor);
	ClassDB::bind_method(D_METHOD("get_surface_height"), &BeadFillerSimulation::get_surface_height);
	ClassDB::bind_method(D_METHOD("set_plate", "center", "half", "yaw"), &BeadFillerSimulation::set_plate);
	ClassDB::bind_method(D_METHOD("clear_plate"), &BeadFillerSimulation::clear_plate);
	ClassDB::bind_method(D_METHOD("get_plate_plane", "blend"), &BeadFillerSimulation::get_plate_plane);
	ClassDB::bind_method(D_METHOD("clear_flaps"), &BeadFillerSimulation::clear_flaps);
	ClassDB::bind_method(D_METHOD("add_flap", "along_x", "sign", "hinge_position", "hinge_y", "length", "half_span", "elevation"), &BeadFillerSimulation::add_flap);
	ClassDB::bind_method(D_METHOD("set_surroundings", "space", "collision_mask", "excluded_bodies"), &BeadFillerSimulation::set_surroundings);
	ClassDB::bind_method(D_METHOD("trigger_impulse", "vertical_strength", "carry", "focus", "radial_burst"), &BeadFillerSimulation::trigger_impulse);
	ClassDB::bind_method(D_METHOD("eject", "count", "bias", "energy", "box", "box_velocity", "has_focus", "focus"), &BeadFillerSimulation::eject);
	ClassDB::bind_method(D_METHOD("step_pile", "delta", "gravity", "inertial_acceleration", "angular_velocity", "agitation"), &BeadFillerSimulation::step_pile);
	ClassDB::bind_method(D_METHOD("queue_pile_step", "delta", "gravity", "inertial_acceleration", "angular_velocity", "agitation"), &BeadFillerSimulation::queue_pile_step);
	ClassDB::bind_method(D_METHOD("dispatch_pile_steps"), &BeadFillerSimulation::dispatch_pile_steps);
	ClassDB::bind_method(D_METHOD("sync_pile"), &BeadFillerSimulation::sync_pile);
	ClassDB::bind_method(D_METHOD("step_world_beads", "delta", "box", "box_velocity"), &BeadFillerSimulation::step_world_beads);
	ClassDB::bind_method(D_METHOD("is_awake"), &BeadFillerSimulation::is_awake);
	ClassDB::bind_method(D_METHOD("has_world_beads"), &BeadFillerSimulation::has_world_beads);
	ClassDB::bind_method(D_METHOD("clear_world_beads"), &BeadFillerSimulation::clear_world_beads);
	ClassDB::bind_method(D_METHOD("get_shear_agitation"), &BeadFillerSimulation::get_shear_agitation);
	ClassDB::bind_method(D_METHOD("get_bead_count"), &BeadFillerSimulation::get_bead_count);
	ClassDB::bind_method(D_METHOD("get_visible_bead_count"), &BeadFillerSimulation::get_visible_bead_count);
	ClassDB::bind_method(D_METHOD("get_dynamic_bead_count"), &BeadFillerSimulation::get_dynamic_bead_count);
	ClassDB::bind_method(D_METHOD("get_world_bead_capacity"), &BeadFillerSimulation::get_world_bead_capacity);
	ClassDB::bind_method(D_METHOD("get_bed_height", "point"), &BeadFillerSimulation::get_bed_height);
	ClassDB::bind_method(D_METHOD("update_pile_multimesh", "multimesh", "blend"), &BeadFillerSimulation::update_pile_multimesh);
	ClassDB::bind_method(D_METHOD("update_world_multimeshes", "beads", "shadows", "blend"), &BeadFillerSimulation::update_world_multimeshes);
	ClassDB::bind_method(D_METHOD("get_pile_buffer"), &BeadFillerSimulation::get_pile_buffer);

	ADD_SIGNAL(MethodInfo("floor_bounced", PropertyInfo(Variant::FLOAT, "speed"), PropertyInfo(Variant::VECTOR3, "position")));
}

void BeadFillerSimulation::_wait_step_task() {
	if (step_task != WorkerThreadPool::INVALID_TASK_ID) {
		WorkerThreadPool::get_singleton()->wait_for_task_completion(step_task);
		step_task = WorkerThreadPool::INVALID_TASK_ID;
		running_steps.clear();
	}
}

void BeadFillerSimulation::_run_async_steps(void *p_userdata) {
	BeadFillerSimulation *self = static_cast<BeadFillerSimulation *>(p_userdata);
	BeadFillerCore *c = self->core;
	if (!c || self->running_steps.is_empty()) {
		return;
	}
	const int step_count = self->running_steps.size();
	for (int s = 0; s < step_count; s++) {
		if (s == step_count - 1) {
			self->_remember_pile();
		}
		const PendingStep &ps = self->running_steps[s];
		c->step_pile(ps.delta, ps.motion);
		if (c->are_beads_renumbered()) {
			self->_remember_pile();
		}
	}
}

void BeadFillerSimulation::_remember_pile() {
	const int count = core->get_total_count();
	previous_pile.resize(count * 3);
	float *previous = previous_pile.ptrw();
	std::memcpy(previous, core->px.data(), count * sizeof(float));
	for (int i = 0; i < count; i++) {
		previous[count + i] = core->get_drawn_height(i);
	}
	std::memcpy(previous + count * 2, core->pz.data(), count * sizeof(float));
	std::memcpy(previous_plate, core->get_plate().pose, sizeof(previous_plate));
	previous_plate[0] -= core->get_rise_left();
}

void BeadFillerSimulation::setup(const Vector2 &p_inner_half, float p_rim_y, const Vector2 &p_outer_half, float p_outer_height, int p_seed, float p_floor_y, float p_fill_depth) {
	ERR_FAIL_COND(p_inner_half.x <= 0.0 || p_inner_half.y <= 0.0);
	_wait_step_task();
	queued_steps.clear();
	BeadFillerShape shape;
	shape.inner_half_x = p_inner_half.x;
	shape.inner_half_z = p_inner_half.y;
	shape.rim_y = p_rim_y;
	shape.outer_half_x = p_outer_half.x;
	shape.outer_half_z = p_outer_half.y;
	shape.outer_height = p_outer_height;
	shape.floor_y = p_floor_y;
	if (core) {
		delete core;
	}
	core = new BeadFillerCore(shape, (uint32_t)p_seed);
	if (p_fill_depth > 0.0f) {
		core->set_fill_depth(p_fill_depth);
		core->settle();
	}
	_remember_pile();
	pile_buffer.resize(core->get_total_count() * INSTANCE_FLOATS);
	std::memset(pile_buffer.ptrw(), 0, pile_buffer.size() * sizeof(float));
	_apply_flaps();
}

void BeadFillerSimulation::set_fill_depth(float p_depth) {
	ERR_FAIL_NULL(core);
	_wait_step_task();
	core->set_fill_depth(p_depth);
}

float BeadFillerSimulation::get_pile_offset() const {
	return core ? (float)core->get_pile_offset() : 0.0f;
}

bool BeadFillerSimulation::is_on_carton_floor() {
	_wait_step_task();
	return core && core->is_on_carton_floor();
}

float BeadFillerSimulation::get_surface_height() {
	_wait_step_task();
	return core ? (float)core->get_surface_height() : 0.0f;
}

void BeadFillerSimulation::set_plate(const Vector2 &p_center, const Vector2 &p_half, float p_yaw) {
	ERR_FAIL_NULL(core);
	ERR_FAIL_COND(!(p_half.x > 0.0f && p_half.y > 0.0f));
	_wait_step_task();
	BeadFillerFootprint footprint;
	footprint.center_x = p_center.x;
	footprint.center_z = p_center.y;
	footprint.half_u = p_half.x;
	footprint.half_v = p_half.y;
	footprint.yaw = p_yaw;
	core->set_plate(footprint);
	std::memcpy(previous_plate, core->get_plate().pose, sizeof(previous_plate));
	previous_plate[0] -= core->get_rise_left();
}

void BeadFillerSimulation::clear_plate() {
	ERR_FAIL_NULL(core);
	_wait_step_task();
	core->clear_plate();
}

Vector3 BeadFillerSimulation::get_plate_plane(float p_blend) {
	ERR_FAIL_NULL_V(core, Vector3());
	_wait_step_task();
	const BeadFillerPlate &plate = core->get_plate();
	if (!plate.present) {
		return Vector3(0.0f, (float)core->get_surface_height(), 0.0f);
	}
	const float blend = core->is_awake() ? CLAMP(p_blend, 0.0f, 1.0f) : 1.0f;
	float pose[3];
	for (int axis = 0; axis < 3; axis++) {
		pose[axis] = Math::lerp(previous_plate[axis], plate.pose[axis] - (axis == 0 ? core->get_rise_left() : 0.0f), blend);
	}
	const float slope_x = pose[1] * plate.cos_yaw + pose[2] * plate.sin_yaw;
	const float slope_z = -pose[1] * plate.sin_yaw + pose[2] * plate.cos_yaw;
	const float height = pose[0] - slope_x * plate.center_x - slope_z * plate.center_z;
	return Vector3(slope_x, height + (float)core->get_pile_offset(), slope_z);
}

void BeadFillerSimulation::clear_flaps() {
	_wait_step_task();
	flaps.clear();
	_apply_flaps();
}

void BeadFillerSimulation::add_flap(bool p_along_x, float p_sign, float p_hinge_position, float p_hinge_y, float p_length, float p_half_span, float p_elevation) {
	_wait_step_task();
	BeadFillerFlap flap;
	flap.along_x = p_along_x;
	flap.sign = p_sign;
	flap.hinge_position = p_hinge_position;
	flap.hinge_y = p_hinge_y;
	flap.length = p_length;
	flap.half_span = p_half_span;
	flap.elevation = p_elevation;
	flaps.push_back(flap);
	_apply_flaps();
}

void BeadFillerSimulation::_apply_flaps() {
	if (!core) {
		return;
	}
	std::vector<BeadFillerFlap> list;
	list.reserve(flaps.size());
	for (const BeadFillerFlap &flap : flaps) {
		list.push_back(flap);
	}
	core->set_flaps(list);
}

void BeadFillerSimulation::set_surroundings(RID p_space, uint32_t p_collision_mask, const TypedArray<RID> &p_excluded_bodies) {
	space = p_space;
	collision_mask = p_collision_mask;
	excluded_bodies.clear();
	for (int i = 0; i < p_excluded_bodies.size(); i++) {
		excluded_bodies.insert(p_excluded_bodies[i]);
	}
	// A stationary bead skips ray queries until its surroundings change.
	if (core) {
		for (BeadFillerWorldBead &bead : core->world_beads) {
			bead.floor_known = false;
		}
	}
}

BeadFillerFrame BeadFillerSimulation::_frame(const Transform3D &p_box, const Vector3 &p_velocity) {
	BeadFillerFrame frame;
	const Basis inverse = p_box.basis.inverse();
	for (int row = 0; row < 3; row++) {
		for (int column = 0; column < 3; column++) {
			frame.basis[row * 3 + column] = p_box.basis.rows[row][column];
			frame.inverse_basis[row * 3 + column] = inverse.rows[row][column];
		}
		frame.origin[row] = p_box.origin[row];
		frame.velocity[row] = p_velocity[row];
	}
	return frame;
}

void BeadFillerSimulation::trigger_impulse(float p_vertical_strength, const Vector2 &p_carry, const Vector2 &p_focus, float p_radial_burst) {
	ERR_FAIL_NULL(core);
	_wait_step_task();
	core->trigger_impulse(p_vertical_strength, p_carry.x, p_carry.y, p_focus.x, p_focus.y, p_radial_burst);
}

int BeadFillerSimulation::eject(int p_count, const Vector2 &p_bias, float p_energy, const Transform3D &p_box, const Vector3 &p_box_velocity, bool p_has_focus, const Vector2 &p_focus) {
	ERR_FAIL_NULL_V(core, 0);
	_wait_step_task();
	BeadFillerEjection ejection;
	ejection.count = p_count;
	ejection.bias_x = p_bias.x;
	ejection.bias_z = p_bias.y;
	ejection.energy = p_energy;
	ejection.has_focus = p_has_focus;
	ejection.focus_x = p_focus.x;
	ejection.focus_z = p_focus.y;
	return core->eject(ejection, _frame(p_box, p_box_velocity));
}

void BeadFillerSimulation::step_pile(float p_delta, const Vector3 &p_gravity, const Vector3 &p_inertial_acceleration, const Vector3 &p_angular_velocity, float p_agitation) {
	ERR_FAIL_NULL(core);
	_wait_step_task();
	BeadFillerMotion motion;
	for (int axis = 0; axis < 3; axis++) {
		motion.gravity[axis] = p_gravity[axis];
		motion.inertial_acceleration[axis] = p_inertial_acceleration[axis];
		motion.angular_velocity[axis] = p_angular_velocity[axis];
	}
	motion.agitation = p_agitation;
	_remember_pile();
	core->step_pile(p_delta, motion);
	if (core->are_beads_renumbered()) {
		_remember_pile();
	}
}

void BeadFillerSimulation::queue_pile_step(float p_delta, const Vector3 &p_gravity, const Vector3 &p_inertial_acceleration, const Vector3 &p_angular_velocity, float p_agitation) {
	ERR_FAIL_NULL(core);
	PendingStep ps;
	ps.delta = p_delta;
	for (int axis = 0; axis < 3; axis++) {
		ps.motion.gravity[axis] = p_gravity[axis];
		ps.motion.inertial_acceleration[axis] = p_inertial_acceleration[axis];
		ps.motion.angular_velocity[axis] = p_angular_velocity[axis];
	}
	ps.motion.agitation = p_agitation;
	queued_steps.push_back(ps);
}

void BeadFillerSimulation::dispatch_pile_steps() {
	ERR_FAIL_NULL(core);
	if (queued_steps.is_empty()) {
		return;
	}
	_wait_step_task();
	running_steps = queued_steps;
	queued_steps.clear();
	// Если куча спит и ни один шаг её не будит, фоновая задача не нужна.
	bool needs_work = core->is_awake();
	if (!needs_work) {
		for (int s = 0; s < running_steps.size(); s++) {
			const BeadFillerMotion &m = running_steps[s].motion;
			const double acc_sq = m.inertial_acceleration[0] * m.inertial_acceleration[0] +
					m.inertial_acceleration[1] * m.inertial_acceleration[1] +
					m.inertial_acceleration[2] * m.inertial_acceleration[2];
			const double rot_sq = m.angular_velocity[0] * m.angular_velocity[0] +
					m.angular_velocity[1] * m.angular_velocity[1] +
					m.angular_velocity[2] * m.angular_velocity[2];
			if (acc_sq > 0.85 * 0.85 || rot_sq > 0.45 * 0.45 || m.agitation > 0.08) {
				needs_work = true;
				break;
			}
		}
	}
	if (!needs_work) {
		for (int s = 0; s < running_steps.size(); s++) {
			core->step_pile(running_steps[s].delta, running_steps[s].motion);
		}
		running_steps.clear();
		return;
	}
	step_task = WorkerThreadPool::get_singleton()->add_native_task(&_run_async_steps, this, true, "BeadFillerStep");
}

void BeadFillerSimulation::sync_pile() {
	_wait_step_task();
}

void BeadFillerSimulation::step_world_beads(float p_delta, const Transform3D &p_box, const Vector3 &p_box_velocity) {
	ERR_FAIL_NULL(core);
	if (!core->has_active_world_beads()) {
		return;
	}
	// Шаг кучи и вылетевшие шарики берут случайные числа из одного ряда.
	_wait_step_task();
	previous_world.resize(BeadFillerCore::MAX_WORLD_BEADS * 3);
	previous_world_active.resize(BeadFillerCore::MAX_WORLD_BEADS);
	float *prev_w = previous_world.ptrw();
	uint8_t *prev_a = previous_world_active.ptrw();
	for (int i = 0; i < BeadFillerCore::MAX_WORLD_BEADS; i++) {
		const BeadFillerWorldBead &bead = core->world_beads[i];
		prev_w[i * 3] = (float)bead.x;
		prev_w[i * 3 + 1] = (float)bead.y;
		prev_w[i * 3 + 2] = (float)bead.z;
		prev_a[i] = bead.active ? 1 : 0;
	}
	space_state = space.is_valid() ? PhysicsServer3D::get_singleton()->space_get_direct_state(space) : nullptr;
	core->step_world_beads(p_delta, _frame(p_box, p_box_velocity), *this);
	space_state = nullptr;
}

double BeadFillerSimulation::floor_height(double p_x, double p_y, double p_z) {
	if (!space_state) {
		return p_y - FLOOR_SEARCH_DEPTH;
	}
	const double lift = 0.04;
	PS3DT::RayParameters ray;
	ray.from = Vector3(p_x, p_y + lift, p_z);
	ray.to = Vector3(p_x, p_y - FLOOR_SEARCH_DEPTH, p_z);
	ray.exclude = excluded_bodies;
	ray.collision_mask = collision_mask;
	PS3DT::RayResult hit;
	if (!space_state->intersect_ray(ray, hit)) {
		return p_y - FLOOR_SEARCH_DEPTH;
	}
	return hit.position.y;
}

void BeadFillerSimulation::confine(BeadFillerWorldBead &r_bead, double p_from_x, double p_from_y, double p_from_z) {
	if (!space_state) {
		return;
	}
	const Vector3 from(p_from_x, p_from_y, p_from_z);
	const Vector3 motion = Vector3(r_bead.x, r_bead.y, r_bead.z) - from;
	const real_t distance = motion.length();
	if (distance < 1e-6) {
		return;
	}
	const Vector3 direction = motion / distance;
	PS3DT::RayParameters ray;
	ray.from = from;
	ray.to = from + direction * (distance + r_bead.radius);
	ray.exclude = excluded_bodies;
	ray.collision_mask = collision_mask;
	PS3DT::RayResult hit;
	if (!space_state->intersect_ray(ray, hit) || Math::abs(hit.normal.y) > 0.7) {
		return;
	}
	Vector3 normal = hit.normal;
	if (normal.dot(direction) > 0.0) {
		normal = -normal;
	}
	const Vector3 position = hit.position + normal * r_bead.radius;
	r_bead.x = position.x;
	r_bead.y = MAX((double)position.y, r_bead.y);
	r_bead.z = position.z;
	const double normal_speed = r_bead.vx * normal.x + r_bead.vy * normal.y + r_bead.vz * normal.z;
	if (normal_speed < 0.0) {
		const double bounce = -(1.0 + WALL_RESTITUTION) * normal_speed;
		r_bead.vx += normal.x * bounce;
		r_bead.vy += normal.y * bounce;
		r_bead.vz += normal.z * bounce;
	}
}

void BeadFillerSimulation::floor_bounced(double p_speed, double p_x, double p_y, double p_z) {
	emit_signal(SNAME("floor_bounced"), p_speed, Vector3(p_x, p_y, p_z));
}

bool BeadFillerSimulation::is_awake() const {
	if (!core) {
		return false;
	}
	if (step_task != WorkerThreadPool::INVALID_TASK_ID) {
		return true;
	}
	return core->is_awake();
}

bool BeadFillerSimulation::has_world_beads() const {
	return core && core->has_active_world_beads();
}

void BeadFillerSimulation::clear_world_beads() {
	ERR_FAIL_NULL(core);
	core->clear_world_beads();
}

float BeadFillerSimulation::get_shear_agitation() const {
	return core ? (float)core->get_shear_agitation() : 0.0f;
}

int BeadFillerSimulation::get_bead_count() const {
	return core ? core->get_total_count() : 0;
}

int BeadFillerSimulation::get_visible_bead_count() const {
	return core ? core->get_visible_count() : 0;
}

int BeadFillerSimulation::get_dynamic_bead_count() const {
	return core ? core->get_dynamic_count() : 0;
}

int BeadFillerSimulation::get_world_bead_capacity() const {
	return BeadFillerCore::MAX_WORLD_BEADS;
}

float BeadFillerSimulation::get_bed_height(const Vector2 &p_point) const {
	ERR_FAIL_NULL_V(core, 0.0f);
	return (float)core->backing_bed_height(p_point.x, p_point.y);
}

int BeadFillerSimulation::_write_pile_buffer(double p_blend) {
	const int total = core->get_total_count();
	const bool blend = p_blend < 1.0 && previous_pile.size() == total * 3;
	const float blend_f = (float)p_blend;
	const float jump_limit_sq = (float)(BLEND_JUMP_LIMIT * BLEND_JUMP_LIMIT);
	const float *previous = previous_pile.ptr();
	if (pile_buffer.size() != total * INSTANCE_FLOATS) {
		pile_buffer.resize(total * INSTANCE_FLOATS);
		std::memset(pile_buffer.ptrw(), 0, pile_buffer.size() * sizeof(float));
	}
	float *buffer = pile_buffer.ptrw();

	const float *px_p = core->px.data();
	const float *pz_p = core->pz.data();
	const float *rad_p = core->rad.data();
	const float *cr_p = core->color_r.data();
	const float *cg_p = core->color_g.data();
	const float *cb_p = core->color_b.data();
	const float *ao_p = core->ao.data();

	// Пишем в начало буфера только видимые шарики; остальные отсекаются через multimesh_set_visible_instances.
	const int vis_count = (int)core->visible_indices.size();
	const int32_t *vis_ptr = core->visible_indices.data();
	for (int slot = 0; slot < vis_count; slot++) {
		const int i = vis_ptr[slot];
		float x = px_p[i];
		float y = core->get_drawn_height(i);
		float z = pz_p[i];
		if (blend) {
			const float from_x = previous[i];
			const float from_y = previous[total + i];
			const float from_z = previous[total * 2 + i];
			const float dx = x - from_x;
			const float dy = y - from_y;
			const float dz = z - from_z;
			if (dx * dx + dy * dy + dz * dz < jump_limit_sq) {
				x = from_x + dx * blend_f;
				y = from_y + dy * blend_f;
				z = from_z + dz * blend_f;
			}
		}
		write_instance(buffer + slot * INSTANCE_FLOATS, x, y, z, rad_p[i], cr_p[i], cg_p[i], cb_p[i], ao_p[i]);
	}
	return vis_count;
}

PackedFloat32Array BeadFillerSimulation::get_pile_buffer() {
	ERR_FAIL_NULL_V(core, PackedFloat32Array());
	_wait_step_task();
	_write_pile_buffer(1.0);
	return pile_buffer;
}

bool BeadFillerSimulation::update_pile_multimesh(RID p_multimesh, float p_blend) {
	ERR_FAIL_NULL_V(core, false);
	_wait_step_task();
	if (!core->pile_dirty && !core->pile_color_dirty && !pile_blending) {
		return false;
	}
	core->pile_dirty = false;
	core->pile_color_dirty = false;
	pile_blending = core->is_awake();
	const int visible = _write_pile_buffer(pile_blending ? CLAMP((double)p_blend, 0.0, 1.0) : 1.0);
	RenderingServer *rs = RenderingServer::get_singleton();
	rs->multimesh_set_buffer(p_multimesh, pile_buffer);
	rs->multimesh_set_visible_instances(p_multimesh, visible);
	return true;
}

bool BeadFillerSimulation::update_world_multimeshes(RID p_beads, RID p_shadows, float p_blend) {
	ERR_FAIL_NULL_V(core, false);
	if (!core->world_dirty && !world_blending) {
		return false;
	}
	core->world_dirty = false;
	world_blending = core->has_active_world_beads();
	const float blend = world_blending ? (float)CLAMP((double)p_blend, 0.0, 1.0) : 1.0f;
	const bool has_previous = previous_world.size() == BeadFillerCore::MAX_WORLD_BEADS * 3;
	if (world_buffer.size() != BeadFillerCore::MAX_WORLD_BEADS * INSTANCE_FLOATS) {
		world_buffer.resize(BeadFillerCore::MAX_WORLD_BEADS * INSTANCE_FLOATS);
	}
	if (shadow_buffer.size() != BeadFillerCore::MAX_WORLD_BEADS * SHADOW_FLOATS) {
		shadow_buffer.resize(BeadFillerCore::MAX_WORLD_BEADS * SHADOW_FLOATS);
	}
	float *buffer = world_buffer.ptrw();
	float *shadows = shadow_buffer.ptrw();
	const float *prev_w = previous_world.ptr();
	const uint8_t *prev_a = previous_world_active.ptr();

	// Каждый вылетевший шарик остаётся в своём постоянном слоте i (чистые векторы движения TAA без сдвигов);
	// неактивные слоты припаркованы с нулевым масштабом у первого активного шарика, чтобы не раздувать авто-AABB.
	int max_active_slot = -1;
	float park_x = 0.0f, park_y = 0.0f, park_z = 0.0f;
	for (int i = 0; i < BeadFillerCore::MAX_WORLD_BEADS; i++) {
		const BeadFillerWorldBead &bead = core->world_beads[i];
		if (bead.active && bead.scale > 0.002) {
			park_x = (float)bead.x;
			park_y = (float)bead.y;
			park_z = (float)bead.z;
			break;
		}
	}

	for (int i = 0; i < BeadFillerCore::MAX_WORLD_BEADS; i++) {
		const BeadFillerWorldBead &bead = core->world_beads[i];
		float *shadow = shadows + i * SHADOW_FLOATS;
		if (!bead.active || bead.scale <= 0.002) {
			write_instance(buffer + i * INSTANCE_FLOATS, park_x, park_y, park_z, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f);
			shadow[0] = 0.0f;
			shadow[1] = 0.0f;
			shadow[2] = 0.0f;
			shadow[3] = park_x;
			shadow[4] = 0.0f;
			shadow[5] = 0.0f;
			shadow[6] = 0.0f;
			shadow[7] = park_y;
			shadow[8] = 0.0f;
			shadow[9] = 0.0f;
			shadow[10] = 0.0f;
			shadow[11] = park_z;
			continue;
		}
		float x = (float)bead.x;
		float y = (float)bead.y;
		float z = (float)bead.z;
		if (has_previous && prev_a[i]) {
			const float px0 = prev_w[i * 3];
			const float py0 = prev_w[i * 3 + 1];
			const float pz0 = prev_w[i * 3 + 2];
			x = px0 + (x - px0) * blend;
			y = py0 + (y - py0) * blend;
			z = pz0 + (z - pz0) * blend;
		}
		const float radius = (float)(bead.radius * bead.scale);
		write_instance(buffer + i * INSTANCE_FLOATS, x, y, z, radius, (float)bead.color[0], (float)bead.color[1], (float)bead.color[2], 1.0f);

		const float floor_y = (float)bead.floor_y;
		const float height = MAX(0.0f, y - radius - floor_y);
		const float size = radius * ((float)SHADOW_SIZE + height * (float)SHADOW_GROWTH) * MAX(0.0f, 1.0f - height / (float)SHADOW_FADE_HEIGHT);
		shadow[0] = size;
		shadow[1] = 0.0f;
		shadow[2] = 0.0f;
		shadow[3] = x;
		shadow[4] = 0.0f;
		shadow[5] = size;
		shadow[6] = 0.0f;
		shadow[7] = floor_y + (float)SHADOW_LIFT;
		shadow[8] = 0.0f;
		shadow[9] = 0.0f;
		shadow[10] = size;
		shadow[11] = z;
		max_active_slot = i;
	}

	const int visible_slots = max_active_slot + 1;
	RenderingServer *rs = RenderingServer::get_singleton();
	rs->multimesh_set_buffer(p_beads, world_buffer);
	rs->multimesh_set_visible_instances(p_beads, visible_slots);
	rs->multimesh_set_buffer(p_shadows, shadow_buffer);
	rs->multimesh_set_visible_instances(p_shadows, visible_slots);
	return true;
}

BeadFillerSimulation::~BeadFillerSimulation() {
	_wait_step_task();
	if (core) {
		delete core;
	}
}
