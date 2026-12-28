// lestoroer#bead-filler
#pragma once

#include <cmath>
#include <cstdint>
#include <vector>

// Полость коробки в её локальных осях, метры: Y вверх, начало — центр дна.
struct BeadFillerShape {
	double inner_half_x = 0.1868;
	double inner_half_z = 0.1378;
	// Верх стенок: до него засыпан наполнитель.
	double rim_y = 0.2714;
	double outer_half_x = 0.19;
	double outer_half_z = 0.141;
	double outer_height = 0.274;
	// Внутреннее дно коробки; куча, до которой оно не достаёт, стоит на собственной опоре.
	double floor_y = -1e6;
};

// Раскрытая створка: шарик, вылетевший из коробки, отскакивает от неё.
struct BeadFillerFlap {
	bool along_x = false;
	double sign = 1.0;
	double hinge_position = 0.0;
	double hinge_y = 0.0;
	double length = 0.0;
	double half_span = 0.0;
	// Угол над горизонтом наружу, радианы; у свисающей створки отрицательный.
	double elevation = 0.0;
};

// Движение коробки за шаг в её локальных осях.
struct BeadFillerMotion {
	double gravity[3] = { 0.0, -9.81, 0.0 };
	double inertial_acceleration[3] = { 0.0, 0.0, 0.0 };
	double angular_velocity[3] = { 0.0, 0.0, 0.0 };
	// 0…1: коробку несут или трясут; от него зависит затухание в покое.
	double agitation = 0.0;
};

