// lestoroer#bead-filler
#include "bead_filler_core.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace {

const double PI_D = 3.141592653589793;
const float PI_F = 3.14159265f;
const float RADIUS_MIN = 0.0079f;
const float RADIUS_MAX = 0.0103f;
// Больше двух наибольших радиусов: соседей ищут только в смежных ячейках.
const float CELL_SIZE = 0.0215f;
const float INV_CELL_SIZE = 1.0f / CELL_SIZE;
// Расстояния засыпки от верха стенок.
const double BACKING_BELOW_RIM = 0.0934;
const double SUPPORT_ABOVE_BACKING = 0.0135;
const double CEILING_ABOVE_RIM = 0.0021;
// Осевшая поверхность кучи над опорой подвижных слоёв; на столько же от неё отсчитываются отклик и потолок.
const float SETTLED_LAYERS_HEIGHT = 0.0644f;
const float CEILING_ABOVE_SURFACE = 0.0176f;
// Доля всех шариков на дне коробки: у почти пустой и прирост до глубины полной кучи. Последней вещи достаётся
// слой, который ещё закрывает картон.
const double FLOOR_SHARE_EMPTY = 0.059;
const double FLOOR_SHARE_GAIN = 0.817;
// На дне разлетается вся куча, а не верхние слои: полный разлёт с каждым кликом сгребал бы её к стенкам.
const float BURST_ON_FLOOR = 0.3f;
// Шарики появляются и уходят, меняя радиус: метры в секунду и доля радиуса у нового.
const float RADIUS_SPEED = 0.036f;
const float NEWBORN_RADIUS = 0.32f;
const float PILE_RISE_SPEED = 0.06f;
const int SETTLE_STEPS = 600;
// Перед сном вес уже не сжимает кучу: шарики расходятся до касания и застывают.
const int RELAX_STEPS = 30;
const float RELAXED_TRAVEL = 0.00004f;
// Полёт вылетевших шариков.
const double WORLD_GRAVITY = 8.65;
const double AIR_DRAG = 1.12;
// Пластина в массах шарика; дальше наклона вещь соскользнула бы. Шарик, попавший на неё, скатывается за край.
const float PLATE_MASS = 3.0f;
const float PLATE_MAX_SLOPE = 0.35f;
const float PLATE_DAMPING = 15.0f;
// Шарики поправляют положение пластины рывками; больше этой скорости угла она от них не набирает.
const float PLATE_MAX_SPEED = 0.35f;
// Один шарик сдвигает пластину за проход не дальше этого, остальное отступает сам: выдавленный у края шарик её не подбрасывает.
const float PLATE_MAX_SHIFT = 0.0008f;
const float PLATE_SHED_STEP = 0.002f;
// Шаг укладки шариков и ячейки поля высот.
const double COLUMN_SPACING = 0.3736 / 20.0;
const double STATIC_ROW_SPACING = 0.2756 / 17.0;
const double DYNAMIC_ROW_SPACING = 0.2756 / 15.0;
const double DYNAMIC_LAYERS = 3.6;
const double HEIGHT_FIELD_SPACING_X = 0.3736 / 18.0;
const double HEIGHT_FIELD_SPACING_Z = 0.2756 / 14.0;
// Глубина ниже минимального свода соседних ячеек (3×3), под которой шарик полностью скрыт верхними слоями.
const float OCCLUSION_CULL_DEPTH = 0.020f;
// Шарики, зажатые у стенок без опоры снизу, дрожат на месте и сами не засыпают. Если за окно ни один
// бодрствующий шарик не ушёл дальше предела, куча неподвижна на вид и засыпает целиком.
const double STILLNESS_WINDOW = 0.25;
const float STILLNESS_TRAVEL_SQ = 0.001f * 0.001f;

// Каждая пара смежных ячеек проверяется один раз.
const int NEIGHBOR_OFFSETS[13][3] = {
	{ 1, 0, 0 }, { -1, 1, 0 }, { 0, 1, 0 }, { 1, 1, 0 }, { -1, -1, 1 }, { 0, -1, 1 }, { 1, -1, 1 },
	{ -1, 0, 1 }, { 0, 0, 1 }, { 1, 0, 1 }, { -1, 1, 1 }, { 0, 1, 1 }, { 1, 1, 1 }
};

struct PaletteColor {
	uint32_t hex;
	double weight;
};

const PaletteColor PASTEL_PALETTE[] = {
	{ 0xf7abc7, 1.55 }, { 0xf498b8, 1.05 }, { 0xfbd0df, 1.15 }, { 0x9bcbf5, 1.45 }, { 0x86bdf0, 1.0 },
	{ 0xc2dff9, 1.1 }, { 0xccb4ed, 1.35 }, { 0xddd0f7, 1.05 }, { 0xace3d4, 1.1 }, { 0xc8efe4, 0.8 },
	{ 0xf7efc3, 0.95 }, { 0xfaf5d9, 0.7 }, { 0xf8f4f7, 1.35 }, { 0xf2ecf3, 0.9 }, { 0xfad0bc, 0.9 }
};
const int PALETTE_SIZE = sizeof(PASTEL_PALETTE) / sizeof(PASTEL_PALETTE[0]);

constexpr double PALETTE_TOTAL_WEIGHT = 1.55 + 1.05 + 1.15 + 1.45 + 1.0 + 1.1 + 1.35 + 1.05 + 1.1 + 0.8 + 0.95 + 0.7 + 1.35 + 0.9 + 0.9;

inline float clampf_fast(float p_value, float p_min, float p_max) {
	return p_value < p_min ? p_min : (p_value > p_max ? p_max : p_value);
}

inline double clampd_fast(double p_value, double p_min, double p_max) {
	return p_value < p_min ? p_min : (p_value > p_max ? p_max : p_value);
}

inline double srgb_to_linear(double p_value) {
	return p_value < 0.04045 ? p_value * 0.0773993808 : std::pow(p_value * 0.9478672986 + 0.0521327014, 2.4);
}

inline double hue_to_rgb(double p_p, double p_q, double p_t) {
	if (p_t < 0.0) {
		p_t += 1.0;
	}
	if (p_t > 1.0) {
		p_t -= 1.0;
	}
	if (p_t < 1.0 / 6.0) {
		return p_p + (p_q - p_p) * 6.0 * p_t;
	}
	if (p_t < 1.0 / 2.0) {
		return p_q;
	}
	if (p_t < 2.0 / 3.0) {
		return p_p + (p_q - p_p) * 6.0 * (2.0 / 3.0 - p_t);
	}
	return p_p;
}

inline void transform_vector(const double p_matrix[9], const double p_vector[3], double r_result[3]) {
	r_result[0] = p_matrix[0] * p_vector[0] + p_matrix[1] * p_vector[1] + p_matrix[2] * p_vector[2];
	r_result[1] = p_matrix[3] * p_vector[0] + p_matrix[4] * p_vector[1] + p_matrix[5] * p_vector[2];
	r_result[2] = p_matrix[6] * p_vector[0] + p_matrix[7] * p_vector[1] + p_matrix[8] * p_vector[2];
}

// Кеш осевшей кучи по размерам полости: вторая коробка и копия (Ctrl+D) готовы за доли миллисекунды.
struct BedTemplateKey {
	int32_t hx;
	int32_t hz;
	int32_t rim;
	int32_t floor;
	bool operator==(const BedTemplateKey &p_other) const {
		return hx == p_other.hx && hz == p_other.hz && rim == p_other.rim && floor == p_other.floor;
	}
};

struct BedTemplateHash {
	size_t operator()(const BedTemplateKey &p_key) const {
		uint64_t h = (uint64_t)(uint32_t)p_key.hx * 0x9e3779b185ebca87ull;
		h ^= (uint64_t)(uint32_t)p_key.hz * 0xc2b2ae3d27d4eb4full;
		h ^= (uint64_t)(uint32_t)p_key.rim * 0x165667b19e3779f9ull;
		h ^= (uint64_t)(uint32_t)p_key.floor * 0x27d4eb2f165667c5ull;
		return (size_t)(h ^ (h >> 33));
	}
};

struct SettledBedTemplate {
	std::vector<float> px, py, pz, rad, target_rad, full_rad, ao;
	std::vector<float> base_x, base_y, base_z, base_rad;
	bool on_carton_floor = false;
	float activity_floor_y = 0.0f;
	std::vector<float> inv_mass, mu_scale, exposed;
	std::vector<int32_t> static_cell_index;
	std::vector<float> static_wall_ao;
	std::vector<float> dynamic_cover_field;
	std::vector<int32_t> visible_indices;
};

std::mutex g_template_mutex;
std::unordered_map<BedTemplateKey, SettledBedTemplate, BedTemplateHash> g_bed_templates;

BedTemplateKey make_template_key(const BeadFillerShape &p_shape) {
	return {
		(int32_t)std::lround(p_shape.inner_half_x * 10000.0),
		(int32_t)std::lround(p_shape.inner_half_z * 10000.0),
		(int32_t)std::lround(p_shape.rim_y * 10000.0),
		(int32_t)std::lround(std::max(p_shape.floor_y, -100.0) * 10000.0),
	};
}

} // namespace

BeadFillerCore::BeadFillerCore(const BeadFillerShape &p_shape, uint32_t p_seed) {
	shape = p_shape;
	random_state = p_seed;
	inner_half_x = (float)shape.inner_half_x;
	inner_half_z = (float)shape.inner_half_z;
	inv_inner_w = 1.0f / (inner_half_x * 2.0f);
	inv_inner_d = 1.0f / (inner_half_z * 2.0f);
	backing_floor_y = (float)(shape.rim_y - BACKING_BELOW_RIM);
	sim_floor_y = (float)(shape.rim_y - BACKING_BELOW_RIM + SUPPORT_ABOVE_BACKING);
	carry_ceiling_y = (float)(shape.rim_y + CEILING_ABOVE_RIM);

	const double inner_width = shape.inner_half_x * 2.0;
	const double inner_depth = shape.inner_half_z * 2.0;
	const int columns = std::max(2, (int)std::lround(inner_width / COLUMN_SPACING));
	const int static_rows = std::max(2, (int)std::lround(inner_depth / STATIC_ROW_SPACING));
	const int dynamic_rows = std::max(2, (int)std::lround(inner_depth / DYNAMIC_ROW_SPACING));
	dynamic_count = (int)std::lround(DYNAMIC_LAYERS * columns * dynamic_rows);
	static_count = columns * static_rows;
	total_count = dynamic_count + static_count;
	simulated_count = dynamic_count;
	activity_floor_y = sim_floor_y;

	grid_min_x = -inner_half_x - 0.004f;
	grid_min_y = backing_floor_y - 0.012f;
	grid_min_z = -inner_half_z - 0.004f;
	grid_nx = (int)std::ceil((inner_width + 0.008) / (double)CELL_SIZE);
	grid_ny = (int)std::ceil(0.135 / (double)CELL_SIZE);
	grid_nz = (int)std::ceil((inner_depth + 0.008) / (double)CELL_SIZE);
	pad_nx = grid_nx + 2;
	pad_ny = grid_ny + 2;
	pad_nz = grid_nz + 2;
	pad_total = pad_nx * pad_ny * pad_nz;
	for (int o = 0; o < 13; o++) {
		neighbor_strides[o] = NEIGHBOR_OFFSETS[o][0] + pad_nx * (NEIGHBOR_OFFSETS[o][1] + pad_ny * NEIGHBOR_OFFSETS[o][2]);
	}

	height_field_nx = std::max(1, (int)std::lround(inner_width / HEIGHT_FIELD_SPACING_X));
	height_field_nz = std::max(1, (int)std::lround(inner_depth / HEIGHT_FIELD_SPACING_Z));

	for (std::vector<float> *buffer : { &px, &py, &pz, &rad, &ao, &color_r, &color_g, &color_b, &vx, &vy, &vz,
				 &prev_x, &prev_y, &prev_z, &inv_mass, &mu_scale, &exposed, &rest }) {
		buffer->assign(total_count, 0.0f);
	}
	for (std::vector<float> *buffer : { &target_rad, &full_rad, &still_x, &still_y, &still_z }) {
		buffer->assign(total_count, 0.0f);
	}
	upper_count.assign(total_count, 0);
	grounded.assign(total_count, 0);

	bead_cell.assign(total_count, 0);
	cell_count.assign(pad_total, 0);
	cell_start.assign(pad_total, 0);
	cell_end.assign(pad_total, 0);
	cell_has_awake.assign(pad_total, 0);
	occupied_cells.reserve(pad_total / 2);
	sorted_pos.resize(total_count);
	sorted_aux.resize(total_count);

	dynamic_cover_field.assign(height_field_nx * height_field_nz, 0.0f);
	min_cover_field.assign(height_field_nx * height_field_nz, 0.0f);
	dynamic_cell_index.assign(total_count, 0);
	static_cell_index.assign(static_count, 0);
	static_wall_ao.assign(static_count, 0.0f);
	in_visible_list.assign(total_count, 0);
	visible_indices.reserve(total_count);

	initialize_bed();
}

double BeadFillerCore::random() {
	random_state += 0x6d2b79f5u;
	uint32_t t = (random_state ^ (random_state >> 15)) * (1u | random_state);
	t = (t + (t ^ (t >> 7)) * (61u | t)) ^ t;
	return (double)(t ^ (t >> 14)) / 4294967296.0;
}

