# Самостоятельные исправления движка

- **`--editor --script` не создаёт лишний SceneTree, теряемый при установке MainLoop скрипта** —
  [main.cpp](../main/main.cpp).

- **Запрос normal/roughness от Compositor учитывается и без Environment** —
  [render_forward_clustered.cpp](../servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.cpp).

- **Вырожденный tangent basis и неиспользуемая normal map не порождают NaN** —
  [scene_forward_clustered.glsl](../servers/rendering/renderer_rd/shaders/forward_clustered/scene_forward_clustered.glsl).

- **Качество Hard у направленных теней не наследует билинейную PCF-фильтрацию sampler** —
  [scene_forward_lights_inc.glsl](../servers/rendering/renderer_rd/shaders/scene_forward_lights_inc.glsl).

- **Маска видимости RT-дескрипторов использует биты стадий** —
  [rendering_shader_container.cpp](../servers/rendering/rendering_shader_container.cpp).

- **TLAS использует адрес acceleration structure; битовые поля экземпляра формируются в CPU-памяти перед записью в upload-буфер** —
  [rendering_device_driver_vulkan.cpp](../drivers/vulkan/rendering_device_driver_vulkan.cpp),
  [rendering_device_driver_vulkan.h](../drivers/vulkan/rendering_device_driver_vulkan.h).

- **Первый диапазон записи в буфер экземпляров TLAS резервируется до следующей сборки** —
  [rendering_device.cpp](../servers/rendering/rendering_device.cpp).

- **RT/query SPIR-V обходит re-spirv, который не поддерживает эти инструкции** —
  [rendering_device_driver_vulkan.cpp](../drivers/vulkan/rendering_device_driver_vulkan.cpp).

- **Release-сборка не отклоняет любой индексный буфер при создании BLAS: `max_index` известен только с DEBUG_ENABLED** —
  [rendering_device.cpp](../servers/rendering/rendering_device.cpp).

- **Разбор сжатой поверхности без нормалей возвращает позиции: массив заполнялся и терялся** —
  [rendering_server.cpp](../servers/rendering/rendering_server.cpp).

- **TAA: исправлены обратная глубина и сдвиг `(-1, -1)` в `get_closest_pixel_velocity_3x3`, перепроекция по ближайшей глубине с точным 12-tap бикубиком через `texelFetch` после HDR-сжатия (убирает линейное HDR-раздутие и неоновое мерцание LED-лент при вращении и скролле), скруглённое отсечение 3×3/cross-5 в YCoCg, фазо-адаптивный blend на движущихся HDR-кромках, проверка открывшихся источников света по глубине, детектор открывшегося фона и анти-мерцание в покое** —
  [taa_resolve.glsl](../servers/rendering/renderer_rd/shaders/effects/taa_resolve.glsl),
  [taa.cpp](../servers/rendering/renderer_rd/effects/taa.cpp).

- **Glow: порог `glow_hdr_threshold` и лимит `glow_luminance_cap` в первом проходе применяются до гауссова размытия `9×9`, чтобы мелкие HDR-диоды LED-лент затухали плавно по дистанции, а не обрывались при разбавлении ядром размытия** —
  [copy.glsl](../servers/rendering/renderer_rd/shaders/effects/copy.glsl).
