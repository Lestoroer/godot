# Ray query и расширения BLAS

- **Чтение позиций треугольников из BLAS через Vulkan ray query** —
  [rendering_device_driver_vulkan.cpp](../drivers/vulkan/rendering_device_driver_vulkan.cpp),
  [rendering_device_driver_vulkan.h](../drivers/vulkan/rendering_device_driver_vulkan.h),
  [rendering_device_commons.h](../servers/rendering/rendering_device_commons.h).

- **TLAS для ray query без shader binding table** —
  [rendering_device.cpp](../servers/rendering/rendering_device.cpp),
  [RDAccelerationStructureInstance.xml](../doc/classes/RDAccelerationStructureInstance.xml).

- **Зависимости и барьеры BLAS/TLAS для ray query, включая обход ошибки NVIDIA 610.88** —
  [rendering_device.cpp](../servers/rendering/rendering_device.cpp),
  [rendering_device.h](../servers/rendering/rendering_device.h),
  [rendering_device_graph.cpp](../servers/rendering/rendering_device_graph.cpp),
  [rendering_device_commons.h](../servers/rendering/rendering_device_commons.h),
  [rendering_device_driver_vulkan.cpp](../drivers/vulkan/rendering_device_driver_vulkan.cpp).

- **Освобождение памяти сборки BLAS через `keep_build_memory` и общий переиспользуемый scratch-буфер** —
  [rendering_device.cpp](../servers/rendering/rendering_device.cpp),
  [rendering_device.h](../servers/rendering/rendering_device.h),
  [RenderingDevice.xml](../doc/classes/RenderingDevice.xml).

- **Инкрементальное обновление (refit) BLAS и TLAS через флаг `update` и zero-copy вершинные буферы (`blas_build_with_vertex_buffers`)** —
  [rendering_device.cpp](../servers/rendering/rendering_device.cpp),
  [rendering_device.h](../servers/rendering/rendering_device.h),
  [rendering_device_graph.cpp](../servers/rendering/rendering_device_graph.cpp),
  [rendering_device_graph.h](../servers/rendering/rendering_device_graph.h),
  [rendering_device_driver.h](../servers/rendering/rendering_device_driver.h),
  [rendering_device_driver_vulkan.cpp](../drivers/vulkan/rendering_device_driver_vulkan.cpp),
  [rendering_device_driver_vulkan.h](../drivers/vulkan/rendering_device_driver_vulkan.h),
  [rendering_device_driver_d3d12.cpp](../drivers/d3d12/rendering_device_driver_d3d12.cpp),
  [rendering_device_driver_d3d12.h](../drivers/d3d12/rendering_device_driver_d3d12.h),
  [rendering_device_driver_metal.cpp](../drivers/metal/rendering_device_driver_metal.cpp),
  [rendering_device_driver_metal.h](../drivers/metal/rendering_device_driver_metal.h).

Общие исправления существующего RT — [fixes](fixes.md).

- **Проверка входных буферов BLAS при создании и замене геометрии** —
  [rendering_device.cpp](../servers/rendering/rendering_device.cpp),
  [rendering_device.h](../servers/rendering/rendering_device.h),
  [rendering_device_driver_vulkan.cpp](../drivers/vulkan/rendering_device_driver_vulkan.cpp),
  [rendering_device_driver_vulkan.h](../drivers/vulkan/rendering_device_driver_vulkan.h).