void BeadFillerCore::pick_pastel_color(int p_index) {
	double pick = random() * PALETTE_TOTAL_WEIGHT;
	uint32_t hex = PASTEL_PALETTE[0].hex;
	for (int i = 0; i < PALETTE_SIZE; i++) {
		pick -= PASTEL_PALETTE[i].weight;
		if (pick <= 0.0) {
			hex = PASTEL_PALETTE[i].hex;
			break;
		}
	}
	const double r = srgb_to_linear((double)((hex >> 16) & 255) / 255.0);
	const double g = srgb_to_linear((double)((hex >> 8) & 255) / 255.0);
	const double b = srgb_to_linear((double)(hex & 255) / 255.0);
	const double max_v = std::max(r, std::max(g, b));
	const double min_v = std::min(r, std::min(g, b));
	double hue = 0.0;
	double saturation = 0.0;
	double lightness = (min_v + max_v) * 0.5;
	if (min_v != max_v) {
		const double delta = max_v - min_v;
		saturation = lightness <= 0.5 ? delta / (max_v + min_v) : delta / (2.0 - max_v - min_v);
		if (max_v == r) {
			hue = (g - b) / delta + (g < b ? 6.0 : 0.0);
		} else if (max_v == g) {
			hue = (b - r) / delta + 2.0;
		} else {
			hue = (r - g) / delta + 4.0;
		}
		hue /= 6.0;
	}
	hue = std::fmod(hue + (random() - 0.5) * 0.022 + 1.0, 1.0);
	saturation = clampd_fast(saturation + (random() - 0.5) * 0.07, 0.04, 0.88);
	lightness = clampd_fast(lightness + (random() - 0.5) * 0.05, 0.66, 0.97);

	hue = std::fmod(std::fmod(hue, 1.0) + 1.0, 1.0);
	saturation = clampd_fast(saturation, 0.0, 1.0);
	lightness = clampd_fast(lightness, 0.0, 1.0);
	if (saturation == 0.0) {
		color_r[p_index] = color_g[p_index] = color_b[p_index] = (float)lightness;
	} else {
		const double p = lightness <= 0.5 ? lightness * (1.0 + saturation) : lightness + saturation - (lightness * saturation);
		const double q = 2.0 * lightness - p;
		color_r[p_index] = (float)hue_to_rgb(q, p, hue + 1.0 / 3.0);
		color_g[p_index] = (float)hue_to_rgb(q, p, hue);
		color_b[p_index] = (float)hue_to_rgb(q, p, hue - 1.0 / 3.0);
	}
}

int BeadFillerCore::height_field_index(float p_x, float p_z) const {
	const float u = (p_x + inner_half_x) * inv_inner_w;
	const float v = (p_z + inner_half_z) * inv_inner_d;
	int gx = (int)std::floor(u * (float)height_field_nx);
	int gz = (int)std::floor(v * (float)height_field_nz);
	if (gx < 0) {
		gx = 0;
	} else if (gx >= height_field_nx) {
		gx = height_field_nx - 1;
	}
	if (gz < 0) {
		gz = 0;
	} else if (gz >= height_field_nz) {
		gz = height_field_nz - 1;
	}
	return gx + gz * height_field_nx;
}

float BeadFillerCore::backing_bed_height_f(float p_x, float p_z) const {
	const float mound = std::cos((p_x / inner_half_x) * PI_F * 0.45f) * std::cos((p_z / inner_half_z) * PI_F * 0.45f) * 0.0032f;
	const float ripple = std::sin(p_x * 28.0f + p_z * 19.0f) * 0.0009f + std::cos(p_x * 21.0f - p_z * 31.0f) * 0.0008f;
	return backing_floor_y + mound + ripple;
}

double BeadFillerCore::backing_bed_height(double p_x, double p_z) const {
	return (double)backing_bed_height_f((float)p_x, (float)p_z);
}

float BeadFillerCore::dynamic_support_y_f(float p_x, float p_z) const {
	if (on_carton_floor) {
		return backing_floor_y;
	}
	return backing_bed_height_f(p_x, p_z) + (sim_floor_y - backing_floor_y);
}

void BeadFillerCore::initialize_bed() {
	const BedTemplateKey key = make_template_key(shape);
	// Эталонный сид прототипа (20261125) при первом запуске порождает шаблон, остальные коробки копируют его мгновенно.
	{
		std::lock_guard<std::mutex> lock(g_template_mutex);
		auto found = g_bed_templates.find(key);
		if (found != g_bed_templates.end() && (int)found->second.px.size() == total_count &&
				found->second.dynamic_cover_field.size() == dynamic_cover_field.size() &&
				found->second.on_carton_floor == (pile_offset_on_floor() >= 0.0)) {
			const SettledBedTemplate &tpl = found->second;
			px = tpl.px;
			py = tpl.py;
			pz = tpl.pz;
			prev_x = px;
			prev_y = py;
			prev_z = pz;
			rad = tpl.rad;
			target_rad = tpl.target_rad;
			full_rad = tpl.full_rad;
			base_x = tpl.base_x;
			base_y = tpl.base_y;
			base_z = tpl.base_z;
			base_rad = tpl.base_rad;
			on_carton_floor = tpl.on_carton_floor;
			activity_floor_y = tpl.activity_floor_y;
			simulated_count = on_carton_floor ? total_count : dynamic_count;
			pile_offset = (float)std::max(0.0, pile_offset_on_floor());
			ao = tpl.ao;
			inv_mass = tpl.inv_mass;
			mu_scale = tpl.mu_scale;
			exposed = tpl.exposed;
			static_cell_index = tpl.static_cell_index;
			static_wall_ao = tpl.static_wall_ao;
			dynamic_cover_field = tpl.dynamic_cover_field;
			visible_indices = tpl.visible_indices;
			std::fill(in_visible_list.begin(), in_visible_list.end(), 0);
			for (int32_t idx : visible_indices) {
				in_visible_list[idx] = 1;
			}
			std::fill(rest.begin(), rest.begin() + simulated_count, 1.0f);
			for (int i = 0; i < total_count; i++) {
				pick_pastel_color(i);
			}
			awake = false;
			calm_seconds = 0.0;
			still_seconds = 0.0;
			smoothed_shear_agitation = 0.0;
			pile_dirty = true;
			pile_color_dirty = true;
			return;
		}
	}

	const double inner_width = shape.inner_half_x * 2.0;
	const double inner_depth = shape.inner_half_z * 2.0;
	const int columns = std::max(2, (int)std::lround(inner_width / COLUMN_SPACING));
	const int static_rows = static_count / columns;
	const double static_dx = inner_width / columns;
	const double static_dz = inner_depth / static_rows;

	for (int s = 0; s < static_count; s++) {
		const int index = dynamic_count + s;
		const int row = s / columns;
		const int column = s % columns;

		const double r = RADIUS_MIN + (RADIUS_MAX - RADIUS_MIN) * (0.28 + 0.72 * random());
		rad[index] = (float)r;
		pick_pastel_color(index);
		inv_mass[index] = 1.0f;
		mu_scale[index] = 1.0f;

		const double hex_x = (row % 2) * static_dx * 0.44;
		const double jitter_x = (random() - 0.5) * static_dx * 0.34;
		const double jitter_z = (random() - 0.5) * static_dz * 0.34;
		const double x = clampd_fast(-shape.inner_half_x + (column + 0.5) * static_dx + hex_x - static_dx * 0.22 + jitter_x,
				-shape.inner_half_x + r, shape.inner_half_x - r);
		const double z = clampd_fast(-shape.inner_half_z + (row + 0.5) * static_dz + jitter_z,
				-shape.inner_half_z + r, shape.inner_half_z - r);
		const double y = backing_bed_height(x, z) + r + random() * 0.0025;

		px[index] = prev_x[index] = (float)x;
		py[index] = prev_y[index] = (float)y;
		pz[index] = prev_z[index] = (float)z;
		vx[index] = vy[index] = vz[index] = 0.0f;
	}

	const float down[3] = { 0.0f, -9.81f, 0.0f };
	const float zero[3] = { 0.0f, 0.0f, 0.0f };
	for (int step = 0; step < 34; step++) {
		substep_range(dynamic_count, total_count, 1.0f / 90.0f, down, zero, zero, 0.0f, true, true);
	}

	for (int s = 0; s < static_count; s++) {
		const int index = dynamic_count + s;
		static_cell_index[s] = height_field_index(px[index], pz[index]);
		const float wall_x = inner_half_x - std::fabs(px[index]) - rad[index];
		const float wall_z = inner_half_z - std::fabs(pz[index]) - rad[index];
		const float min_wall = std::min(wall_x, wall_z);
		static_wall_ao[s] = 0.89f + 0.11f * clampf_fast(min_wall / 0.032f, 0.0f, 1.0f);
		ao[index] = 0.82f * static_wall_ao[s];
		vx[index] = vy[index] = vz[index] = 0.0f;
	}
	base_x.assign(px.begin() + dynamic_count, px.end());
	base_y.assign(py.begin() + dynamic_count, py.end());
	base_z.assign(pz.begin() + dynamic_count, pz.end());
	base_rad.assign(rad.begin() + dynamic_count, rad.end());

	const int dynamic_rows = std::max(2, (int)std::lround(inner_depth / DYNAMIC_ROW_SPACING));
	const int per_layer = columns * dynamic_rows;
	const double dx = inner_width / columns;
	const double dz = inner_depth / dynamic_rows;

	for (int i = 0; i < dynamic_count; i++) {
		const int layer = i / per_layer;
		const int in_layer = i % per_layer;
		const int row = in_layer / columns;
		const int column = in_layer % columns;

		const double r = RADIUS_MIN + (RADIUS_MAX - RADIUS_MIN) * (0.15 + 0.85 * random());
		rad[i] = (float)r;
		target_rad[i] = (float)r;
		pick_pastel_color(i);

		mu_scale[i] = (float)(0.56 + random() * 0.88);
		inv_mass[i] = (float)(0.84 + random() * 0.32);

		const double hex_shift_x = ((row + layer) % 2) * dx * 0.45;
		const double hex_shift_z = (layer % 2) * dz * 0.42;
		const double jitter_x = (random() - 0.5) * dx * 0.42;
		const double jitter_z = (random() - 0.5) * dz * 0.42;
		const double x = clampd_fast(-shape.inner_half_x + (column + 0.5) * dx + hex_shift_x - dx * 0.22 + jitter_x,
				-shape.inner_half_x + r, shape.inner_half_x - r);
		const double z = clampd_fast(-shape.inner_half_z + (row + 0.5) * dz + hex_shift_z - dz * 0.21 + jitter_z,
				-shape.inner_half_z + r, shape.inner_half_z - r);
		const double y = (double)dynamic_support_y_f((float)x, (float)z) + r + layer * 0.015 + random() * 0.004;

		px[i] = prev_x[i] = (float)x;
		py[i] = prev_y[i] = (float)y;
		pz[i] = prev_z[i] = (float)z;
		vx[i] = vy[i] = vz[i] = 0.0f;
		ao[i] = 0.88f;
		exposed[i] = layer >= 3 ? 1.0f : 0.2f;
	}

	for (int step = 0; step < 68; step++) {
		substep_range(0, dynamic_count, 1.0f / 90.0f, down, zero, zero, 0.0f, true, false);
	}

	for (int i = 0; i < dynamic_count; i++) {
		vx[i] = vy[i] = vz[i] = 0.0f;
		rest[i] = 1.0f;
	}
	full_rad = rad;
	update_ambient_occlusion_and_visibility(1.0f, true);
	place_pile();
	settle();
	// Высыпанные на дно шарики лежат рыхло: встряска уплотняет их до вида после первого же клика.
	for (int shake = 0; shake < 2 && on_carton_floor; shake++) {
		trigger_impulse(0.76, 0.0, 0.0, 0.0, 0.0, 0.32);
		settle();
	}
	awake = false;
	calm_seconds = 0.0;
	still_seconds = 0.0;
	smoothed_shear_agitation = 0.0;
	pile_dirty = true;
	pile_color_dirty = true;

	// Сохраняем осевшее состояние в кеш для мгновенного создания следующих коробок этого типоразмера.
	{
		std::lock_guard<std::mutex> lock(g_template_mutex);
		if (g_bed_templates.find(key) == g_bed_templates.end()) {
			SettledBedTemplate tpl;
			tpl.px = px;
			tpl.py = py;
			tpl.pz = pz;
			tpl.rad = rad;
			tpl.target_rad = target_rad;
			tpl.full_rad = full_rad;
			tpl.base_x = base_x;
			tpl.base_y = base_y;
			tpl.base_z = base_z;
			tpl.base_rad = base_rad;
			tpl.on_carton_floor = on_carton_floor;
			tpl.activity_floor_y = activity_floor_y;
			tpl.ao = ao;
			tpl.inv_mass = inv_mass;
			tpl.mu_scale = mu_scale;
			tpl.exposed = exposed;
			tpl.static_cell_index = static_cell_index;
			tpl.static_wall_ao = static_wall_ao;
			tpl.dynamic_cover_field = dynamic_cover_field;
			tpl.visible_indices = visible_indices;
			g_bed_templates.emplace(key, std::move(tpl));
		}
	}
}

