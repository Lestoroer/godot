// lestoroer#gi
#include "surface_cache_lights.h"

#include "core/math/math_funcs.h"
#include "core/variant/dictionary.h"

#include <cstring>

namespace SurfaceCache {

bool LightStore::set_emitters(const Array &p_emitters) {
	ERR_FAIL_COND_V_MSG(p_emitters.size() > MAX_EMITTERS, false, vformat("Surface Cache supports %d emitters, got %d", MAX_EMITTERS, p_emitters.size()));
	emitters.clear();
	emitter_instances.clear();
	for (int i = 0; i < p_emitters.size(); ++i) {
		Dictionary entry = p_emitters[i];
		ERR_FAIL_COND_V_MSG(!entry.has("instance") || !entry.has("surface") || !entry.has("rect"), false, "Surface Cache emitter needs instance, surface and rect");
		RID inst = entry["instance"];
		emitters.push_back({ inst, entry["surface"], entry["rect"] });
		emitter_instances.insert(inst);
	}
	dirty = true;
	return true;
}

bool LightStore::remove_light(RID p_source) {
	if (!lights.has(p_source)) {
		return false;
	}
	note_light_change(lights[p_source], PackedByteArray());
	lights.erase(p_source);
	dirty = true;
	return true;
}

bool LightStore::upsert_light(RID p_source, const RenderingServerTypes::SurfaceCacheChange &p_change) {
	if (p_change.light_type == RSE::LIGHT_AREA) {
		WARN_PRINT_ONCE("Surface Cache: skipping AreaLight3D (area light transport is not implemented yet).");
		return remove_light(p_source);
	}
	PackedByteArray encoded = encode_light(p_change);
	if (!lights.has(p_source) || lights[p_source] != encoded) {
		note_light_change(lights.has(p_source) ? lights[p_source] : PackedByteArray(), encoded);
		lights.insert(p_source, encoded);
		dirty = true;
		return true;
	}
	return false;
}

PackedByteArray LightStore::encode_light(const RenderingServerTypes::SurfaceCacheChange &p_light) const {
	Vector3 direction = -p_light.transform.basis.get_column(2).normalized();
	bool directional = p_light.light_type == RSE::LIGHT_DIRECTIONAL;
	Vector3 position = directional ? Vector3() : p_light.transform.origin;
	Color color = p_light.color.srgb_to_linear();
	const float *params = p_light.light_params;
	float values[] = {
		position.x, position.y, position.z, float(p_light.light_type), direction.x, direction.y, direction.z, directional ? 0.0f : params[RSE::LIGHT_PARAM_RANGE],
		color.r, color.g, color.b, params[RSE::LIGHT_PARAM_ENERGY] * params[RSE::LIGHT_PARAM_INDIRECT_ENERGY],
		params[RSE::LIGHT_PARAM_ATTENUATION], float(Math::cos(Math::deg_to_rad(double(params[RSE::LIGHT_PARAM_SPOT_ANGLE])))),
		params[RSE::LIGHT_PARAM_SPOT_ATTENUATION],
		directional ? float(Math::deg_to_rad(double(params[RSE::LIGHT_PARAM_SIZE])) * 0.5) : MAX(params[RSE::LIGHT_PARAM_SIZE], 0.08f)
	};
	PackedByteArray result;
	result.resize(sizeof(values));
	memcpy(result.ptrw(), values, sizeof(values));
	return result;
}

void LightStore::note_light_change(const PackedByteArray &p_previous, const PackedByteArray &p_current) {
	for (const PackedByteArray *data : { &p_previous, &p_current }) {
		if (!data->is_empty()) {
			float type;
			memcpy(&type, data->ptr() + 12, 4);
			if (int(type) == RSE::LIGHT_DIRECTIONAL) {
				sun_changed = true;
				return;
			}
		}
	}
	if (p_previous.is_empty() && p_current.is_empty()) {
		return;
	}
	PackedByteArray pair;
	pair.resize(LIGHT_BYTES * 2);
	memset(pair.ptrw(), 0, pair.size());
	if (!p_previous.is_empty()) {
		memcpy(pair.ptrw(), p_previous.ptr(), LIGHT_BYTES);
	}
	if (!p_current.is_empty()) {
		memcpy(pair.ptrw() + LIGHT_BYTES, p_current.ptr(), LIGHT_BYTES);
	}
	pending_changes.push_back(pair);
}

bool LightStore::sync_emitters(EmitterResolver p_resolve, const void *p_ctx) {
	PackedByteArray records;
	int count = 0;
	for (const Emitter &emitter : emitters) {
		Transform3D instance_transform;
		uint32_t surface = 0;
		if (!p_resolve(p_ctx, emitter.instance, emitter.surface, instance_transform, surface)) {
			continue;
		}
		Transform3D rect = instance_transform * emitter.rect;
		Vector3 u = rect.basis.get_column(0), v = rect.basis.get_column(1), normal = u.cross(v).normalized();
		float values[16] = { rect.origin.x, rect.origin.y, rect.origin.z, LIGHT_EMITTER, normal.x, normal.y, normal.z, 0.0f, u.x, u.y, u.z, 0.0f, v.x, v.y, v.z, 0.0f };
		memcpy(&values[7], &surface, 4);
		int offset = records.size();
		records.resize(offset + LIGHT_BYTES);
		memcpy(records.ptrw() + offset, values, LIGHT_BYTES);
		++count;
	}
	if (records != emitter_records) {
		emitter_records = records;
		active_emitters = count;
		dirty = true;
		return true;
	}
	return false;
}

PackedByteArray LightStore::build_gpu_buffer() const {
	PackedByteArray data;
	data.resize(MAX(uint32_t(LIGHT_BYTES), uint32_t(emitter_records.size()) + uint32_t(lights.size()) * LIGHT_BYTES));
	if (!emitter_records.is_empty()) {
		memcpy(data.ptrw(), emitter_records.ptr(), emitter_records.size());
	}
	int offset = emitter_records.size();
	for (const KeyValue<RID, PackedByteArray> &entry : lights) {
		memcpy(data.ptrw() + offset, entry.value.ptr(), LIGHT_BYTES);
		offset += LIGHT_BYTES;
	}
	return data;
}

uint32_t LightStore::required_bytes() const {
	return MAX(LIGHT_BYTES, Math::nearest_power_of_2_templated(uint32_t(emitters.size() + lights.size())) * LIGHT_BYTES);
}

void LightStore::consume_changes(TypedArray<PackedByteArray> &r_light_changes, bool &r_sun_or_sky_changed) {
	r_light_changes = pending_changes;
	pending_changes = TypedArray<PackedByteArray>();
	r_sun_or_sky_changed = sun_changed || sky_changed;
	sun_changed = false;
	sky_changed = false;
}

} // namespace SurfaceCache
