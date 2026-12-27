# Surface Cache GI

- **Неоднородная индексация текстур материалов и отражений** —
  [rendering_device_commons.h](../servers/rendering/rendering_device_commons.h),
  [rendering_device_driver_vulkan.cpp](../drivers/vulkan/rendering_device_driver_vulkan.cpp),
  [rendering_device_driver_vulkan.h](../drivers/vulkan/rendering_device_driver_vulkan.h),
  [surface_cache_world.cpp](../modules/interior_surface_cache/surface_cache_world.cpp).

- **Мир GI и его ресурсы** —
  [surface_cache_world.cpp](../modules/interior_surface_cache/surface_cache_world.cpp),
  [surface_cache_world.h](../modules/interior_surface_cache/surface_cache_world.h),
  [surface_cache_capture.cpp](../modules/interior_surface_cache/surface_cache_capture.cpp),
  [surface_cache_capture.h](../modules/interior_surface_cache/surface_cache_capture.h),
  [surface_cache_changes.cpp](../modules/interior_surface_cache/surface_cache_changes.cpp),
  [surface_cache_changes.h](../modules/interior_surface_cache/surface_cache_changes.h),
  [surface_cache_lights.cpp](../modules/interior_surface_cache/surface_cache_lights.cpp),
  [surface_cache_lights.h](../modules/interior_surface_cache/surface_cache_lights.h),
  [surface_cache_moved.cpp](../modules/interior_surface_cache/surface_cache_moved.cpp),
  [surface_cache_moved.h](../modules/interior_surface_cache/surface_cache_moved.h),
  [surface_cache_tlas.cpp](../modules/interior_surface_cache/surface_cache_tlas.cpp),
  [surface_cache_tlas.h](../modules/interior_surface_cache/surface_cache_tlas.h).

- **Изменения экземпляров и распределение работы по кадрам** —
  [surface_cache_scene.cpp](../modules/interior_surface_cache/surface_cache_scene.cpp).

- **События изменения сцены** —
  [renderer_scene_cull.cpp](../servers/rendering/renderer_scene_cull.cpp),
  [renderer_scene_cull.h](../servers/rendering/renderer_scene_cull.h).

- **Подготовка геометрии, деформации (`surface_cache_static_geometry`, `skeleton_bone_set_transform`), zero-copy вершинные буферы и refit BLAS** —
  [surface_cache_geometry.cpp](../modules/interior_surface_cache/surface_cache_geometry.cpp),
  [surface_cache_geometry.h](../modules/interior_surface_cache/surface_cache_geometry.h),
  [surface_cache_tlas.cpp](../modules/interior_surface_cache/surface_cache_tlas.cpp),
  [surface_cache_tlas.h](../modules/interior_surface_cache/surface_cache_tlas.h),
  [surface_cache_world.cpp](../modules/interior_surface_cache/surface_cache_world.cpp),
  [surface_cache_world.h](../modules/interior_surface_cache/surface_cache_world.h),
  [mesh_storage.cpp](../servers/rendering/renderer_rd/storage_rd/mesh_storage.cpp),
  [mesh_storage.h](../servers/rendering/renderer_rd/storage_rd/mesh_storage.h),
  [интерфейс MeshStorage](../servers/rendering/storage/mesh_storage.h),
  [mesh_storage.h без рендера](../servers/rendering/dummy/storage/mesh_storage.h),
  [mesh_storage.cpp для GLES3](../drivers/gles3/storage/mesh_storage.cpp),
  [mesh_storage.h для GLES3](../drivers/gles3/storage/mesh_storage.h).

- **Захват материалов** —
  [render_forward_clustered.cpp](../servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.cpp),
  [render_forward_clustered.h](../servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.h).

- **Направление шлифовки и маска тонкой ткани в проходе глубины и при разрешении MSAA** —
  [scene_forward_clustered_inc.glsl](../servers/rendering/renderer_rd/shaders/forward_clustered/scene_forward_clustered_inc.glsl),
  [resolve.cpp](../servers/rendering/renderer_rd/effects/resolve.cpp),
  [resolve.h](../servers/rendering/renderer_rd/effects/resolve.h),
  [resolve.glsl](../servers/rendering/renderer_rd/shaders/effects/resolve.glsl).