void BeadFillerCore::set_fill_depth(double p_depth) {
	const double depth = std::max(0.0, p_depth);
	if (depth == fill_depth) {
		return;
	}
	fill_depth = depth;
	place_pile();
}

void BeadFillerCore::place_pile() {
	const double on_floor = pile_offset_on_floor();
	pile_offset = (float)std::max(-fill_depth, on_floor);
	const bool reaches_floor = -fill_depth <= on_floor;
	if (reaches_floor || on_carton_floor) {
		fill_changed = true;
		wake_all();
	}
}

double BeadFillerCore::get_surface_height() const {
	return (double)(pile_offset - rise_left + activity_floor_y + SETTLED_LAYERS_HEIGHT);
}

int BeadFillerCore::beads_for_fill() const {
	const double height = shape.rim_y - fill_depth - shape.floor_y;
	if (height <= 0.0) {
		return 0;
	}
	const double share = FLOOR_SHARE_EMPTY + FLOOR_SHARE_GAIN * clampd_fast(height / BACKING_BELOW_RIM, 0.0, 1.0);
	return (int)std::lround(share * total_count);
}

void BeadFillerCore::apply_fill() {
	if (!fill_changed) {
		return;
	}
	fill_changed = false;
	const bool reaches_floor = -fill_depth <= pile_offset_on_floor();
	if (!reaches_floor) {
		if (on_carton_floor) {
			raise_base_from_floor();
		}
		return;
	}
	if (!on_carton_floor) {
		put_base_on_floor();
	}
	int kept = 0;
	for (int i = 0; i < total_count; i++) {
		kept += target_rad[i] > 0.0f;
	}
	const int wanted = beads_for_fill();
	if (kept > wanted) {
		remove_buried_beads(kept - wanted);
	} else if (kept < wanted) {
		add_beads(wanted - kept);
	}
}

// Пока куча выезжает на опору, ниже дна шарики не рисуются.
float BeadFillerCore::get_drawn_height(int p_index) const {
	return rise_left > 0.0f ? std::max(py[p_index] - rise_left, backing_floor_y + rad[p_index]) : py[p_index];
}

// Основание встало на дно коробки и оживает: шарик начинает с того размера, который не задевает соседей.
void BeadFillerCore::put_base_on_floor() {
	if (rise_left > 0.0f) {
		for (int i = 0; i < total_count; i++) {
			py[i] = prev_y[i] = get_drawn_height(i);
		}
		plate.pose[0] -= rise_left;
		rise_left = 0.0f;
	}
	std::vector<int32_t> near_floor;
	near_floor_beads(near_floor);
	on_carton_floor = true;
	simulated_count = total_count;
	for (int i = dynamic_count; i < total_count; i++) {
		const float room = free_radius(near_floor, px[i], py[i], pz[i], i, full_rad[i] * NEWBORN_RADIUS);
		target_rad[i] = full_rad[i];
		rad[i] = clampf_fast(room, full_rad[i] * NEWBORN_RADIUS, full_rad[i]);
		rest[i] = 0.0f;
		exposed[i] = 0.0f;
	}
	has_growing_beads = true;
	update_pile_surface();
	if (plate.present) {
		keep_plate_above_floor();
		lift_buried_plate();
	}
}

// Уровень снова выше основания: на его место встают самые нижние шарики, остальные ложатся на прежнюю опору.
void BeadFillerCore::raise_base_from_floor() {
	std::vector<int32_t> order(total_count);
	for (int i = 0; i < total_count; i++) {
		order[i] = i;
	}
	std::nth_element(order.begin(), order.begin() + static_count, order.end(), [this](int32_t p_a, int32_t p_b) {
		const float a = rad[p_a] > 0.0f ? py[p_a] : -1e6f;
		const float b = rad[p_b] > 0.0f ? py[p_b] : -1e6f;
		return a < b;
	});
	std::vector<uint8_t> is_lowest(total_count, 0);
	for (int k = 0; k < static_count; k++) {
		is_lowest[order[k]] = 1;
	}
	std::vector<int32_t> moved_to(order.size());
	for (int i = 0; i < total_count; i++) {
		moved_to[i] = i;
	}
	int free_slot = dynamic_count;
	for (int i = 0; i < dynamic_count; i++) {
		if (!is_lowest[i]) {
			continue;
		}
		while (is_lowest[free_slot]) {
			free_slot++;
		}
		moved_to[i] = free_slot;
		moved_to[free_slot] = i;
		swap_beads(i, free_slot++);
	}
	for (int32_t &index : visible_indices) {
		index = moved_to[index];
	}
	beads_renumbered = true;
	on_carton_floor = false;
	simulated_count = dynamic_count;
	activity_floor_y = sim_floor_y;
	for (int s = 0; s < static_count; s++) {
		const int i = dynamic_count + s;
		px[i] = prev_x[i] = base_x[s];
		py[i] = prev_y[i] = base_y[s];
		pz[i] = prev_z[i] = base_z[s];
		rad[i] = full_rad[i] = target_rad[i] = base_rad[s];
		vx[i] = vy[i] = vz[i] = 0.0f;
	}
	for (int i = 0; i < dynamic_count; i++) {
		if (rad[i] > 0.0f) {
			rise_left = std::max(rise_left, dynamic_support_y_f(px[i], pz[i]) + rad[i] - py[i]);
		}
	}
	for (int i = 0; i < dynamic_count; i++) {
		py[i] += rise_left;
		prev_y[i] = py[i];
	}
	plate.pose[0] += rise_left;
	std::vector<int32_t> near_floor;
	near_floor_beads(near_floor);
	for (int i = 0; i < dynamic_count; i++) {
		if (rad[i] <= 0.0f) {
			place_on_floor(i, near_floor);
		}
		target_rad[i] = full_rad[i];
		has_growing_beads |= rad[i] < target_rad[i];
	}
	lift_buried_plate();
}

void BeadFillerCore::swap_beads(int p_a, int p_b) {
	for (std::vector<float> *buffer : { &px, &py, &pz, &rad, &ao, &color_r, &color_g, &color_b, &vx, &vy, &vz,
				 &prev_x, &prev_y, &prev_z, &inv_mass, &mu_scale, &exposed, &rest, &target_rad, &full_rad }) {
		std::swap((*buffer)[p_a], (*buffer)[p_b]);
	}
	std::swap(upper_count[p_a], upper_count[p_b]);
	std::swap(grounded[p_a], grounded[p_b]);
	std::swap(in_visible_list[p_a], in_visible_list[p_b]);
}

// Уходят самые засыпанные шарики: поверхность оседает, а не редеет.
void BeadFillerCore::remove_buried_beads(int p_count) {
	std::vector<std::pair<float, int32_t>> order;
	order.reserve(total_count);
	for (int i = 0; i < total_count; i++) {
		if (target_rad[i] <= 0.0f) {
			continue;
		}
		const float top_y = py[i] + rad[i];
		const float cover = dynamic_cover_field[height_field_index(px[i], pz[i])] - top_y;
		order.push_back({ cover + (float)random() * RADIUS_MAX, i });
	}
	const int count = std::min(p_count, (int)order.size());
	std::nth_element(order.begin(), order.begin() + count, order.end(), [](const auto &p_a, const auto &p_b) { return p_a.first > p_b.first; });
	for (int k = 0; k < count; k++) {
		target_rad[order[k].second] = 0.0f;
	}
	has_growing_beads = true;
}

void BeadFillerCore::add_beads(int p_count) {
	int left = p_count;
	// Уходящие шарики возвращаются первыми: они ещё лежат на своих местах.
	for (int i = 0; i < total_count && left > 0; i++) {
		if (target_rad[i] <= 0.0f && rad[i] > 0.0f) {
			target_rad[i] = full_rad[i];
			left--;
		}
	}
	std::vector<int32_t> near_floor;
	near_floor_beads(near_floor);
	for (int i = 0; i < total_count && left > 0; i++) {
		if (target_rad[i] <= 0.0f) {
			place_on_floor(i, near_floor);
			left--;
		}
	}
	has_growing_beads = true;
	lift_buried_plate();
}

void BeadFillerCore::near_floor_beads(std::vector<int32_t> &r_near) const {
	r_near.clear();
	for (int i = 0; i < simulated_count; i++) {
		if (rad[i] > 0.0f && py[i] < backing_floor_y + 4.0f * RADIUS_MAX) {
			r_near.push_back(i);
		}
	}
}

float BeadFillerCore::free_radius(const std::vector<int32_t> &p_near, float p_x, float p_y, float p_z, int p_ignore, float p_enough) const {
	float room = RADIUS_MAX;
	for (int32_t j : p_near) {
		if (room <= p_enough) {
			return room;
		}
		if (j == p_ignore) {
			continue;
		}
		const float dx = px[j] - p_x;
		const float dy = py[j] - p_y;
		const float dz = pz[j] - p_z;
		const float reach = room + rad[j];
		const float distance_squared = dx * dx + dy * dy + dz * dz;
		if (reach > 0.0f && distance_squared < reach * reach) {
			room = std::sqrt(distance_squared) - rad[j];
		}
	}
	return room;
}

// Новый шарик появляется маленьким в самом свободном месте у дна и дорастает.
void BeadFillerCore::place_on_floor(int p_index, std::vector<int32_t> &r_near) {
	const int CANDIDATES = 12;
	const float newborn = full_rad[p_index] * NEWBORN_RADIUS;
	float best_room = -1e6f;
	for (int k = 0; k < CANDIDATES; k++) {
		const float x = ((float)random() * 2.0f - 1.0f) * (inner_half_x - full_rad[p_index]);
		const float z = ((float)random() * 2.0f - 1.0f) * (inner_half_z - full_rad[p_index]);
		const float y = dynamic_support_y_f(x, z) + newborn;
		const float room = free_radius(r_near, x, y, z, p_index, best_room);
		if (room > best_room) {
			best_room = room;
			px[p_index] = prev_x[p_index] = x;
			py[p_index] = prev_y[p_index] = y;
			pz[p_index] = prev_z[p_index] = z;
		}
	}
	rad[p_index] = newborn;
	target_rad[p_index] = full_rad[p_index];
	vx[p_index] = vy[p_index] = vz[p_index] = 0.0f;
	ao[p_index] = 0.72f;
	exposed[p_index] = 0.0f;
	rest[p_index] = 0.0f;
	pick_pastel_color(p_index);
	pile_color_dirty = true;
	r_near.push_back(p_index);
}

void BeadFillerCore::update_pile_surface() {
	float sum = 0.0f;
	int covered = 0;
	for (float top_y : dynamic_cover_field) {
		if (top_y > backing_floor_y) {
			sum += top_y;
			covered++;
		}
	}
	const float surface_y = covered > 0 ? sum / (float)covered : backing_floor_y;
	activity_floor_y = surface_y - SETTLED_LAYERS_HEIGHT;
}

void BeadFillerCore::step_radii(float p_step) {
	bool still_changing = false;
	for (int i = 0; i < simulated_count; i++) {
		if (rad[i] < target_rad[i]) {
			const float next_r = rad[i] + p_step;
			if (next_r < target_rad[i]) {
				rad[i] = next_r;
				still_changing = true;
			} else {
				rad[i] = target_rad[i];
			}
		} else if (rad[i] > target_rad[i]) {
			rad[i] = std::max(target_rad[i], rad[i] - p_step);
			still_changing |= rad[i] > target_rad[i];
		}
	}
	has_growing_beads = still_changing;
}

float BeadFillerPlate::corner_travel(const float p_from[3], const float p_to[3]) const {
	return std::fabs(p_to[0] - p_from[0]) + std::fabs(p_to[1] - p_from[1]) * half_u + std::fabs(p_to[2] - p_from[2]) * half_v;
}

void BeadFillerCore::set_plate(const BeadFillerFootprint &p_footprint) {
	plate = BeadFillerPlate();
	plate.present = true;
	plate.center_x = (float)p_footprint.center_x;
	plate.center_z = (float)p_footprint.center_z;
	plate.half_u = std::max((float)p_footprint.half_u, RADIUS_MIN);
	plate.half_v = std::max((float)p_footprint.half_v, RADIUS_MIN);
	plate.cos_yaw = (float)std::cos(p_footprint.yaw);
	plate.sin_yaw = (float)std::sin(p_footprint.yaw);
	plate.inv_mass[0] = 1.0f / PLATE_MASS;
	plate.inv_mass[1] = 3.0f / (PLATE_MASS * plate.half_u * plate.half_u);
	plate.inv_mass[2] = 3.0f / (PLATE_MASS * plate.half_v * plate.half_v);
	seat_plate();
}

BeadFillerPlateContact BeadFillerCore::plate_contact(float p_x, float p_z) const {
	const float dx = p_x - plate.center_x;
	const float dz = p_z - plate.center_z;
	const float u = dx * plate.cos_yaw - dz * plate.sin_yaw;
	const float v = dx * plate.sin_yaw + dz * plate.cos_yaw;
	BeadFillerPlateContact contact;
	contact.u = clampf_fast(u, -plate.half_u, plate.half_u);
	contact.v = clampf_fast(v, -plate.half_v, plate.half_v);
	contact.out_u = u - contact.u;
	contact.out_v = v - contact.v;
	contact.out_squared = contact.out_u * contact.out_u + contact.out_v * contact.out_v;
	return contact;
}

