# AO из CompositorEffect

- **Свойство `provides_ambient_occlusion` и флаг `COMPOSITOR_EFFECT_FLAG_PROVIDES_AMBIENT_OCCLUSION`** —
  [compositor.cpp](../scene/resources/compositor.cpp),
  [compositor.h](../scene/resources/compositor.h),
  [rendering_server.cpp](../servers/rendering/rendering_server.cpp),
  [rendering_server_enums.h](../servers/rendering/rendering_server_enums.h),
  [CompositorEffect.xml](../doc/classes/CompositorEffect.xml),
  [RenderingServer.xml](../doc/classes/RenderingServer.xml).

- **Эффект PRE_OPAQUE пишет буфер SSAO вместо встроенного SSAO, освещение применяет его как SSAO** —
  [render_forward_clustered.cpp](../servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.cpp),
  [render_forward_clustered.h](../servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.h).

- **Выбор первого провайдера и подтверждение записи AO в текущем кадре** —
  [renderer_scene_render_rd.cpp](../servers/rendering/renderer_rd/renderer_scene_render_rd.cpp),
  [renderer_scene_render_rd.h](../servers/rendering/renderer_rd/renderer_scene_render_rd.h).

- **Камера вьюпорта для проверки истории эффекта** —
  [renderer_viewport.cpp](../servers/rendering/renderer_viewport.cpp),
  [render_scene_buffers.h](../servers/rendering/storage/render_scene_buffers.h),
  [render_scene_buffers.cpp](../servers/rendering/storage/render_scene_buffers.cpp),
  [RenderSceneBuffers.xml](../doc/classes/RenderSceneBuffers.xml).
