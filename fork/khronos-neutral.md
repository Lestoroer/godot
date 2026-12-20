# Тонмаппер Khronos Neutral

- **Режим и параметры в Environment** —
  [environment.h](../scene/resources/environment.h),
  [environment.cpp](../scene/resources/environment.cpp),
  [Environment.xml](../doc/classes/Environment.xml),
  [khronos_neutral.h](../servers/rendering/khronos_neutral.h).

- **Передача параметров через RenderingServer** —
  [rendering_server_enums.h](../servers/rendering/rendering_server_enums.h),
  [rendering_server.h](../servers/rendering/rendering_server.h),
  [rendering_server.cpp](../servers/rendering/rendering_server.cpp),
  [rendering_server_default.h](../servers/rendering/rendering_server_default.h),
  [rendering_method.h](../servers/rendering/rendering_method.h),
  [renderer_scene_cull.h](../servers/rendering/renderer_scene_cull.h),
  [renderer_scene_render.h](../servers/rendering/renderer_scene_render.h),
  [renderer_scene_render.cpp](../servers/rendering/renderer_scene_render.cpp),
  [RenderingServer.xml](../doc/classes/RenderingServer.xml).

- **Параметры окружения и упаковка для GPU** —
  [environment_storage.h](../servers/rendering/storage/environment_storage.h),
  [environment_storage.cpp](../servers/rendering/storage/environment_storage.cpp).

- **Общая кривая и выбор режима в шейдерах** —
  [khronos_neutral_inc.glsl](../servers/rendering/khronos_neutral_inc.glsl),
  [tonemap.glsl](../servers/rendering/renderer_rd/shaders/effects/tonemap.glsl),
  [tonemap_mobile.glsl](../servers/rendering/renderer_rd/shaders/effects/tonemap_mobile.glsl),
  [tonemap_inc.glsl](../drivers/gles3/shaders/tonemap_inc.glsl).

- **Специализация шейдера Forward Mobile** —
  [tone_mapper.h](../servers/rendering/renderer_rd/effects/tone_mapper.h),
  [tone_mapper.cpp](../servers/rendering/renderer_rd/effects/tone_mapper.cpp).