// Сдвигает пластину и возвращает остаток сдвига для шарика. Опора толкает пластину вдоль нормали с высотой p_normal_y.
float BeadFillerCore::push_plate(float p_depth, float p_u, float p_v, float p_normal_y, float p_bead_weight) {
	const float arm[3] = { p_normal_y, p_u * p_normal_y, p_v * p_normal_y };
	float plate_weight = 0.0f;
	for (int axis = 0; axis < 3; axis++) {
		plate_weight += plate.inv_mass[axis] * arm[axis] * arm[axis];
	}
	if (plate_weight <= 1e-9f) {
		return p_depth;
	}
	const float full_shift = p_depth * plate_weight / (plate_weight + p_bead_weight);
	const float shift = p_bead_weight > 0.0f ? std::min(full_shift, PLATE_MAX_SHIFT) : full_shift;
	const float push = shift / plate_weight;
	for (int axis = 0; axis < 3; axis++) {
		plate.pose[axis] += push * plate.inv_mass[axis] * arm[axis];
	}
	plate.pose[1] = clampf_fast(plate.pose[1], -PLATE_MAX_SLOPE, PLATE_MAX_SLOPE);
	plate.pose[2] = clampf_fast(plate.pose[2], -PLATE_MAX_SLOPE, PLATE_MAX_SLOPE);
	return p_depth - shift;
}

// Стенки и дно сильнее вещи: отодвинутый ею шарик остаётся в коробке.
void BeadFillerCore::keep_in_cavity(HotPosRad &r_bead) const {
	const float max_x = inner_half_x - r_bead.rad;
	const float max_z = inner_half_z - r_bead.rad;
	r_bead.px = clampf_fast(r_bead.px, -max_x, max_x);
	r_bead.pz = clampf_fast(r_bead.pz, -max_z, max_z);
	r_bead.py = std::max(r_bead.py, dynamic_support_y_f(r_bead.px, r_bead.pz) + r_bead.rad);
}

void BeadFillerCore::predict_plate(float p_dt, float p_acceleration) {
	const float damping = std::exp(-PLATE_DAMPING * p_dt);
	plate.velocity[0] += p_acceleration * p_dt;
	for (int axis = 0; axis < 3; axis++) {
		plate.velocity[axis] *= damping;
		plate.pose[axis] += plate.velocity[axis] * p_dt;
	}
}

// p_hold_plate оставляет пластину на месте: отступают только шарики.
// Шарик под пластиной упирается в неё снизу. Выше её плоскости край вещи для него отвесная стенка, поэтому на вещь он не закатится.
void BeadFillerCore::press_plate(HotPosRad *p_beads, HotAux *p_aux, int p_count, bool p_warmup, bool p_hold_plate) {
	for (int k = 0; k < p_count; k++) {
		HotPosRad &bead = p_beads[k];
		const BeadFillerPlateContact contact = plate_contact(bead.px, bead.pz);
		if (contact.out_squared >= bead.rad * bead.rad) {
			continue;
		}
		HotAux &aux = p_aux[k];
		const float above = bead.py - plate.height_at(plate.pose, contact.u, contact.v);
		float push_u = 0.0f;
		float push_v = 0.0f;
		if (contact.out_squared > 1e-10f) {
			const float rise = std::min(above, 0.0f);
			const float distance = std::sqrt(contact.out_squared + rise * rise);
			const float depth = bead.rad - distance;
			if (depth <= 0.0f) {
				continue;
			}
			const float inverse_distance = 1.0f / distance;
			const bool sleeping = !p_warmup && aux.rest >= 1.0f && depth < 0.0014f;
			const float push = p_hold_plate ? depth : push_plate(depth, contact.u, contact.v, -rise * inverse_distance, sleeping ? 0.0f : aux.inv_mass);
			if (sleeping) {
				continue;
			}
			aux.rest = 0.0f;
			bead.py += push * rise * inverse_distance;
			push_u = push * contact.out_u * inverse_distance;
			push_v = push * contact.out_v * inverse_distance;
		} else {
			const BeadFillerPlateContact before = plate_contact(aux.prev_x, aux.prev_z);
			if (aux.prev_y > plate.height_at(plate.prev_pose, before.u, before.v)) {
				const float edge_u = plate.half_u - std::fabs(contact.u);
				const float edge_v = plate.half_v - std::fabs(contact.v);
				// Только что заскочивший возвращается за край сразу, лежащий на вещи скатывается с неё.
				const bool just_came = before.out_squared > 0.0f;
				const float way = std::min(edge_u, edge_v) + bead.rad;
				const float step = just_came ? way : std::min(way, PLATE_SHED_STEP);
				if (edge_u < edge_v) {
					push_u = std::copysign(step, contact.u);
				} else {
					push_v = std::copysign(step, contact.v);
				}
				if (!just_came) {
					bead.py = std::max(bead.py, bead.py - above + bead.rad);
				}
				aux.rest = 0.0f;
			} else {
				const float depth = above + bead.rad * plate.vertical_stretch();
				if (depth <= 0.0f) {
					continue;
				}
				const bool sleeping = !p_warmup && aux.rest >= 1.0f && depth < 0.0014f;
				const float push = p_hold_plate ? depth : push_plate(depth, contact.u, contact.v, 1.0f, sleeping ? 0.0f : aux.inv_mass);
				if (!sleeping) {
					bead.py -= push;
					aux.rest = 0.0f;
					keep_in_cavity(bead);
				}
				continue;
			}
		}
		bead.px += push_u * plate.cos_yaw + push_v * plate.sin_yaw;
		bead.pz += -push_u * plate.sin_yaw + push_v * plate.cos_yaw;
		keep_in_cavity(bead);
	}
	if (!p_hold_plate) {
		keep_plate_above_floor();
	}
}

void BeadFillerCore::keep_plate_above_floor() {
	const float floor_y = on_carton_floor ? backing_floor_y : sim_floor_y;
	for (int corner = 0; corner < 4; corner++) {
		const float u = corner & 1 ? plate.half_u : -plate.half_u;
		const float v = corner & 2 ? plate.half_v : -plate.half_v;
		const float depth = floor_y - plate.height_at(plate.pose, u, v);
		if (depth > 0.0f) {
			push_plate(depth, u, v, 1.0f, 0.0f);
		}
	}
}

// Укладывает пластину на неподвижные шарики: она опускается, пока не ляжет на самые высокие из них.
void BeadFillerCore::seat_plate() {
	const int PASSES = 240;
	const float DESCENT = 0.0004f;
	struct Support {
		float u, v, top;
	};
	std::vector<Support> supports;
	float highest = on_carton_floor ? backing_floor_y : sim_floor_y;
	for (int i = 0; i < simulated_count; i++) {
		const BeadFillerPlateContact contact = plate_contact(px[i], pz[i]);
		if (rad[i] > 0.0f && contact.out_squared < rad[i] * rad[i]) {
			const float top = py[i] + std::sqrt(rad[i] * rad[i] - contact.out_squared);
			supports.push_back({ contact.u, contact.v, top });
			highest = std::max(highest, top);
		}
	}
	plate.pose[0] = highest;
	plate.pose[1] = plate.pose[2] = 0.0f;
	for (int pass = 0; pass < PASSES; pass++) {
		// К концу спуск затухает, чтобы пластина осталась на опоре, а не под ней.
		plate.pose[0] -= DESCENT * (1.0f - (float)pass / (float)PASSES);
		for (const Support &support : supports) {
			const float depth = support.top - plate.height_at(plate.pose, support.u, support.v);
			if (depth > 0.0f) {
				push_plate(depth, support.u, support.v, 1.0f, 0.0f);
			}
		}
		keep_plate_above_floor();
	}
	lift_plate_off_beads();
	std::memcpy(plate.prev_pose, plate.pose, sizeof(plate.pose));
	std::fill(plate.velocity, plate.velocity + 3, 0.0f);
}

// Куча растёт снизу. Вещь, над которой появились шарики, снова ложится поверх всех.
void BeadFillerCore::lift_buried_plate() {
	if (!plate.present) {
		return;
	}
	for (int i = 0; i < simulated_count; i++) {
		if (rad[i] <= 0.0f) {
			continue;
		}
		const BeadFillerPlateContact contact = plate_contact(px[i], pz[i]);
		if (contact.out_squared <= 1e-10f && py[i] > plate.height_at(plate.pose, contact.u, contact.v)) {
			seat_plate();
			return;
		}
	}
}

void BeadFillerCore::lift_plate_off_beads() {
	float sunk = 0.0f;
	for (int i = 0; i < simulated_count; i++) {
		const BeadFillerPlateContact contact = plate_contact(px[i], pz[i]);
		if (rad[i] <= 0.0f || contact.out_squared >= rad[i] * rad[i]) {
			continue;
		}
		const float plate_y = plate.height_at(plate.pose, contact.u, contact.v);
		if (py[i] < plate_y) {
			const float reach = std::sqrt(rad[i] * rad[i] - contact.out_squared);
			sunk = std::max(sunk, py[i] + reach * (contact.out_squared > 0.0f ? 1.0f : plate.vertical_stretch()) - plate_y);
		}
	}
	plate.pose[0] += sunk;
}

void BeadFillerCore::settle() {
	const BeadFillerMotion resting = {};
	for (int step = 0; step < SETTLE_STEPS && awake; step++) {
		step_pile(1.0 / 60.0, resting);
	}
	if (awake) {
		sleep_all();
	}
}

void BeadFillerCore::wake_all() {
	std::fill(rest.begin(), rest.begin() + simulated_count, 0.0f);
	awake = true;
	calm_seconds = 0.0;
	still_seconds = 0.0;
	relax_steps = 0;
}

void BeadFillerCore::fall_asleep() {
	relax_steps = RELAX_STEPS;
	separate_beads();
}

void BeadFillerCore::separate_beads() {
	const float zero[3] = { 0.0f, 0.0f, 0.0f };
	const float dt = 1.0f / 120.0f;
	for (std::vector<float> *velocity : { &vx, &vy, &vz }) {
		std::fill(velocity->begin(), velocity->begin() + simulated_count, 0.0f);
	}
	const SubstepResult result = substep_range(0, simulated_count, dt, zero, zero, zero, 0.0f, true, false);
	relax_steps--;
	pile_dirty = true;
	if (relax_steps <= 0 || result.max_awake_speed * dt < RELAXED_TRAVEL) {
		relax_steps = 0;
		sleep_all();
	}
}

void BeadFillerCore::sleep_all() {
	std::fill(vx.begin(), vx.begin() + simulated_count, 0.0f);
	std::fill(vy.begin(), vy.begin() + simulated_count, 0.0f);
	std::fill(vz.begin(), vz.begin() + simulated_count, 0.0f);
	std::fill(rest.begin(), rest.begin() + simulated_count, 1.0f);
	if (plate.present) {
		lift_plate_off_beads();
		std::fill(plate.velocity, plate.velocity + 3, 0.0f);
	}
	awake = false;
	relax_steps = 0;
	calm_seconds = 0.0;
	still_seconds = 0.0;
	smoothed_shear_agitation = 0.0;
	update_ambient_occlusion_and_visibility(0.0f, true);
	if (on_carton_floor) {
		update_pile_surface();
	}
	pile_dirty = true;
}

bool BeadFillerCore::is_pile_still() const {
	if (plate.present && plate.corner_travel(still_plate, plate.pose) > 0.001f) {
		return false;
	}
	const float *px_p = px.data();
	const float *py_p = py.data();
	const float *pz_p = pz.data();
	const float *sx_p = still_x.data();
	const float *sy_p = still_y.data();
	const float *sz_p = still_z.data();
	const float *rest_p = rest.data();
	for (int i = 0; i < simulated_count; i++) {
		if (rest_p[i] >= 1.0f || rad[i] <= 0.0f) {
			continue;
		}
		const float dx = px_p[i] - sx_p[i];
		const float dy = py_p[i] - sy_p[i];
		const float dz = pz_p[i] - sz_p[i];
		if (dx * dx + dy * dy + dz * dz > STILLNESS_TRAVEL_SQ) {
			return false;
		}
	}
	return true;
}

void BeadFillerCore::trigger_impulse(double p_vertical_strength, double p_carry_x, double p_carry_z, double p_focus_x, double p_focus_z, double p_radial_burst) {
	wake_all();

	const float v_str = (float)p_vertical_strength;
	const float cx = (float)p_carry_x;
	const float cz = (float)p_carry_z;
	const float fx = (float)p_focus_x;
	const float fz = (float)p_focus_z;
	const float rb = (float)p_radial_burst * (on_carton_floor ? BURST_ON_FLOOR : 1.0f);
	const bool has_radial = rb > 0.001f;

	for (int i = 0; i < simulated_count; i++) {
		const float exposure = exposed[i];
		const float height_fraction = clampf_fast((py[i] - activity_floor_y) * (1.0f / 0.06f), 0.0f, 1.0f);
		const float layer_gain = (0.14f + 0.86f * height_fraction * height_fraction) * (0.45f + 0.55f * exposure);

		const float dx = px[i] - fx;
		const float dz = pz[i] - fz;
		const float dist_sq = dx * dx + dz * dz;
		const float distance = std::sqrt(dist_sq);
		const float wave_focus = has_radial ? std::exp(-dist_sq * 16.0f) * 0.55f + 0.45f : 1.0f;

		const float random_up = 0.62f + (float)random() * 0.78f;
		const float jitter_x = ((float)random() - 0.5f) * 0.24f * v_str;
		const float jitter_z = ((float)random() - 0.5f) * 0.24f * v_str;

		vy[i] += v_str * layer_gain * wave_focus * random_up;

		const float horizontal_gain = (0.18f + 0.82f * exposure) * (0.72f + (float)random() * 0.56f);
		vx[i] += cx * horizontal_gain + jitter_x * layer_gain;
		vz[i] += cz * horizontal_gain + jitter_z * layer_gain;

		if (has_radial && distance > 0.008f) {
			const float out = (rb * layer_gain * (0.65f + 0.7f * (float)random())) / distance;
			vx[i] += dx * out;
			vz[i] += dz * out;
		}
	}
}

