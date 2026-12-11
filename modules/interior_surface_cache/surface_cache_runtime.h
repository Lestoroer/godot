// lestoroer#gi
#pragma once

#include "core/io/resource_loader.h"
#include "core/object/class_db.h"
#include "core/object/ref_counted.h"
#include "core/object/script_language.h"
#include "core/os/os.h"
#include "core/templates/local_vector.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/storage/render_data.h"

namespace SurfaceCache {
inline constexpr const char *GAME_SOURCE_ROOT = "res://features/lighting/subsystems/gi/src/";

inline Ref<RefCounted> script_object(const String &p_name) {
	Ref<Script> script = ResourceLoader::load(String(GAME_SOURCE_ROOT) + p_name + ".gd");
	ERR_FAIL_COND_V(script.is_null(), Ref<RefCounted>());
	Ref<RefCounted> object = Object::cast_to<RefCounted>(ClassDB::instantiate(script->get_instance_base_type()));
	ERR_FAIL_COND_V(object.is_null(), Ref<RefCounted>());
	object->set_script(script);
	return object;
}

// Вызов метода скрипта игры. Отказ вызова — нет метода, не те аргументы — возвращает пустое значение, как и
// обычный результат: его описание получает r_failure.
template <typename... VarArgs>
Variant call_script(Object *p_object, const StringName &p_method, String &r_failure, VarArgs... p_args) {
	Variant arguments[sizeof...(p_args) + 1] = { p_args..., Variant() };
	const Variant *pointers[sizeof...(p_args) + 1];
	for (uint32_t i = 0; i < sizeof...(p_args); ++i) {
		pointers[i] = &arguments[i];
	}
	Callable::CallError call_error;
	Variant result = p_object->callp(p_method, pointers, sizeof...(p_args), call_error);
	if (call_error.error != Callable::CallError::CALL_OK) {
		r_failure = Variant::get_call_error_text(p_object, p_method, pointers, sizeof...(p_args), call_error);
	}
	return result;
}

inline double milliseconds(uint64_t p_start) {
	return double(OS::get_singleton()->get_ticks_usec() - p_start) / 1000.0;
}

struct ScopeTimer {
	double &elapsed;
	uint64_t start = OS::get_singleton()->get_ticks_usec();
	explicit ScopeTimer(double &p_elapsed) :
			elapsed(p_elapsed) {}
	~ScopeTimer() { elapsed += milliseconds(start); }
};

struct Kernel {
	Ref<RefCounted> compiler;
	RID shader;
	RID pipeline;
	String error;
	bool initialize(RenderingDevice *p_device, const String &p_name, const PackedStringArray &p_defines = {}) {
		compiler = script_object("gpu_kernel");
		if (compiler.is_null() || !bool(compiler->call("initialize", p_device, String(GAME_SOURCE_ROOT) + p_name + ".glsl.template", p_defines))) {
			error = compiler.is_valid() ? String(compiler->get("error")) : "Cannot load Surface Cache shader compiler";
			return false;
		}
		shader = compiler->get("shader");
		pipeline = compiler->get("pipeline");
		return true;
	}
	void dispose() {
		if (compiler.is_valid()) {
			compiler->call("dispose");
			compiler.unref();
		}
		shader = RID();
		pipeline = RID();
	}
	void dispatch(RID p_set, const void *p_push, uint32_t p_bytes, const Vector3i &p_groups, RID p_set1 = RID()) const {
		RD *rd = RD::get_singleton();
		RD::ComputeListID list = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(list, pipeline);
		rd->compute_list_bind_uniform_set(list, p_set, 0);
		if (p_set1.is_valid()) {
			rd->compute_list_bind_uniform_set(list, p_set1, 1);
		}
		if (p_bytes) {
			rd->compute_list_set_push_constant(list, p_push, p_bytes);
		}
		rd->compute_list_dispatch(list, p_groups.x, p_groups.y, p_groups.z);
		rd->compute_list_end();
	}
	void elements(RID p_set, const void *p_push, uint32_t p_bytes, int p_count) const {
		dispatch(p_set, p_push, p_bytes, Vector3i(MAX((p_count + 63) / 64, 1), 1, 1));
	}
};

inline RD::Uniform uniform(uint32_t p_binding, RD::UniformType p_type, RID p_resource) {
	RD::Uniform result;
	result.binding = p_binding;
	result.uniform_type = p_type;
	result.append_id(p_resource);
	return result;
}
inline RID cached(const Kernel &p_kernel, const LocalVector<RD::Uniform> &p_uniforms) {
	return UniformSetCacheRD::get_singleton()->get_cache_vec(p_kernel.shader, 0, p_uniforms);
}
inline RID cached_buffers(const Kernel &p_kernel, std::initializer_list<RID> p_buffers) {
	LocalVector<RD::Uniform> uniforms;
	for (RID buffer : p_buffers) {
		uniforms.push_back(uniform(uniforms.size(), RD::UNIFORM_TYPE_STORAGE_BUFFER, buffer));
	}
	return cached(p_kernel, uniforms);
}

struct Ranges {
	int extent = 0;
	LocalVector<Vector2i> free;
	int allocate(int p_size) {
		ERR_FAIL_COND_V(p_size <= 0, 0);
		for (uint32_t i = 0; i < free.size(); ++i) {
			Vector2i block = free[i];
			if (block.y < p_size) {
				continue;
			}
			if (block.y == p_size) {
				free.remove_at(i);
			} else {
				free[i] = Vector2i(block.x + p_size, block.y - p_size);
			}
			return block.x;
		}
		int start = extent;
		extent += p_size;
		return start;
	}
	void release(int p_start, int p_size) {
		uint32_t at = 0;
		while (at < free.size() && free[at].x < p_start) {
			++at;
		}
		free.insert(at, Vector2i(p_start, p_size));
		if (at > 0) {
			ERR_FAIL_COND(free[at - 1].x + free[at - 1].y > free[at].x);
			if (free[at - 1].x + free[at - 1].y == free[at].x) {
				free[at - 1].y += free[at].y;
				free.remove_at(at--);
			}
		}
		if (at + 1 < free.size()) {
			ERR_FAIL_COND(free[at].x + free[at].y > free[at + 1].x);
			if (free[at].x + free[at].y == free[at + 1].x) {
				free[at].y += free[at + 1].y;
				free.remove_at(at + 1);
			}
		}
		if (!free.is_empty() && free[free.size() - 1].x + free[free.size() - 1].y == extent) {
			extent = free[free.size() - 1].x;
			free.remove_at(free.size() - 1);
		}
	}
};
}
