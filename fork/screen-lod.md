# Переключение visibility_range по доле высоты экрана

- **Настройки проекта (`rendering/mesh_lod/visibility_range/use_screen_height`, `distance_scale`) и API `RenderingServer` для переключения режима и глобального масштаба дистанций** —
  [rendering_method.h](../servers/rendering/rendering_method.h),
  [rendering_server.h](../servers/rendering/rendering_server.h),
  [rendering_server.cpp](../servers/rendering/rendering_server.cpp),
  [rendering_server_default.h](../servers/rendering/rendering_server_default.h),
  [RenderingServer.xml](../doc/classes/RenderingServer.xml).

- **Учёт вертикального размаха кадра (FOV в перспективе по евклидовой дистанции до объекта и размера в ортографии) и глобального `distance_scale` в проверке `visibility_range` (для куллинга и `VISIBILITY_RANGE_FADE_DEPENDENCIES`; шейдерный `VISIBILITY_RANGE_FADE_SELF` остаётся в исходных метрах)** —
  [renderer_scene_cull.h](../servers/rendering/renderer_scene_cull.h),
  [renderer_scene_cull.cpp](../servers/rendering/renderer_scene_cull.cpp).

- **Изолированная инвалидация кэша сцен (`.scn`) по `use_screen_height` и хэшу `import_script/path` (`import_script_md5` в `.godot/imported/*.md5`, `scene_import_settings_hash` и `ResourceImporterScene::are_import_settings_valid()`), чтобы редактор и `--import` автоматически переимпортировали устаревшие сцены без перевалидации текстур** —
  [resource_importer_scene.h](../editor/import/3d/resource_importer_scene.h),
  [resource_importer_scene.cpp](../editor/import/3d/resource_importer_scene.cpp),
  [editor_file_system.h](../editor/file_system/editor_file_system.h),
  [editor_file_system.cpp](../editor/file_system/editor_file_system.cpp).