int BeadFillerCore::eject(const BeadFillerEjection &p_ejection, const BeadFillerFrame &p_frame) {
	const int count = p_ejection.count;
	if (count <= 0) {
		return 0;
	}

	wake_all();

	const double bias_length = std::sqrt(p_ejection.bias_x * p_ejection.bias_x + p_ejection.bias_z * p_ejection.bias_z);
	const bool has_bias = bias_length > 0.08;
	const double bias_nx = has_bias ? p_ejection.bias_x / bias_length : 0.0;
	const double bias_nz = has_bias ? p_ejection.bias_z / bias_length : 0.0;

	std::vector<int> chosen;
	chosen.reserve(count);
	std::vector<uint8_t> used(simulated_count, 0);

	for (int k = 0; k < count; k++) {
		int best_index = -1;
		double best_score = -1e9;

		const bool want_bias_side = has_bias && k < (int)std::ceil(count * 0.65);
		const double fan_spread = k % 2 == 0 ? 0.55 : -0.55;
		double target_angle;
		if (want_bias_side) {
			const double fan = fan_spread * (0.4 + 0.6 * random());
			target_angle = std::atan2(bias_nz, bias_nx) + fan + (random() - 0.5) * 0.65;
		} else {
			target_angle = random() * PI_D * 2.0;
		}
		const double direction_x = std::cos(target_angle);
		const double direction_z = std::sin(target_angle);

		for (int s = 0; s < 140; s++) {
			const int index = (int)std::floor(random() * simulated_count);
			if (used[index] || rad[index] < full_rad[index]) {
				continue;
			}
			if (plate.present && plate_contact(px[index], pz[index]).out_squared < rad[index] * rad[index]) {
				continue;
			}
			if (py[index] < activity_floor_y + 0.034f) {
				continue;
			}

			const double nx = (double)px[index] / shape.inner_half_x;
			const double nz = (double)pz[index] / shape.inner_half_z;
			const double edge_proximity = std::max(std::fabs(nx), std::fabs(nz));
			const double direction_alignment = nx * direction_x + nz * direction_z;

			double score = ((double)py[index] - (double)activity_floor_y) * 28.0 + exposed[index] * 2.2 + edge_proximity * 1.7 +
					direction_alignment * 1.45 + random() * 0.65;

			if (p_ejection.has_focus) {
				const double fx = (double)px[index] - p_ejection.focus_x;
				const double fz = (double)pz[index] - p_ejection.focus_z;
				score -= std::sqrt(fx * fx + fz * fz) * 2.4;
			}

			if (score > best_score) {
				best_score = score;
				best_index = index;
			}
		}

		if (best_index >= 0) {
			used[best_index] = 1;
			chosen.push_back(best_index);
		}
	}

	if (chosen.empty()) {
		return 0;
	}

	const double *basis = p_frame.basis;
	const double det = std::fabs(
			basis[0] * (basis[4] * basis[8] - basis[5] * basis[7]) -
			basis[1] * (basis[3] * basis[8] - basis[5] * basis[6]) +
			basis[2] * (basis[3] * basis[7] - basis[4] * basis[6]));
	const double world_scale = det > 1e-12 ? std::cbrt(det) : 1.0;
	const double velocity_scale = 1.0 / std::sqrt(world_scale);

	int spawned = 0;
	for (int k = 0; k < (int)chosen.size(); k++) {
		const int index = chosen[k];
		const double lx = px[index];
		const double ly = (double)get_drawn_height(index) + (double)pile_offset;
		const double lz = pz[index];
		const double r = full_rad[index];

		const double distance_pos_x = shape.inner_half_x - lx;
		const double distance_neg_x = shape.inner_half_x + lx;
		const double distance_pos_z = shape.inner_half_z - lz;
		const double distance_neg_z = shape.inner_half_z + lz;
		const double min_edge_distance = std::min(std::min(distance_pos_x, distance_neg_x), std::min(distance_pos_z, distance_neg_z));

		double out_x = 0.0;
		double out_z = 0.0;
		if (min_edge_distance == distance_pos_x) {
			out_x = 1.0;
		} else if (min_edge_distance == distance_neg_x) {
			out_x = -1.0;
		} else if (min_edge_distance == distance_pos_z) {
			out_z = 1.0;
		} else {
			out_z = -1.0;
		}

		const double radial_length = std::sqrt(lx * lx + lz * lz) + 1e-4;
		out_x = out_x * 0.68 + (lx / radial_length) * 0.32 + (random() - 0.5) * 0.42;
		out_z = out_z * 0.68 + (lz / radial_length) * 0.32 + (random() - 0.5) * 0.42;
		if (has_bias) {
			out_x += bias_nx * 0.36;
			out_z += bias_nz * 0.36;
		}
		double out_length = std::sqrt(out_x * out_x + out_z * out_z);
		if (out_length == 0.0) {
			out_length = 1.0;
		}
		out_x /= out_length;
		out_z /= out_length;

		const bool near_profile = k == 0 || (k > 1 && k % 2 == 0);
		const bool far_profile = k == 1 || (!near_profile && random() < 0.72);

		const double energy_scale = 0.82 + p_ejection.energy * 0.3;
		const double rim_distance_factor = clampd_fast(min_edge_distance / 0.12, 0.0, 1.0);
		double out_speed;
		double up_speed;
		if (far_profile) {
			out_speed = (0.76 + random() * 0.34 + rim_distance_factor * 0.22) * energy_scale;
			up_speed = (1.42 + random() * 0.34) * (0.9 + p_ejection.energy * 0.16);
		} else if (near_profile) {
			out_speed = (0.42 + random() * 0.24 + rim_distance_factor * 0.22) * energy_scale;
			up_speed = (1.3 + random() * 0.28) * (0.9 + p_ejection.energy * 0.14);
		} else {
			out_speed = (0.58 + random() * 0.3 + rim_distance_factor * 0.22) * energy_scale;
			up_speed = (1.36 + random() * 0.3) * (0.9 + p_ejection.energy * 0.15);
		}

		// Из неполной коробки шарик взлетает со своего места: разгоняется до края и у стенки поднимается вдоль неё.
		const double climb = shape.outer_height + r - ly - 0.004;
		const bool below_rim = (on_carton_floor || fill_depth > 0.0) && climb > 0.0;
		if (below_rim) {
			const double launch_speed = std::sqrt(up_speed * up_speed + 2.0 * WORLD_GRAVITY * climb);
			const double climb_seconds = std::max((launch_speed - up_speed) / WORLD_GRAVITY, 1e-4);
			const double wall_x = (shape.inner_half_x - r - lx * (out_x < 0.0 ? -1.0 : 1.0)) / std::max(std::fabs(out_x), 1e-4);
			const double wall_z = (shape.inner_half_z - r - lz * (out_z < 0.0 ? -1.0 : 1.0)) / std::max(std::fabs(out_z), 1e-4);
			out_speed = std::min(out_speed, std::max(0.55, std::min(wall_x, wall_z) / climb_seconds));
			up_speed = launch_speed * (1.0 + 0.5 * AIR_DRAG * climb_seconds);
		}

		const double local_position[3] = { lx, ly + 0.004, lz };
		double world_position[3];
		transform_vector(basis, local_position, world_position);
		const double local_velocity[3] = { out_x * out_speed, up_speed, out_z * out_speed };
		double world_velocity[3];
		transform_vector(basis, local_velocity, world_velocity);
		for (int axis = 0; axis < 3; axis++) {
			world_velocity[axis] *= velocity_scale;
		}
		world_velocity[0] += clampd_fast(p_frame.velocity[0] * 0.26, -0.45, 0.45);
		world_velocity[2] += clampd_fast(p_frame.velocity[2] * 0.26, -0.45, 0.45);

		BeadFillerWorldBead &bead = allocate_world_bead();
		bead.active = true;
		bead.x = world_position[0] + p_frame.origin[0];
		bead.y = world_position[1] + p_frame.origin[1];
		bead.z = world_position[2] + p_frame.origin[2];
		bead.vx = world_velocity[0];
		bead.vy = world_velocity[1];
		bead.vz = world_velocity[2];
		bead.radius = r * world_scale;
		bead.color[0] = color_r[index];
		bead.color[1] = color_g[index];
		bead.color[2] = color_b[index];
		bead.age = 0.0;
		bead.leaving_cavity = below_rim;
		bead.rest_time = 0.0;
		bead.max_life = far_profile ? 4.3 + random() * 0.9 : 3.5 + random() * 0.8;
		bead.fade_start_age = bead.max_life - 0.5;
		bead.scale = 1.0;
		bead.restitution = far_profile ? 0.62 + random() * 0.08 : 0.54 + random() * 0.09;
		bead.roll_deceleration = far_profile ? 0.36 + random() * 0.14 : 0.58 + random() * 0.18;
		bead.wobble_phase = random() * PI_D * 2.0;
		bead.wobble_frequency = 6.0 + random() * 5.0;
		bead.wobble_amplitude = 0.045 + random() * 0.045;
		bead.bounce_count = 0;
		bead.floor_y = bead.y - bead.radius;
		bead.floor_known = false;
		spawned++;

		if (on_carton_floor) {
			std::vector<int32_t> near_floor;
			near_floor_beads(near_floor);
			place_on_floor(index, near_floor);
			has_growing_beads = true;
			continue;
		}
		const double refill_x = (random() - 0.5) * (shape.inner_half_x * 1.65);
		const double refill_z = (random() - 0.5) * (shape.inner_half_z * 1.65);
		const float start_radius = (float)(r * 0.32);
		const float bed_y = dynamic_support_y_f((float)refill_x, (float)refill_z);
		rad[index] = start_radius;
		px[index] = prev_x[index] = (float)refill_x;
		py[index] = prev_y[index] = bed_y + start_radius;
		pz[index] = prev_z[index] = (float)refill_z;
		vx[index] = vy[index] = vz[index] = 0.0f;
		ao[index] = 0.72f;
		exposed[index] = 0.0f;
		pick_pastel_color(index);
		has_growing_beads = true;
	}

	pile_color_dirty = true;
	world_dirty = true;
	return spawned;
}

BeadFillerWorldBead &BeadFillerCore::allocate_world_bead() {
	for (int i = 0; i < MAX_WORLD_BEADS; i++) {
		const int index = (world_bead_cursor + i) % MAX_WORLD_BEADS;
		if (!world_beads[index].active) {
			world_bead_cursor = (index + 1) % MAX_WORLD_BEADS;
			return world_beads[index];
		}
	}
	int oldest = 0;
	for (int i = 1; i < MAX_WORLD_BEADS; i++) {
		if (world_beads[i].age > world_beads[oldest].age) {
			oldest = i;
		}
	}
	return world_beads[oldest];
}

bool BeadFillerCore::has_active_world_beads() const {
	for (int i = 0; i < MAX_WORLD_BEADS; i++) {
		if (world_beads[i].active) {
			return true;
		}
	}
	return false;
}

void BeadFillerCore::clear_world_beads() {
	for (int i = 0; i < MAX_WORLD_BEADS; i++) {
		world_beads[i].active = false;
		world_beads[i].scale = 0.0;
	}
	world_dirty = true;
}

void BeadFillerCore::step(double p_delta, const BeadFillerMotion &p_motion, const BeadFillerFrame &p_frame, BeadFillerSurroundings &p_surroundings) {
	step_pile(p_delta, p_motion);
	step_world_beads(p_delta, p_frame, p_surroundings);
}