// Положение коробки в мире: точка мира = basis * локальная + origin. Матрицы по строкам.
struct BeadFillerFrame {
	double basis[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
	double inverse_basis[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
	double origin[3] = { 0, 0, 0 };
	double velocity[3] = { 0, 0, 0 };
};

struct BeadFillerEjection {
	int count = 0;
	// Направление в плоскости коробки, куда вылетает большая часть шариков; нулевое — во все стороны.
	double bias_x = 0.0;
	double bias_z = 0.0;
	double energy = 0.5;
	// Точка клика в осях коробки: шарики выбираются ближе к ней.
	bool has_focus = false;
	double focus_x = 0.0;
	double focus_z = 0.0;
};

// Место вещи поверх шариков в плане коробки: прямоугольник, повёрнутый вокруг вертикали.
struct BeadFillerFootprint {
	double center_x = 0.0;
	double center_z = 0.0;
	double half_u = 0.0;
	double half_v = 0.0;
	double yaw = 0.0;
};

// Вещь поверх шариков: жёсткая пластина. Её высоту и наклон держат шарики, в плане она стоит на месте.
struct BeadFillerPlate {
	bool present = false;
	float center_x = 0.0f, center_z = 0.0f;
	float half_u = 0.0f, half_v = 0.0f;
	float cos_yaw = 1.0f, sin_yaw = 0.0f;
	// Нижняя грань: pose[0] + pose[1] * u + pose[2] * v в осях кучи.
	float pose[3] = { 0.0f, 0.0f, 0.0f };
	float prev_pose[3] = { 0.0f, 0.0f, 0.0f };
	float velocity[3] = { 0.0f, 0.0f, 0.0f };
	float inv_mass[3] = { 0.0f, 0.0f, 0.0f };

	float height_at(const float p_pose[3], float p_u, float p_v) const { return p_pose[0] + p_pose[1] * p_u + p_pose[2] * p_v; }
	// Расстояние по вертикали до наклонной грани на единицу расстояния по нормали.
	float vertical_stretch() const { return std::sqrt(1.0f + pose[1] * pose[1] + pose[2] * pose[2]); }
	// Самое большое смещение угла между двумя положениями.
	float corner_travel(const float p_from[3], const float p_to[3]) const;
};

// Ближайшая к шарику точка пластины и вынос шарика за её край, всё в плане.
struct BeadFillerPlateContact {
	float u, v;
	float out_u, out_v;
	float out_squared;
};

struct BeadFillerWorldBead {
	bool active = false;
	double x = 0, y = -10, z = 0;
	double vx = 0, vy = 0, vz = 0;
	double radius = 0.009;
	double color[3] = { 1, 0.8, 0.9 };
	double age = 0;
	// Шарик ещё поднимается из полости: наружные стенки его не касаются, внутренние не выпускают.
	bool leaving_cavity = false;
	double rest_time = 0;
	double max_life = 4.0;
	double fade_start_age = 3.5;
	double scale = 0;
	double restitution = 0.6;
	double roll_deceleration = 0.65;
	double wobble_phase = 0;
	double wobble_frequency = 7;
	double wobble_amplitude = 0.08;
	int bounce_count = 0;
	// Высота опоры под шариком на последнем шаге.
	double floor_y = 0;
	bool floor_known = false;
};

// Мир вокруг коробки для вылетевших шариков.
class BeadFillerSurroundings {
public:
	virtual ~BeadFillerSurroundings() {}
	// Высота опоры под точкой.
	virtual double floor_height(double p_x, double p_y, double p_z) = 0;
	// Шарик прошёл из прежней точки в текущую: упёршийся в преграду останавливается у неё и отскакивает.
	virtual void confine(BeadFillerWorldBead &r_bead, double p_from_x, double p_from_y, double p_from_z) = 0;
	virtual void floor_bounced(double p_speed, double p_x, double p_y, double p_z) = 0;
};

// Наполнитель коробки из пенопластовых шариков: зернистая куча в полости и шарики, вылетевшие наружу.
class BeadFillerCore {
public:
	static const int MAX_WORLD_BEADS = 96;

	BeadFillerCore(const BeadFillerShape &p_shape, uint32_t p_seed);

	int get_dynamic_count() const { return dynamic_count; }
	int get_static_count() const { return static_count; }
	int get_total_count() const { return total_count; }
	int get_visible_count() const { return (int)visible_indices.size(); }

	void set_flaps(const std::vector<BeadFillerFlap> &p_flaps) { flaps = p_flaps; }

	// Насколько поверхность кучи ниже поверхности полной коробки. Куча опускается целиком, пока её основание
	// не встанет на дно коробки; ниже уровень держит число шариков, и все они живые. Число меняет следующий step_pile.
	void set_fill_depth(double p_depth);
	// Кладёт вещь на шарики; спящую кучу она не будит.
	void set_plate(const BeadFillerFootprint &p_footprint);
	void clear_plate() { plate.present = false; }
	const BeadFillerPlate &get_plate() const { return plate; }
	// Рассчитывает кучу до покоя сразу: коробку, которую не видно.
	void settle();
	// Сдвиг осей расчёта кучи относительно коробки по высоте.
	double get_pile_offset() const { return pile_offset; }
	// Куча, вернувшаяся со дна на опору, в расчёте стоит на ней сразу. Рисуется она ниже и выезжает плавно.
	float get_rise_left() const { return rise_left; }
	float get_drawn_height(int p_index) const;
	bool is_on_carton_floor() const { return on_carton_floor; }
	// Верх шариков над основанием коробки, средний по площади.
	double get_surface_height() const;

	// Толчок кучи: постановка на опору или клик.
	void trigger_impulse(double p_vertical_strength, double p_carry_x, double p_carry_z, double p_focus_x, double p_focus_z, double p_radial_burst);
	// Выбрасывает верхние шарики через край; их места занимают новые в глубине кучи.
	int eject(const BeadFillerEjection &p_ejection, const BeadFillerFrame &p_frame);
	void step(double p_delta, const BeadFillerMotion &p_motion, const BeadFillerFrame &p_frame, BeadFillerSurroundings &p_surroundings);
	void step_pile(double p_delta, const BeadFillerMotion &p_motion);
	// Последний шаг поменял шарики номерами: сглаживать их положение между шагами нельзя.
	bool are_beads_renumbered() const { return beads_renumbered; }
	void step_world_beads(double p_delta, const BeadFillerFrame &p_frame, BeadFillerSurroundings &p_surroundings);

	bool is_awake() const { return awake; }
	// Высота подложки под неподвижным основанием кучи.
	double backing_bed_height(double p_x, double p_z) const;
	bool has_active_world_beads() const;
	void clear_world_beads();
	double get_shear_agitation() const { return smoothed_shear_agitation; }

	// Положения, радиусы, затенение и цвета: сначала подвижные шарики, затем неподвижное основание.
	std::vector<float> px, py, pz, rad, ao, color_r, color_g, color_b;
	std::vector<float> vx, vy, vz;
	// Индексы потенциально видимых шариков: глубоко засыпанные скрыты верхними слоями и не рисуются.
	std::vector<int32_t> visible_indices;
	BeadFillerWorldBead world_beads[MAX_WORLD_BEADS];

	bool pile_dirty = true;
	bool pile_color_dirty = true;
	bool world_dirty = true;

private:
	struct SubstepResult {
		float shear = 0.0f;
		int awake_count = 0;
		float max_awake_speed = 0.0f;
	};

	// Разделение горячих данных: 16 байт координат и радиуса (4 шарика в одной строке кеша L1)
	// для быстрого отсечения 80 % непересекающихся пар, и вспомогательные поля при фактическом контакте.
	struct alignas(16) HotPosRad {
		float px, py, pz, rad;
	};
	struct HotAux {
		float prev_x, prev_y, prev_z, inv_mass;
		float exposed, rest;
		int32_t orig_index;
		uint8_t upper_count;
		uint8_t grounded;
		uint8_t pad0;
		uint8_t pad1;
	};

	BeadFillerShape shape;
	float inner_half_x = 0.0f;
	float inner_half_z = 0.0f;
	float inv_inner_w = 0.0f;
	float inv_inner_d = 0.0f;
	float backing_floor_y = 0.0f;
	float sim_floor_y = 0.0f;
	float carry_ceiling_y = 0.0f;

	int dynamic_count = 0;
	int static_count = 0;
	int total_count = 0;
	// Шарики [0, simulated_count) участвуют в расчёте: на дне коробки — и бывшее неподвижное основание.
	int simulated_count = 0;

	double fill_depth = 0.0;
	float pile_offset = 0.0f;
	bool on_carton_floor = false;
	bool fill_changed = false;
	bool beads_renumbered = false;
	float rise_left = 0.0f;
	// Высота, от которой отсчитывается подвижность верхних слоёв: у неполной кучи она следует за поверхностью.
	float activity_floor_y = 0.0f;
	// Радиус шарика в куче и место основания под полной кучей.
	std::vector<float> full_rad;
	std::vector<float> base_x, base_y, base_z, base_rad;

	// Трёхмерная сетка с одноячеечной каймой со всех сторон: соседи берутся по смещению без проверок границ.
	float grid_min_x = 0.0f, grid_min_y = 0.0f, grid_min_z = 0.0f;
	int grid_nx = 0, grid_ny = 0, grid_nz = 0;
	int pad_nx = 0, pad_ny = 0, pad_nz = 0, pad_total = 0;
	int neighbor_strides[13] = {};
	int height_field_nx = 0, height_field_nz = 0;

	std::vector<float> target_rad;
	std::vector<float> prev_x, prev_y, prev_z;
	std::vector<float> inv_mass, mu_scale, exposed, rest;
	std::vector<uint8_t> upper_count, grounded;

	// Рабочие буферы сетки и отсортированных по ячейкам шариков: переиспользуются без выделений памяти.
	std::vector<int32_t> bead_cell;
	std::vector<int32_t> cell_count;
	std::vector<int32_t> cell_start;
	std::vector<int32_t> cell_end;
	std::vector<uint8_t> cell_has_awake;
	std::vector<int32_t> occupied_cells;
	std::vector<HotPosRad> sorted_pos;
	std::vector<HotAux> sorted_aux;

	std::vector<float> dynamic_cover_field;
	std::vector<float> min_cover_field;
	std::vector<int32_t> dynamic_cell_index;
	std::vector<int32_t> static_cell_index;
	std::vector<float> static_wall_ao;
	std::vector<uint8_t> in_visible_list;

	BeadFillerPlate plate;
	float still_plate[3] = { 0.0f, 0.0f, 0.0f };
	std::vector<BeadFillerFlap> flaps;
	int world_bead_cursor = 0;

	double smoothed_shear_agitation = 0.0;
	bool awake = false;
	double calm_seconds = 0.0;
	std::vector<float> still_x, still_y, still_z;
	double still_seconds = 0.0;
	int relax_steps = 0;
	bool has_growing_beads = false;

	uint32_t random_state = 0;

	double random();
	void pick_pastel_color(int p_index);
	int height_field_index(float p_x, float p_z) const;
	float backing_bed_height_f(float p_x, float p_z) const;
	float dynamic_support_y_f(float p_x, float p_z) const;
	void initialize_bed();
	double pile_offset_on_floor() const { return shape.floor_y - (double)backing_floor_y; }
	int beads_for_fill() const;
	void place_pile();
	void apply_fill();
	void put_base_on_floor();
	void raise_base_from_floor();
	void swap_beads(int p_a, int p_b);
	void remove_buried_beads(int p_count);
	void add_beads(int p_count);
	float free_radius(const std::vector<int32_t> &p_near, float p_x, float p_y, float p_z, int p_ignore, float p_enough) const;
	void near_floor_beads(std::vector<int32_t> &r_near) const;
	void place_on_floor(int p_index, std::vector<int32_t> &r_near);
	void update_pile_surface();
	void step_radii(float p_step);
	BeadFillerPlateContact plate_contact(float p_x, float p_z) const;
	float push_plate(float p_depth, float p_u, float p_v, float p_normal_y, float p_bead_weight);
	void keep_in_cavity(HotPosRad &r_bead) const;
	void predict_plate(float p_dt, float p_acceleration);
	void press_plate(HotPosRad *p_beads, HotAux *p_aux, int p_count, bool p_warmup, bool p_hold_plate);
	void keep_plate_above_floor();
	void seat_plate();
	void lift_buried_plate();
	void lift_plate_off_beads();
	void wake_all();
	void sleep_all();
	void fall_asleep();
	void separate_beads();
	bool is_pile_still() const;
	SubstepResult substep_range(int p_start, int p_end, float p_dt, const float p_gravity[3], const float p_inertial[3], const float p_angular[3], float p_agitation, bool p_warmup, bool p_backing_floor);
	static inline void resolve_pair_hot(HotPosRad &r_pa, HotPosRad &r_pb, HotAux &r_aa, HotAux &r_ab, uint8_t &r_awake_a, uint8_t &r_awake_b, float p_kinetic_friction, bool p_static_friction, bool p_warmup, bool p_record_contacts);
	void update_ambient_occlusion_and_visibility(float p_alpha, bool p_compact_visible);
	BeadFillerWorldBead &allocate_world_bead();
	void climb_out_of_cavity(BeadFillerWorldBead &r_bead, const BeadFillerFrame &p_frame, double p_inv_world_scale);
	void collide_world_bead_with_box(BeadFillerWorldBead &r_bead, const BeadFillerFrame &p_frame, double p_inv_world_scale);
};
