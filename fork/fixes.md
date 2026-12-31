# Самостоятельные исправления движка

- **`--editor --script` не создаёт лишний SceneTree, теряемый при установке MainLoop скрипта** —
  [main.cpp](../main/main.cpp).

- **Запрос normal/roughness от Compositor учитывается и без Environment** —
  [render_forward_clustered.cpp](../servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.cpp).

- **Вырожденный tangent basis и неиспользуемая normal map не порождают NaN** —
  [scene_forward_clustered.glsl](../servers/rendering/renderer_rd/shaders/forward_clustered/scene_forward_clustered.glsl).

- **Качество Hard у направленных теней не наследует билинейную PCF-фильтрацию sampler** —
  [scene_forward_lights_inc.glsl](../servers/rendering/renderer_rd/shaders/scene_forward_lights_inc.glsl).

- **TLAS использует адрес структуры ускорения BLAS** —
  [rendering_device_driver_vulkan.cpp](../drivers/vulkan/rendering_device_driver_vulkan.cpp),
  [rendering_device_driver_vulkan.h](../drivers/vulkan/rendering_device_driver_vulkan.h).

- **Первый диапазон записи в буфер экземпляров TLAS резервируется до следующей сборки** —
  [rendering_device.cpp](../servers/rendering/rendering_device.cpp).

- **RT/query SPIR-V обходит re-spirv, который не поддерживает эти инструкции** —
  [rendering_device_driver_vulkan.cpp](../drivers/vulkan/rendering_device_driver_vulkan.cpp).

- **Glow: порог `glow_hdr_threshold` и лимит `glow_luminance_cap` в первом проходе применяются до гауссова размытия `9×9`, чтобы мелкие HDR-диоды LED-лент затухали плавно по дистанции, а не обрывались при разбавлении ядром размытия** —
  [copy.glsl](../servers/rendering/renderer_rd/shaders/effects/copy.glsl).

- **Выход из движка ждёт, пока потоки `WorkerThreadPool` действительно освободятся, и не зависает при оставшихся задачах** —
  [worker_thread_pool.cpp](../core/object/worker_thread_pool.cpp).

- **Выход из движка освобождает недоигравшие звуки** (upstream PR 122742) —
  [audio_server.cpp](../servers/audio/audio_server.cpp).

- **После остановки отдельного потока рендера `RenderingDevice` снова принадлежит главному потоку** (upstream PR 126350) —
  [rendering_server_default.cpp](../servers/rendering/rendering_server_default.cpp).

- **Экземпляр, который не рисовали после переноса (например, дальний уровень детализации), при первом показе не считается движущимся** —
  [render_forward_clustered.cpp](../servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.cpp).

- **Запрос отчёта о потере устройства Vulkan и остановка до повторного использования незавершённого кадра** —
  [rendering_device_driver_vulkan.cpp](../drivers/vulkan/rendering_device_driver_vulkan.cpp),
  [rendering_device_driver_vulkan.h](../drivers/vulkan/rendering_device_driver_vulkan.h).

- **Исходные стадии барьера при смене способа чтения буфера** —
  [rendering_device_graph.cpp](../servers/rendering/rendering_device_graph.cpp).

- **Проверка доминирования блоков при оптимизации загрузок в re-spirv** —
  [re-spirv.cpp](../thirdparty/re-spirv/re-spirv.cpp),
  [re-spirv.h](../thirdparty/re-spirv/re-spirv.h),
  [тест условной записи](../tests/servers/rendering/test_spirv_dominance.cpp).

- **Формат по умолчанию для usampler2D и разрешённые представления текстур RenderingDevice** —
  [material_storage.cpp](../servers/rendering/renderer_rd/storage_rd/material_storage.cpp),
  [texture_storage.cpp](../servers/rendering/renderer_rd/storage_rd/texture_storage.cpp),
  [rendering_device.cpp](../servers/rendering/rendering_device.cpp),
  [rendering_device.h](../servers/rendering/rendering_device.h).

- **Копирование скорости для TAA в формате RG16F с внутренним разрешением рендера** —
  [taa.cpp](../servers/rendering/renderer_rd/effects/taa.cpp),
  [copy_effects.cpp](../servers/rendering/renderer_rd/effects/copy_effects.cpp),
  [copy_effects.h](../servers/rendering/renderer_rd/effects/copy_effects.h),
  [copy.glsl](../servers/rendering/renderer_rd/shaders/effects/copy.glsl).

- **Переход после загрузки текстуры без трекера графа делает данные видимыми при первом чтении из шейдера** —
  [rendering_device.cpp](../servers/rendering/rendering_device.cpp).

- **Буфер кеша конвейеров Vulkan не удерживается в RAM после создания и сериализации, а сохранение не блокирует мьютекс `RenderingDevice` и выполняется атомарно** —
  [rendering_device_driver_vulkan.h](../drivers/vulkan/rendering_device_driver_vulkan.h),
  [rendering_device_driver_vulkan.cpp](../drivers/vulkan/rendering_device_driver_vulkan.cpp),
  [rendering_device.h](../servers/rendering/rendering_device.h),
  [rendering_device.cpp](../servers/rendering/rendering_device.cpp).

- **Вьюпорты с `transparent_bg` не выделяют заранее глобальные буферы `specular`, `normal_roughness`, `backbuffer` и `depth_backbuffer` без запроса в самом вьюпорте** —
  [render_forward_clustered.cpp](../servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.cpp).

- **Обновление экспортов в `GDScript::reload()` переиспользует уже разобранный и проанализированный AST вместо повторного разбора скрипта** —
  [gdscript.h](../modules/gdscript/gdscript.h),
  [gdscript.cpp](../modules/gdscript/gdscript.cpp).

- **`GDScriptAnalyzer::reduce_preload()` не читает `.import`-файлы через `get_resource_type()` для расширений, которые не могут быть `GDScript`** —
  [gdscript_analyzer.cpp](../modules/gdscript/gdscript_analyzer.cpp).

- **`GDScriptCache` и `GDScript::load_source_code()` не перечитывают с диска уже загруженный исходник и не проверяют `PackedScene` у обычных `.gd`/`.gdc`** —
  [gdscript_cache.cpp](../modules/gdscript/gdscript_cache.cpp),
  [gdscript.cpp](../modules/gdscript/gdscript.cpp).
