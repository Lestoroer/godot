// lestoroer#bead-filler
#pragma once

#include "bead_filler_core.h"

#include "core/object/ref_counted.h"
#include "core/object/worker_thread_pool.h"
#include "core/templates/hash_set.h"
#include "core/variant/typed_array.h"

class PhysicsDirectSpaceState3D;

// Наполнитель одной коробки для скриптов игры: расчёт идёт в осях коробки (фоновый поток),
// вылетевшие шарики — в мире, на видеокарту отправляются только потенциально видимые шарики.
class BeadFillerSimulation : public RefCounted, BeadFillerSurroundings {
	GDCLASS(BeadFillerSimulation, RefCounted);

	struct PendingStep {
		float delta = 0.0f;
		BeadFillerMotion motion;
	};

	BeadFillerCore *core = nullptr;
	Vector<BeadFillerFlap> flaps;
	RID space;
	uint32_t collision_mask = 0;
	HashSet<RID> excluded_bodies;
	PhysicsDirectSpaceState3D *space_state = nullptr;
	Vector<float> pile_buffer;
	Vector<float> world_buffer;
	Vector<float> shadow_buffer;
	// Положения перед последним шагом: между шагами расчёта кадр показывает промежуточное состояние.
	Vector<float> previous_pile;
	float previous_plate[3] = {};
	Vector<float> previous_world;
	Vector<uint8_t> previous_world_active;
	bool pile_blending = false;
	bool world_blending = false;

	// Фоновый расчёт кучи: главный поток запускает шаг в WorkerThreadPool и забирает результат в следующем кадре.
	WorkerThreadPool::TaskID step_task = WorkerThreadPool::INVALID_TASK_ID;
	Vector<PendingStep> queued_steps;
	Vector<PendingStep> running_steps;

	static void _run_async_steps(void *p_userdata);
	void _wait_step_task();
	int _write_pile_buffer(double p_blend);
	void _remember_pile();

	static BeadFillerFrame _frame(const Transform3D &p_box, const Vector3 &p_velocity);
	void _apply_flaps();

	virtual double floor_height(double p_x, double p_y, double p_z) override;
	virtual void confine(BeadFillerWorldBead &r_bead, double p_from_x, double p_from_y, double p_from_z) override;
	virtual void floor_bounced(double p_speed, double p_x, double p_y, double p_z) override;

protected:
	static void _bind_methods();

public:
	// Полость и наружный габарит коробки в её осях: половины ширины и глубины, высота верха стенок и внутреннего дна.
	void setup(const Vector2 &p_inner_half, float p_rim_y, const Vector2 &p_outer_half, float p_outer_height, int p_seed, float p_floor_y = -1e6f, float p_fill_depth = 0.0f);
	// На сколько поверхность кучи ниже, чем у полной коробки; глубина до самого дна опустошает коробку.
	// Шарики остаются целыми и лежат на дне. Их число меняет следующий шаг кучи, в фоновом потоке.
	void set_fill_depth(float p_depth);
	// Сдвиг кучи по высоте: буфер MultiMesh записан без него.
	float get_pile_offset() const;
	// Куча лежит на дне коробки, подложки под ней нет.
	bool is_on_carton_floor();
	// Верх шариков над основанием коробки, средний по площади.
	float get_surface_height();
	// Кладёт на шарики вещь: место в плане и поворот вокруг вертикали. Шарики держат её снизу и на неё не закатываются.
	void set_plate(const Vector2 &p_center, const Vector2 &p_half, float p_yaw);
	void clear_plate();
	// Плоскость под вещью: наклон вдоль X, высота над основанием коробки у её оси, наклон вдоль Z. Без вещи — верх шариков.
	Vector3 get_plate_plane(float p_blend);
	void clear_flaps();
	// Раскрытая створка: петля вдоль X или Z на расстоянии hinge_position от центра, elevation — угол над горизонтом наружу.
	void add_flap(bool p_along_x, float p_sign, float p_hinge_position, float p_hinge_y, float p_length, float p_half_span, float p_elevation);
	// Мир вылетевших шариков: они опираются на тела маски и отскакивают от них; тела самой коробки исключаются.
	void set_surroundings(RID p_space, uint32_t p_collision_mask, const TypedArray<RID> &p_excluded_bodies);

	void trigger_impulse(float p_vertical_strength, const Vector2 &p_carry, const Vector2 &p_focus, float p_radial_burst);
	int eject(int p_count, const Vector2 &p_bias, float p_energy, const Transform3D &p_box, const Vector3 &p_box_velocity, bool p_has_focus, const Vector2 &p_focus);
	// Синхронный шаг кучи (для тестов и отладки).
	void step_pile(float p_delta, const Vector3 &p_gravity, const Vector3 &p_inertial_acceleration, const Vector3 &p_angular_velocity, float p_agitation);
	// Асинхронный пакет шагов кучи: накапливает шаги в кадре и запускает расчёт в пуле потоков.
	void queue_pile_step(float p_delta, const Vector3 &p_gravity, const Vector3 &p_inertial_acceleration, const Vector3 &p_angular_velocity, float p_agitation);
	void dispatch_pile_steps();
	void sync_pile();
	void step_world_beads(float p_delta, const Transform3D &p_box, const Vector3 &p_box_velocity);

	bool is_awake() const;
	bool has_world_beads() const;
	// Убирает вылетевшие шарики: коробку убрали из комнаты.
	void clear_world_beads();
	float get_shear_agitation() const;
	int get_bead_count() const;
	int get_visible_bead_count() const;
	int get_dynamic_bead_count() const;
	int get_world_bead_capacity() const;

	float get_bed_height(const Vector2 &p_point) const;

	// Буферы MultiMesh: преобразование, цвет и затенение в custom.r; видимы только не засыпанные шарики.
	bool update_pile_multimesh(RID p_multimesh, float p_blend);
	// Вылетевшие шарики и пятна тени под ними: рисуются только активные экземпляры.
	bool update_world_multimeshes(RID p_beads, RID p_shadows, float p_blend);
	PackedFloat32Array get_pile_buffer();

	~BeadFillerSimulation();
};