void BeadFillerCore::step_pile(double p_delta, const BeadFillerMotion &p_motion) {
	const double dt = std::min(0.033, std::max(0.001, p_delta));

	const double *inertial = p_motion.inertial_acceleration;
	const double *angular = p_motion.angular_velocity;
	const double acceleration = std::sqrt(inertial[0] * inertial[0] + inertial[1] * inertial[1] + inertial[2] * inertial[2]);
	const double rotation = std::sqrt(angular[0] * angular[0] + angular[1] * angular[1] + angular[2] * angular[2]);
	const bool external_active = acceleration > 0.85 || rotation > 0.45 || p_motion.agitation > 0.08;
	beads_renumbered = false;

	if (external_active) {
		wake_all();
	}

	if (!awake) {
		smoothed_shear_agitation *= std::exp(-18.0 * dt);
		return;
	}

	if (relax_steps > 0) {
		separate_beads();
		return;
	}
	apply_fill();
	if (has_growing_beads) {
		step_radii((float)(RADIUS_SPEED * dt));
	}
	const bool pile_rises = rise_left > 0.0f;
	rise_left = std::max(0.0f, rise_left - PILE_RISE_SPEED * (float)dt);

	const float f_gravity[3] = { (float)p_motion.gravity[0], (float)p_motion.gravity[1], (float)p_motion.gravity[2] };
	const float f_inertial[3] = { (float)inertial[0], (float)inertial[1], (float)inertial[2] };
	const float f_angular[3] = { (float)angular[0], (float)angular[1], (float)angular[2] };
	const float f_agitation = (float)p_motion.agitation;

	const int substeps = 2;
	const float sub_dt = (float)(dt * 0.5);
	float frame_shear = 0.0f;
	int awake_count = simulated_count;
	float max_awake_speed = 0.0f;

	for (int s = 0; s < substeps; s++) {
		const SubstepResult result = substep_range(0, simulated_count, sub_dt, f_gravity, f_inertial, f_angular, f_agitation, false, false);
		frame_shear += result.shear;
		awake_count = result.awake_count;
		if (result.max_awake_speed > max_awake_speed) {
			max_awake_speed = result.max_awake_speed;
		}
	}
	frame_shear *= 0.5f;
	const double agitation_blend = 1.0 - std::exp(-14.0 * dt);
	smoothed_shear_agitation += ((double)frame_shear - smoothed_shear_agitation) * agitation_blend;
	// Во время движения сохраняем стабильные слоты MultiMesh (для чистого TAA), только дописывая вскрывшиеся шарики.
	update_ambient_occlusion_and_visibility((float)(1.0 - std::exp(-16.0 * dt)), false);
	if (on_carton_floor) {
		update_pile_surface();
	}
	pile_dirty = true;

	if (external_active || has_growing_beads || pile_rises) {
		calm_seconds = 0.0;
		still_seconds = 0.0;
		return;
	}
	if (awake_count == 0) {
		fall_asleep();
		return;
	}
	const int calm_tail_beads = std::max(16, simulated_count / 64);
	if (max_awake_speed < 0.028f || (awake_count <= calm_tail_beads && max_awake_speed < 0.055f)) {
		calm_seconds += dt;
		if (calm_seconds >= 0.2) {
			fall_asleep();
			return;
		}
	} else {
		calm_seconds = 0.0;
	}
	if (still_seconds == 0.0) {
		std::memcpy(still_x.data(), px.data(), simulated_count * sizeof(float));
		std::memcpy(still_y.data(), py.data(), simulated_count * sizeof(float));
		std::memcpy(still_z.data(), pz.data(), simulated_count * sizeof(float));
		std::memcpy(still_plate, plate.pose, sizeof(still_plate));
	}
	still_seconds += dt;
	if (still_seconds >= STILLNESS_WINDOW) {
		if (is_pile_still()) {
			fall_asleep();
		} else if (still_seconds > STILLNESS_WINDOW + dt * 1.5) {
			// Зажатый шарик качается через шаг: сравнение повторяется на соседнем шаге, в той же фазе.
			still_seconds = 0.0;
		}
	}
}

inline void BeadFillerCore::resolve_pair_hot(HotPosRad &r_pa, HotPosRad &r_pb, HotAux &r_aa, HotAux &r_ab, uint8_t &r_awake_a, uint8_t &r_awake_b, float p_kinetic_friction, bool p_static_friction, bool p_warmup, bool p_record_contacts) {
	const float dx = r_pb.px - r_pa.px;
	const float dy = r_pb.py - r_pa.py;
	const float dz = r_pb.pz - r_pa.pz;
	const float min_distance = r_pa.rad + r_pb.rad;
	const float distance_squared = dx * dx + dy * dy + dz * dz;
	if (distance_squared >= min_distance * min_distance || distance_squared < 1e-12f) {
		return;
	}

	const bool sleep_a = !p_warmup && r_aa.rest >= 1.0f;
	const bool sleep_b = !p_warmup && r_ab.rest >= 1.0f;
	if (sleep_a && sleep_b) {
		return;
	}

	const float distance = std::sqrt(distance_squared);
	const float penetration = min_distance - distance;
	const float inverse_distance = 1.0f / distance;
	const float nx = dx * inverse_distance;
	const float ny = dy * inverse_distance;
	const float nz = dz * inverse_distance;

	float wi = sleep_a ? 0.0f : r_aa.inv_mass;
	float wj = sleep_b ? 0.0f : r_ab.inv_mass;
	if (sleep_a && penetration > 0.0014f) {
		r_aa.rest = 0.0f;
		r_awake_a = 1;
		wi = r_aa.inv_mass;
	} else if (sleep_b && penetration > 0.0014f) {
		r_ab.rest = 0.0f;
		r_awake_b = 1;
		wj = r_ab.inv_mass;
	}

	if (wi > 0.0f && wj > 0.0f) {
		if (ny > 0.25f) {
			wi *= 0.42f;
		} else if (ny < -0.25f) {
			wj *= 0.42f;
		}
	}
	const float weight_sum = wi + wj;
	if (weight_sum <= 0.0f) {
		return;
	}
	const float inv_wsum = 1.0f / weight_sum;
	const float correction = penetration * 0.96f * inv_wsum;

	const float correction_x = nx * correction;
	const float correction_y = ny * correction;
	const float correction_z = nz * correction;

	r_pa.px -= correction_x * wi;
	r_pa.py -= correction_y * wi;
	r_pa.pz -= correction_z * wi;
	r_pb.px += correction_x * wj;
	r_pb.py += correction_y * wj;
	r_pb.pz += correction_z * wj;

	if (ny > 0.12f && (sleep_a || r_aa.grounded == 1)) {
		r_ab.grounded = 1;
	} else if (ny < -0.12f && (sleep_b || r_ab.grounded == 1)) {
		r_aa.grounded = 1;
	}

	const float relative_x = (r_pb.px - r_ab.prev_x) - (r_pa.px - r_aa.prev_x);
	const float relative_y = (r_pb.py - r_ab.prev_y) - (r_pa.py - r_aa.prev_y);
	const float relative_z = (r_pb.pz - r_ab.prev_z) - (r_pa.pz - r_aa.prev_z);
	const float normal_speed = relative_x * nx + relative_y * ny + relative_z * nz;
	const float tangent_x = relative_x - normal_speed * nx;
	const float tangent_y = relative_y - normal_speed * ny;
	const float tangent_z = relative_z - normal_speed * nz;
	const float tangent_sq = tangent_x * tangent_x + tangent_y * tangent_y + tangent_z * tangent_z;
	if (tangent_sq > 1e-14f) {
		const float pair_exposure = r_aa.exposed > r_ab.exposed ? r_aa.exposed : r_ab.exposed;
		float friction_scale;
		const float static_lim = penetration * 0.95f;
		if (p_static_friction && tangent_sq <= static_lim * static_lim) {
			friction_scale = 1.0f;
		} else {
			const float tangent = std::sqrt(tangent_sq);
			const float kinetic = p_static_friction ? p_kinetic_friction * (1.0f - pair_exposure * 0.35f) : p_kinetic_friction * (1.0f - pair_exposure * 0.72f);
			const float ratio = (penetration * 1.35f) / tangent;
			friction_scale = (ratio < 1.0f ? ratio : 1.0f) * kinetic;
		}

		const float scale_w = friction_scale * inv_wsum;
		const float friction_x = tangent_x * scale_w;
		const float friction_y = tangent_y * scale_w;
		const float friction_z = tangent_z * scale_w;
		r_pa.px += friction_x * wi;
		r_pa.py += friction_y * wi;
		r_pa.pz += friction_z * wi;
		r_pb.px -= friction_x * wj;
		r_pb.py -= friction_y * wj;
		r_pb.pz -= friction_z * wj;
	}

	if (p_record_contacts) {
		if (ny > 0.34f && r_aa.upper_count < 250) {
			r_aa.upper_count++;
		} else if (ny < -0.34f && r_ab.upper_count < 250) {
			r_ab.upper_count++;
		}
	}
}