- **Зависимости материалов, текстур и света** —
  [material_storage.cpp](../servers/rendering/renderer_rd/storage_rd/material_storage.cpp),
  [material_storage.h](../servers/rendering/renderer_rd/storage_rd/material_storage.h),
  [интерфейс MaterialStorage](../servers/rendering/storage/material_storage.h),
  [texture_storage.cpp](../servers/rendering/renderer_rd/storage_rd/texture_storage.cpp),
  [texture_storage.h](../servers/rendering/renderer_rd/storage_rd/texture_storage.h),
  [light_storage.cpp](../servers/rendering/renderer_rd/storage_rd/light_storage.cpp),
  [utilities.h](../servers/rendering/storage/utilities.h).

- **Чтение экранного GI, отражений и света с обратной стороны тонкой ткани в шейдере сцены** —
  [surface_cache_inc.glsl](../servers/rendering/renderer_rd/shaders/surface_cache_inc.glsl),
  [scene_forward_clustered.glsl](../servers/rendering/renderer_rd/shaders/forward_clustered/scene_forward_clustered.glsl).

- **Состояние рендера** —
  [render_scene_data_rd.cpp](../servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.cpp),
  [render_scene_data_rd.h](../servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h),
  [scene_data_inc.glsl](../servers/rendering/renderer_rd/shaders/scene_data_inc.glsl),
  [renderer_scene_render.h](../servers/rendering/renderer_scene_render.h),
  [renderer_geometry_instance.h](../servers/rendering/renderer_geometry_instance.h).

- **Режимы и переменные GI в языке шейдеров** —
  [shader_types.cpp](../servers/rendering/shader_types.cpp),
  [shader_preprocessor.cpp](../servers/rendering/shader_preprocessor.cpp),
  [scene_shader_forward_clustered.cpp](../servers/rendering/renderer_rd/forward_clustered/scene_shader_forward_clustered.cpp),
  [scene_shader_forward_clustered.h](../servers/rendering/renderer_rd/forward_clustered/scene_shader_forward_clustered.h).

- **Заглушки GI для Forward Mobile, GLES3 и компиляции без рендера** —
  [material_storage.cpp без рендера](../servers/rendering/dummy/storage/material_storage.cpp),
  [scene_shader_forward_mobile.cpp](../servers/rendering/renderer_rd/forward_mobile/scene_shader_forward_mobile.cpp),
  [scene_forward_mobile.glsl](../servers/rendering/renderer_rd/shaders/forward_mobile/scene_forward_mobile.glsl),
  [material_storage.cpp](../drivers/gles3/storage/material_storage.cpp),
  [scene.glsl](../drivers/gles3/shaders/scene.glsl).

- **API сцены** —
  [rendering_server.cpp](../servers/rendering/rendering_server.cpp),
  [rendering_server.h](../servers/rendering/rendering_server.h),
  [rendering_server_default.h](../servers/rendering/rendering_server_default.h),
  [rendering_server_types.h](../servers/rendering/rendering_server_types.h),
  [rendering_method.h](../servers/rendering/rendering_method.h).

- **Подключение нативного модуля** —
  [register_types.cpp](../modules/interior_surface_cache/register_types.cpp),
  [register_types.h](../modules/interior_surface_cache/register_types.h),
  [surface_cache_runtime.h](../modules/interior_surface_cache/surface_cache_runtime.h),
  [SCsub](../modules/interior_surface_cache/SCsub),
  [config.py](../modules/interior_surface_cache/config.py).

Проходы экранного GI и отражений, их шаблоны и скрипты — в игре: [освещение](../../is-game/game/features/lighting/subsystems/gi/README.md#код).
Расширения Vulkan/RenderingDevice — [ray query](ray-query.md).
