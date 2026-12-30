# Создание кешированных шейдеров по запросу

- **Отложенное создание вариантов на GPU с сохранением ранее выданных RID, чтением байткода с диска по смещению и освобождением `variant_data` после компиляции и материализации** —
  [shader_rd.cpp](../servers/rendering/renderer_rd/shader_rd.cpp),
  [shader_rd.h](../servers/rendering/renderer_rd/shader_rd.h).