BeadFillerCore::SubstepResult BeadFillerCore::substep_range(int p_start, int p_end, float p_dt, const float p_gravity[3], const float p_inertial[3], const float p_angular[3], float p_agitation, bool p_warmup, bool p_backing_floor) {
	const float gx = p_gravity[0];
	const float gy = p_gravity[1];
	const float gz = p_gravity[2];

	const float ix = p_inertial[0];
	const float iy = p_inertial[1];
	const float iz = p_inertial[2];
	const float inertial_horizontal = std::sqrt(ix * ix + iz * iz);
	const float gravity_horizontal = std::sqrt(gx * gx + gz * gz);
	const float wy = p_angular[1];

	const bool settling_calm = !p_warmup && inertial_horizontal < 0.7f && p_agitation < 0.06f;
	const float top_drag = p_agitation > 0.12f ? 0.88f : 1.35f;
	const float warmup_damp = std::exp(-5.0f * p_dt);
	const float inv_inertial_h = inertial_horizontal > 1e-4f ? 1.0f / inertial_horizontal : 0.0f;
	const float inv_gravity_h = gravity_horizontal > 1e-4f ? 1.0f / gravity_horizontal : 0.0f;

	const float ceiling_y = on_carton_floor ? activity_floor_y + SETTLED_LAYERS_HEIGHT + CEILING_ABOVE_SURFACE : carry_ceiling_y;

	if (plate.present) {
		std::memcpy(plate.prev_pose, plate.pose, sizeof(plate.pose));
		if (!p_warmup) {
			predict_plate(p_dt, gy + iy);
		}
	}

	// 1. Прогноз положений и подсчёт шариков по ячейкам 3D-сетки (с каймой 1 ячейка со всех сторон).
	std::memset(cell_count.data(), 0, pad_total * sizeof(int32_t));
	std::memset(cell_has_awake.data(), 0, pad_total * sizeof(uint8_t));

	for (int i = p_start; i < p_end; i++) {
		if (rad[i] <= 0.0f) {
			continue;
		}
		const float x0 = px[i];
		const float y0 = py[i];
		const float z0 = pz[i];
		prev_x[i] = x0;
		prev_y[i] = y0;
		prev_z[i] = z0;

		float nx_pos = x0;
		float ny_pos = y0;
		float nz_pos = z0;
		const bool is_sleeping = !p_warmup && rest[i] >= 1.0f;

		if (!is_sleeping) {
			const float exposure = exposed[i];
			const float height_fraction = clampf_fast((y0 - activity_floor_y) * (1.0f / 0.06f), 0.0f, 1.0f);
			const float static_threshold = (1.52f + (1.0f - exposure) * 3.2f) * mu_scale[i];

			float effective_ix = 0.0f;
			float effective_iz = 0.0f;
			float shear_lift = 0.0f;
			if (!p_warmup && inertial_horizontal > 1e-4f) {
				if (inertial_horizontal > static_threshold) {
					const float excess = (inertial_horizontal - static_threshold) * inv_inertial_h;
					const float diff_mu = 1.44f - mu_scale[i];
					const float individual_roll = 0.72f + 0.62f * (diff_mu > 0.0f ? diff_mu : 0.0f);
					const float mobility = (0.16f + 2.35f * exposure * (0.38f + 0.62f * height_fraction)) * individual_roll;
					const float gain = excess * mobility;
					effective_ix = ix * gain;
					effective_iz = iz * gain;
					if (exposure > 0.48f && inertial_horizontal > static_threshold * 1.35f) {
						const float lift = (inertial_horizontal - static_threshold * 1.35f) * 0.32f * exposure * inv_mass[i];
						shear_lift = lift < 4.6f ? lift : 4.6f;
					}
				} else if (exposure > 0.55f && inertial_horizontal > 0.45f) {
					const float whisper = ((inertial_horizontal - 0.45f) / static_threshold) * 0.035f * exposure;
					effective_ix = ix * whisper;
					effective_iz = iz * whisper;
				}
			}

			const float effective_iy = p_warmup ? 0.0f : iy * (0.28f + 0.9f * exposure) + shear_lift;
			const float rotation_ax = p_warmup ? 0.0f : wy * z0 * 0.72f * exposure;
			const float rotation_az = p_warmup ? 0.0f : -wy * x0 * 0.72f * exposure;

			float effective_gx = 0.0f;
			float effective_gz = 0.0f;
			if (!p_warmup && gravity_horizontal > static_threshold * 0.48f) {
				const float gravity_excess = (gravity_horizontal - static_threshold * 0.48f) * inv_gravity_h;
				const float gravity_mobility = 0.2f + 1.18f * exposure;
				const float gg = gravity_excess * gravity_mobility;
				effective_gx = gx * gg;
				effective_gz = gz * gg;
			}

			const float horizontal_speed = std::sqrt(vx[i] * vx[i] + vz[i] * vz[i]);
			const float calm_brake = settling_calm && horizontal_speed < 0.11f ? (1.0f - horizontal_speed * (1.0f / 0.11f)) * 9.5f : 0.0f;
			const float horizontal_damping = p_warmup ? warmup_damp : std::exp(-(top_drag + (1.0f - exposure) * 5.2f + calm_brake) * p_dt);
			const float vertical_damping = p_warmup ? warmup_damp : std::exp(-(top_drag + (1.0f - exposure) * 4.5f) * p_dt);

			float velocity_x = (vx[i] + (effective_gx + effective_ix + rotation_ax) * p_dt) * horizontal_damping;
			float velocity_y = (vy[i] + (gy + effective_iy) * p_dt) * vertical_damping;
			float velocity_z = (vz[i] + (effective_gz + effective_iz + rotation_az) * p_dt) * horizontal_damping;

			const float speed_squared = velocity_x * velocity_x + velocity_y * velocity_y + velocity_z * velocity_z;
			if (speed_squared > 5.76f) {
				const float limit = 2.4f / std::sqrt(speed_squared);
				velocity_x *= limit;
				velocity_y *= limit;
				velocity_z *= limit;
			}

			vx[i] = velocity_x;
			vy[i] = velocity_y;
			vz[i] = velocity_z;
			nx_pos = x0 + velocity_x * p_dt;
			ny_pos = y0 + velocity_y * p_dt;
			nz_pos = z0 + velocity_z * p_dt;
			// В стоящей коробке потолок ограничивает подскок. Лежащую кучку он не сжимает: зажатая, она дрожит без конца.
			if (settling_calm) {
				ny_pos = std::min(ny_pos, std::max(y0, ceiling_y - rad[i] * 0.2f));
			}
			px[i] = nx_pos;
			py[i] = ny_pos;
			pz[i] = nz_pos;
		}

		int cx = (int)std::floor((nx_pos - grid_min_x) * INV_CELL_SIZE);
		int cy = (int)std::floor((ny_pos - grid_min_y) * INV_CELL_SIZE);
		int cz = (int)std::floor((nz_pos - grid_min_z) * INV_CELL_SIZE);
		if (cx < 0) {
			cx = 0;
		} else if (cx >= grid_nx) {
			cx = grid_nx - 1;
		}
		if (cy < 0) {
			cy = 0;
		} else if (cy >= grid_ny) {
			cy = grid_ny - 1;
		}
		if (cz < 0) {
			cz = 0;
		} else if (cz >= grid_nz) {
			cz = grid_nz - 1;
		}

		const int cell = (cx + 1) + pad_nx * ((cy + 1) + pad_ny * (cz + 1));
		bead_cell[i] = cell;
		cell_count[cell]++;
		if (!is_sleeping) {
			cell_has_awake[cell] = 1;
		}
	}

	// 2. Линейная упаковка шариков по ячейкам: проходы контактов идут строго подряд по кешу L1.
	occupied_cells.clear();
	int running = 0;
	for (int c = 0; c < pad_total; c++) {
		const int cnt = cell_count[c];
		cell_start[c] = running;
		cell_end[c] = running;
		if (cnt > 0) {
			occupied_cells.push_back(c);
			running += cnt;
		}
	}

	HotPosRad *hot_pos = sorted_pos.data();
	HotAux *hot_aux = sorted_aux.data();
	for (int i = p_start; i < p_end; i++) {
		if (rad[i] <= 0.0f) {
			continue;
		}
		const int cell = bead_cell[i];
		const int dst = cell_end[cell]++;
		hot_pos[dst] = { px[i], py[i], pz[i], rad[i] };
		HotAux &ha = hot_aux[dst];
		ha.prev_x = prev_x[i];
		ha.prev_y = prev_y[i];
		ha.prev_z = prev_z[i];
		ha.inv_mass = inv_mass[i];
		ha.exposed = exposed[i];
		ha.rest = rest[i];
		ha.orig_index = i;
		ha.upper_count = 0;
		ha.grounded = (!p_warmup && rest[i] >= 1.0f) ? 1 : 0;
	}

	// 3. Контакты: при спокойном оседании — 3 прохода для идеальной неподвижности стопки,
	// при активном переносе — 2 прохода (визуально неотличимо и на 33 % быстрее).
	const int iterations = (p_warmup || settling_calm) ? 3 : 2;
	const float kinetic_friction = p_warmup ? 0.24f : 0.30f;
	const bool static_friction = !p_warmup && settling_calm;
	const float floor_friction = static_friction ? 0.06f : 0.48f;
	const float floor_guard_y = (p_backing_floor || on_carton_floor ? backing_floor_y : sim_floor_y) + 0.0065f;
	const int bead_count = running;
	const int occ_count = (int)occupied_cells.size();
	const int32_t *occ_ptr = occupied_cells.data();
	const int32_t *c_start = cell_start.data();
	const int32_t *c_end = cell_end.data();
	uint8_t *c_awake = cell_has_awake.data();

	for (int iteration = 0; iteration < iterations; iteration++) {
		const bool record_contacts = iteration == iterations - 1;

		for (int oc = 0; oc < occ_count; oc++) {
			const int cell = occ_ptr[oc];
			const int a_start = c_start[cell];
			const int a_end = c_end[cell];
			uint8_t &awake_a = c_awake[cell];

			if (awake_a) {
				for (int a = a_start; a < a_end; a++) {
					HotPosRad &pa = hot_pos[a];
					HotAux &aa = hot_aux[a];
					for (int b = a + 1; b < a_end; b++) {
						resolve_pair_hot(pa, hot_pos[b], aa, hot_aux[b], awake_a, awake_a, kinetic_friction, static_friction, p_warmup, record_contacts);
					}
				}
			}

			for (int o = 0; o < 13; o++) {
				const int ncell = cell + neighbor_strides[o];
				const int b_start = c_start[ncell];
				const int b_end = c_end[ncell];
				uint8_t &awake_b = c_awake[ncell];
				if (b_start == b_end || !(awake_a | awake_b)) {
					continue;
				}
				for (int a = a_start; a < a_end; a++) {
					HotPosRad &pa = hot_pos[a];
					HotAux &aa = hot_aux[a];
					for (int b = b_start; b < b_end; b++) {
						resolve_pair_hot(pa, hot_pos[b], aa, hot_aux[b], awake_a, awake_b, kinetic_friction, static_friction, p_warmup, record_contacts);
					}
				}
			}
		}

		if (plate.present) {
			press_plate(hot_pos, hot_aux, bead_count, p_warmup, false);
		}

		// Стенки полости и гладкая опора (тригонометрия считается только для нижнего слоя рядом с дном).
		for (int k = 0; k < bead_count; k++) {
			HotAux &ha = hot_aux[k];
			if (!p_warmup && ha.rest >= 1.0f) {
				continue;
			}
			HotPosRad &hp = hot_pos[k];
			const float r = hp.rad;
			const float max_x = inner_half_x - r;
			const float max_z = inner_half_z - r;
			float x = hp.px;
			float y = hp.py;
			float z = hp.pz;

			bool hit_wall = false;
			if (x > max_x) {
				x = max_x;
				hit_wall = true;
			} else if (x < -max_x) {
				x = -max_x;
				hit_wall = true;
			}
			if (z > max_z) {
				z = max_z;
				hit_wall = true;
			} else if (z < -max_z) {
				z = -max_z;
				hit_wall = true;
			}

			if (y < floor_guard_y + r) {
				const float min_y = (p_backing_floor ? backing_bed_height_f(x, z) : dynamic_support_y_f(x, z)) + r;
				if (y <= min_y + 0.0006f) {
					ha.grounded = 1;
				}
				if (y < min_y) {
					y = min_y;
					x = ha.prev_x + (x - ha.prev_x) * floor_friction;
					z = ha.prev_z + (z - ha.prev_z) * floor_friction;
				}
			}

			const float max_y = ceiling_y - r * 0.2f;
			if (!p_warmup && !settling_calm && y > max_y) {
				y = max_y;
			}

			if (hit_wall && !p_warmup) {
				y = ha.prev_y + (y - ha.prev_y) * 0.8f;
			}

			hp.px = x;
			hp.py = y;
			hp.pz = z;
		}
	}

	if (plate.present) {
		press_plate(hot_pos, hot_aux, bead_count, p_warmup, true);
	}

	// 4. Записываем результаты обратно в SoA и обновляем скорости и послойный сон.
	const float inverse_dt = 1.0f / p_dt;
	float total_top_speed = 0.0f;
	int top_count = 0;
	SubstepResult result;

	for (int k = 0; k < bead_count; k++) {
		const HotPosRad &hp = hot_pos[k];
		const HotAux &ha = hot_aux[k];
		const int i = ha.orig_index;
		px[i] = hp.px;
		py[i] = hp.py;
		pz[i] = hp.pz;
		rest[i] = ha.rest;
		upper_count[i] = ha.upper_count;
		grounded[i] = ha.grounded;

		if (!p_warmup && ha.rest >= 1.0f) {
			vx[i] = vy[i] = vz[i] = 0.0f;
			continue;
		}

		const float height_bonus = clampf_fast((hp.py - (activity_floor_y + 0.034f)) * (1.0f / 0.022f), 0.0f, 1.0f);
		const float target_exposure = clampf_fast((1.0f - (float)ha.upper_count * 0.46f) * (0.45f + 0.55f * height_bonus), 0.0f, 1.0f);
		const float next_exp = ha.exposed + (target_exposure - ha.exposed) * 0.35f;
		exposed[i] = next_exp;

		float velocity_x = (hp.px - ha.prev_x) * inverse_dt;
		float velocity_y = (hp.py - ha.prev_y) * inverse_dt;
		float velocity_z = (hp.pz - ha.prev_z) * inverse_dt;
		const float speed = std::sqrt(velocity_x * velocity_x + velocity_y * velocity_y + velocity_z * velocity_z);

		float cur_rest = ha.rest;
		if (settling_calm && !has_growing_beads) {
			if (ha.grounded == 1 && speed < 0.046f && std::fabs(velocity_y) < 0.032f) {
				cur_rest = std::min(1.0f, cur_rest + p_dt * 6.2f);
				rest[i] = cur_rest;
				const float glide = 1.0f - cur_rest * 0.55f;
				velocity_x *= glide;
				velocity_y *= glide;
				velocity_z *= glide;
				if (cur_rest >= 1.0f) {
					velocity_x = 0.0f;
					velocity_y = 0.0f;
					velocity_z = 0.0f;
				}
			} else if (speed > 0.068f) {
				cur_rest = std::max(0.0f, cur_rest - p_dt * 10.0f);
				rest[i] = cur_rest;
			}
		}

		vx[i] = velocity_x;
		vy[i] = velocity_y;
		vz[i] = velocity_z;

		if (p_warmup || cur_rest < 1.0f) {
			result.awake_count++;
			const float post_speed = std::sqrt(velocity_x * velocity_x + velocity_y * velocity_y + velocity_z * velocity_z);
			if (post_speed > result.max_awake_speed) {
				result.max_awake_speed = post_speed;
			}
		}
		if (next_exp > 0.4f) {
			total_top_speed += std::sqrt(velocity_x * velocity_x + velocity_z * velocity_z) + std::fabs(velocity_y) * 0.6f;
			top_count++;
		}
	}

	if (plate.present) {
		for (int axis = 0; axis < 3; axis++) {
			const float reach = axis == 0 ? 1.0f : (axis == 1 ? plate.half_u : plate.half_v);
			const float speed = (plate.pose[axis] - plate.prev_pose[axis]) * inverse_dt * reach;
			plate.velocity[axis] = p_warmup ? 0.0f : clampf_fast(speed, -PLATE_MAX_SPEED, PLATE_MAX_SPEED) / reach;
		}
		const float plate_speed = plate.corner_travel(plate.prev_pose, plate.pose) * inverse_dt;
		result.max_awake_speed = std::max(result.max_awake_speed, plate_speed);
		result.awake_count += plate_speed > 0.028f;
	}
	result.shear = top_count > 0 ? std::min(1.5f, (total_top_speed / (float)top_count) * 2.8f) : 0.0f;
	return result;
}

// Затенение шариков и отсечение полностью засыпанных: при p_compact_visible пересобирает компактный список
// (при засыпке и засыпании), а во время движения лишь добавляет вскрывшиеся шарики в конец, сохраняя
// неизменные номера слотов MultiMesh для чистых векторов движения TAA.
void BeadFillerCore::update_ambient_occlusion_and_visibility(float p_alpha, bool p_compact_visible) {
	std::fill(dynamic_cover_field.begin(), dynamic_cover_field.end(), backing_floor_y);

	for (int i = 0; i < simulated_count; i++) {
		if (rad[i] <= 0.0f) {
			continue;
		}
		const int cell = height_field_index(px[i], pz[i]);
		dynamic_cell_index[i] = cell;
		const float top_y = py[i] + rad[i];
		if (top_y > dynamic_cover_field[cell]) {
			dynamic_cover_field[cell] = top_y;
		}
	}

	// Минимальный свод в окне 3×3: консервативная граница отсечения гарантирует отсутствие дыр даже под углом.
	for (int gz = 0; gz < height_field_nz; gz++) {
		const int z0 = gz > 0 ? gz - 1 : 0;
		const int z1 = gz + 1 < height_field_nz ? gz + 1 : height_field_nz - 1;
		for (int gx = 0; gx < height_field_nx; gx++) {
			const int x0 = gx > 0 ? gx - 1 : 0;
			const int x1 = gx + 1 < height_field_nx ? gx + 1 : height_field_nx - 1;
			float min_h = 1e9f;
			for (int nz = z0; nz <= z1; nz++) {
				const int row = nz * height_field_nx;
				for (int nx = x0; nx <= x1; nx++) {
					const float h = dynamic_cover_field[row + nx];
					if (h < min_h) {
						min_h = h;
					}
				}
			}
			min_cover_field[gz * height_field_nx + gx] = min_h;
		}
	}

	if (p_compact_visible) {
		visible_indices.clear();
		std::fill(in_visible_list.begin(), in_visible_list.end(), 0);
	}

	const bool update_ao = p_alpha > 0.0f;
	for (int i = 0; i < simulated_count; i++) {
		if (rad[i] <= 0.0f) {
			continue;
		}
		const int cell = dynamic_cell_index[i];
		const float top_y = py[i] + rad[i];
		if (update_ao) {
			const float local_top = dynamic_cover_field[cell];
			const float depth_below_top = std::max(0.0f, local_top - top_y);
			const float top_proximity = 1.0f - clampf_fast(depth_below_top * (1.0f / 0.044f), 0.0f, 1.0f);

			const float exposure = exposed[i];
			const float wall_x = inner_half_x - std::fabs(px[i]) - rad[i];
			const float wall_z = inner_half_z - std::fabs(pz[i]) - rad[i];
			const float min_wall = wall_x < wall_z ? wall_x : wall_z;
			const float wall_ao = 0.88f + 0.12f * clampf_fast(min_wall * (1.0f / 0.032f), 0.0f, 1.0f);

			const float depth_ao = 0.62f + 0.38f * std::pow(top_proximity, 0.78f);
			const float neighbor_ao = 0.74f + 0.26f * exposure;
			const float target = clampf_fast(depth_ao * 0.56f + neighbor_ao * 0.44f, 0.6f, 1.0f) * wall_ao;
			ao[i] += (target - ao[i]) * p_alpha;
		}

		if (top_y >= min_cover_field[cell] - OCCLUSION_CULL_DEPTH) {
			if (p_compact_visible || !in_visible_list[i]) {
				in_visible_list[i] = 1;
				visible_indices.push_back(i);
			}
		}
	}

	for (int s = 0; s < total_count - simulated_count; s++) {
		const int index = dynamic_count + s;
		const int cell = static_cell_index[s];
		const float top_y = py[index] + rad[index];
		if (update_ao) {
			const float canopy_y = dynamic_cover_field[cell];
			const float cover_depth = std::max(0.0f, canopy_y - top_y);
			const float uncovered = 1.0f - clampf_fast((cover_depth - 0.004f) * (1.0f / 0.032f), 0.0f, 1.0f);
			const float target = clampf_fast(0.64f + 0.35f * uncovered, 0.62f, 0.99f) * static_wall_ao[s];
			ao[index] += (target - ao[index]) * p_alpha;
		}

		if (top_y >= min_cover_field[cell] - OCCLUSION_CULL_DEPTH) {
			if (p_compact_visible || !in_visible_list[index]) {
				in_visible_list[index] = 1;
				visible_indices.push_back(index);
			}
		}
	}
}

void BeadFillerCore::step_world_beads(double p_delta, const BeadFillerFrame &p_frame, BeadFillerSurroundings &p_surroundings) {
	const double dt = std::min(0.033, std::max(0.001, p_delta));
	bool any_active = false;
	const double air_drag = std::exp(-AIR_DRAG * dt);

	const double *basis = p_frame.basis;
	const double det = std::fabs(
			basis[0] * (basis[4] * basis[8] - basis[5] * basis[7]) -
			basis[1] * (basis[3] * basis[8] - basis[5] * basis[6]) +
			basis[2] * (basis[3] * basis[7] - basis[4] * basis[6]));
	const double inv_world_scale = det > 1e-12 ? 1.0 / std::cbrt(det) : 1.0;

	for (int i = 0; i < MAX_WORLD_BEADS; i++) {
		BeadFillerWorldBead &bead = world_beads[i];
		if (!bead.active) {
			continue;
		}
		any_active = true;

		bead.age += dt;

		// A resting bead has no motion query below. Refresh its contact before applying gravity.
		if (!bead.floor_known && bead.vx == 0.0 && bead.vz == 0.0 && std::fabs(bead.vy) < 0.08) {
			bead.floor_y = p_surroundings.floor_height(bead.x, bead.y, bead.z);
			bead.floor_known = true;
		}
		const double floor_y = bead.floor_y;
		const bool on_floor = bead.floor_known && bead.y <= floor_y + bead.radius + 0.0025 && std::fabs(bead.vy) < 0.08;

		if (!on_floor) {
			bead.vy -= WORLD_GRAVITY * dt;
			bead.vx *= air_drag;
			bead.vy *= air_drag;
			bead.vz *= air_drag;
		} else {
			bead.y = floor_y + bead.radius;
			bead.vy = 0.0;
			const double speed = std::sqrt(bead.vx * bead.vx + bead.vz * bead.vz);
			if (speed > 0.004) {
				const double next_speed = std::max(0.0, speed - bead.roll_deceleration * dt);
				const double nx = bead.vx / speed;
				const double nz = bead.vz / speed;
				const double wobble = std::sin(bead.age * bead.wobble_frequency + bead.wobble_phase) * bead.wobble_amplitude * std::min(1.0, speed * 3.5);
				bead.vx = nx * next_speed - nz * wobble * next_speed;
				bead.vz = nz * next_speed + nx * wobble * next_speed;
			} else {
				bead.vx = 0.0;
				bead.vz = 0.0;
			}
		}

		const double from_x = bead.x;
		const double from_y = bead.y;
		const double from_z = bead.z;
		const bool stationary_on_floor = on_floor && bead.vx == 0.0 && bead.vz == 0.0;

		if (!stationary_on_floor) {
			bead.x += bead.vx * dt;
			bead.y += bead.vy * dt;
			bead.z += bead.vz * dt;

			if (bead.leaving_cavity) {
				climb_out_of_cavity(bead, p_frame, inv_world_scale);
			} else if (bead.age > 0.055) {
				collide_world_bead_with_box(bead, p_frame, inv_world_scale);
			}

			const double new_floor_y = p_surroundings.floor_height(bead.x, bead.y, bead.z);
			bead.floor_y = new_floor_y;
			bead.floor_known = true;
			if (bead.y - bead.radius < new_floor_y) {
				bead.y = new_floor_y + bead.radius;
				if (bead.vy < -0.15) {
					const double impact_speed = -bead.vy;
					bead.vy = impact_speed * bead.restitution;
					bead.vx = bead.vx * 0.87 + (random() - 0.5) * std::min(0.14, impact_speed * 0.09);
					bead.vz = bead.vz * 0.87 + (random() - 0.5) * std::min(0.14, impact_speed * 0.09);
					bead.bounce_count++;
					if (impact_speed > 0.24 && bead.bounce_count <= 5) {
						p_surroundings.floor_bounced(impact_speed, bead.x, bead.y, bead.z);
					}
				} else {
					bead.vy = 0.0;
				}
			}

			p_surroundings.confine(bead, from_x, from_y, from_z);
		}

		const double horizontal_speed = std::sqrt(bead.vx * bead.vx + bead.vz * bead.vz);
		if (bead.y <= bead.floor_y + bead.radius + 0.003 && horizontal_speed < 0.032) {
			bead.rest_time += dt;
		}

		const bool should_fade = bead.rest_time > 0.95 || bead.age >= bead.fade_start_age;
		if (should_fade) {
			const double fade = bead.rest_time > 0.95 ? std::min(1.0, (bead.rest_time - 0.95) / 0.44) : std::min(1.0, (bead.age - bead.fade_start_age) / 0.44);
			const double inverse = 1.0 - fade;
			bead.scale = inverse * inverse * (3.0 - 2.0 * inverse);
			if (fade >= 1.0 || bead.age >= bead.max_life + 0.5) {
				bead.active = false;
				bead.scale = 0.0;
			}
		} else {
			bead.scale = 1.0;
		}
	}

	if (any_active) {
		world_dirty = true;
	}
}

void BeadFillerCore::climb_out_of_cavity(BeadFillerWorldBead &r_bead, const BeadFillerFrame &p_frame, double p_inv_world_scale) {
	const double offset[3] = { r_bead.x - p_frame.origin[0], r_bead.y - p_frame.origin[1], r_bead.z - p_frame.origin[2] };
	double local[3];
	transform_vector(p_frame.inverse_basis, offset, local);
	const double r = r_bead.radius * p_inv_world_scale;
	if (local[1] >= shape.outer_height + r * 0.4) {
		r_bead.leaving_cavity = false;
		return;
	}
	local[0] = clampd_fast(local[0], r - shape.inner_half_x, shape.inner_half_x - r);
	local[2] = clampd_fast(local[2], r - shape.inner_half_z, shape.inner_half_z - r);
	double world[3];
	transform_vector(p_frame.basis, local, world);
	r_bead.x = world[0] + p_frame.origin[0];
	r_bead.y = world[1] + p_frame.origin[1];
	r_bead.z = world[2] + p_frame.origin[2];
}

void BeadFillerCore::collide_world_bead_with_box(BeadFillerWorldBead &r_bead, const BeadFillerFrame &p_frame, double p_inv_world_scale) {
	const double offset[3] = { r_bead.x - p_frame.origin[0], r_bead.y - p_frame.origin[1], r_bead.z - p_frame.origin[2] };
	double local[3];
	transform_vector(p_frame.inverse_basis, offset, local);

	if (std::fabs(local[0]) > shape.outer_half_x + 0.23 || std::fabs(local[2]) > shape.outer_half_z + 0.219 ||
			local[1] > shape.outer_height + 0.166 || local[1] < -0.04) {
		return;
	}

	const double r = r_bead.radius * p_inv_world_scale;
	const double half_x = shape.outer_half_x + 0.001;
	const double half_z = shape.outer_half_z + 0.001;
	const double world_velocity[3] = { r_bead.vx, r_bead.vy, r_bead.vz };

	for (const BeadFillerFlap &flap : flaps) {
		const double cos_elevation = std::cos(flap.elevation);
		const double sin_elevation = std::sin(flap.elevation);

		const double across = flap.along_x ? (local[0] - flap.hinge_position) * flap.sign : (local[2] - flap.hinge_position) * flap.sign;
		const double span = flap.along_x ? local[2] : local[0];
		if (std::fabs(span) > flap.half_span + r * 0.6) {
			continue;
		}

		const double dy = local[1] - flap.hinge_y;
		const double along = across * cos_elevation + dy * sin_elevation;
		const double perpendicular = -across * sin_elevation + dy * cos_elevation;

		if (along >= 0.005 && along <= flap.length + r * 0.5 && perpendicular < r + 0.002 && perpendicular > -0.018) {
			double velocity[3];
			transform_vector(p_frame.inverse_basis, world_velocity, velocity);
			const double nx = flap.along_x ? -sin_elevation * flap.sign : 0.0;
			const double ny = cos_elevation;
			const double nz = flap.along_x ? 0.0 : -sin_elevation * flap.sign;
			const double normal_speed = velocity[0] * nx + velocity[1] * ny + velocity[2] * nz;

			if (normal_speed < 0.0) {
				const double push = r + 0.002 - perpendicular;
				local[0] += nx * push;
				local[1] += ny * push;
				local[2] += nz * push;

				const double bounce = -(1.0 + 0.46) * normal_speed;
				velocity[0] += nx * bounce + (flap.along_x ? flap.sign * 0.24 : 0.0);
				velocity[1] += ny * bounce;
				velocity[2] += nz * bounce + (flap.along_x ? 0.0 : flap.sign * 0.24);

				double world[3];
				transform_vector(p_frame.basis, local, world);
				r_bead.x = world[0] + p_frame.origin[0];
				r_bead.y = world[1] + p_frame.origin[1];
				r_bead.z = world[2] + p_frame.origin[2];
				transform_vector(p_frame.basis, velocity, world);
				r_bead.vx = world[0];
				r_bead.vy = world[1];
				r_bead.vz = world[2];
				return;
			}
		}
	}

	if (local[1] < shape.outer_height + r * 0.4 && local[1] > -r && std::fabs(local[0]) < half_x + r && std::fabs(local[2]) < half_z + r) {
		const double penetration_pos_x = half_x + r - local[0];
		const double penetration_neg_x = half_x + r + local[0];
		const double penetration_pos_z = half_z + r - local[2];
		const double penetration_neg_z = half_z + r + local[2];
		const double min_penetration = std::min(std::min(penetration_pos_x, penetration_neg_x), std::min(penetration_pos_z, penetration_neg_z));

		if (local[1] > shape.outer_height - 0.025 && r_bead.vy > 0.1) {
			return;
		}

		double nx = 0.0;
		double nz = 0.0;
		if (min_penetration == penetration_pos_x) {
			local[0] = half_x + r;
			nx = 1.0;
		} else if (min_penetration == penetration_neg_x) {
			local[0] = -(half_x + r);
			nx = -1.0;
		} else if (min_penetration == penetration_pos_z) {
			local[2] = half_z + r;
			nz = 1.0;
		} else {
			local[2] = -(half_z + r);
			nz = -1.0;
		}

		double velocity[3];
		transform_vector(p_frame.inverse_basis, world_velocity, velocity);
		const double normal_speed = velocity[0] * nx + velocity[2] * nz;
		if (normal_speed < 0.0) {
			velocity[0] -= 1.48 * normal_speed * nx;
			velocity[2] -= 1.48 * normal_speed * nz;
		}

		double world[3];
		transform_vector(p_frame.basis, local, world);
		r_bead.x = world[0] + p_frame.origin[0];
		r_bead.y = world[1] + p_frame.origin[1];
		r_bead.z = world[2] + p_frame.origin[2];
		transform_vector(p_frame.basis, velocity, world);
		r_bead.vx = world[0];
		r_bead.vy = world[1];
		r_bead.vz = world[2];
	}
}
