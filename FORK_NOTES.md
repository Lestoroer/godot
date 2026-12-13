# Lestoroer Godot Fork — обслуживание и обновление движка

Краткая карта пользовательских отличий от upstream находится в `FORK_OVERVIEW.md`.
Перед любым изменением движка агент обязан прочитать этот файл, записать изменение
в инвентарь и связанные инструкции ниже, а при изменении доступных возможностей
или поведения также обновить `FORK_OVERVIEW.md`.

Личный форк Godot Engine. С 03.07.2026 в дереве есть **свои патчи** (см. «Инвентарь патчей»
внизу) — дерево `lestoroer/main` НЕ равно upstream, при апгрейде вместо read-tree-трюка (шаг 3)
нужен **честный merge** с разруливанием конфликтов по каждому патчу. Все патч-строки помечены
маркером `Fork(Lestoroer)` в комментариях — `grep -rn "Fork(Lestoroer)"` показывает весь дифф.
Этот файл — рабочая инструкция: вышел новый релиз → подтянуть его в форк. Писано так, чтобы
агент **без контекста** сделал это быстро и не наступил на грабли.

Инструкция — для **Windows** (основная машина). Где на **🍎 macOS** иначе — врезка `🍎 MACOS:`.
Сами git-шаги на обеих машинах идентичны; различается только сборка (шаги 5–6).

## Машины: пути и тулчейн

|                         | Windows (основная)                          | 🍎 macOS (MBP M1 Max)                      |
|-------------------------|---------------------------------------------|--------------------------------------------|
| Чекаут форка            | `D:\Godot\godot`                            | `~/godot`                                  |
| Вызов scons             | `python -m SCons …` ¹                           | `scons …` ²                                |
| Флаги сборки редактора  | `см. шаг 5 для редактора Voxel Underworld` | `platform=macos target=editor arch=arm64 vulkan=no -j10` |
| Бинарь редактора        | `bin\godot.windows.editor.x86_64.vu_shadow.exe` | `bin/godot.macos.editor.arm64`             |
| Объектный кеш           | `bin\obj\`                                  | `bin/obj/`                                 |

¹ **Windows** — проверь доступность SCons командой `python -m SCons --version`. Для сборки редактора Voxel Underworld используй команду из шага 5.

² **🍎 MACOS:** scons ставился `pip3 install --user scons` (Homebrew на маке НЕТ) → бинарь
`~/Library/Python/3.9/bin/scons`. Если `scons` уже в PATH — просто `scons`.

По умолчанию собираем **НЕ-dev** (правило Сергея: повседневные запуски — через не-dev сборку).
dev-сборка (асерты `DEV_ENABLED`, для отладки самого движка) — добавить `dev_build=yes`; тогда в
имени бинаря и объектников появляется `.dev`.

---

## ⚡ Обновить движок на новый релиз — по шагам

### 0. Найти точный релиз

База действующих сборок указана в разделе «Текущая база». Для обновления
выбери официальный тег релиза Godot и сверь его коммит. Ветка минора
меняется после выпуска. Перед слиянием проверь, что рабочая копия чистая.

### 1. Сохранить вершины веток

Создай отдельные теги для текущих `lestoroer/main` и `interior-star/main`.
Старые теги сохраняй.

### 2. Подготовить базу

Установи `<minor>-base` на проверенный коммит тега. В этой ветке хранятся
только исходники upstream.

### 3. Перенести общие патчи

В ветке `lestoroer/feat-*` от `lestoroer/main` выполни
`git merge --no-ff --no-commit <minor>-base`. Разреши конфликты по инвентарю
патчей. При смене минора проверь, что изменения прежней стабильной ветки
не вернули устаревший код поверх нового релиза.

### 4. Сверить отличия

Проверь `git diff --cached <minor>-base` по инвентарю и сравни с отличиями
от прежней базы. Сверь `version.py` с релизом и обнови «Текущую базу».
После проверок, одобрения и ревью влей ветку по разделу «Модель веток».

### 5. Пересобрать с чистыми объектниками

Не прерывай работающий редактор. При смене версии используй чистый каталог
`bin/obj`. Для Voxel Underworld на Windows запускай из репозитория игры
`python tools/vu_build_shadow_module.py`. Пути редактора и тестов заданы
в `config/development.json` игры. Для macOS см. таблицу выше.

### 6. Проверить версию

Запусти редактор из конфигурации игры с `--version`. Сверь версию, статус
`stable` и первые девять символов `git rev-parse HEAD`. Проверь загрузку проекта.
Для Interior Star после слияния следуй `docs/run/README.md` игры.

### (если деплоишь на Quest) Android-библиотека движка тоже устаревает
Движок в APK приходит НЕ из редактора, а из `godot-lib.template_release.aar` в gradle-шаблоне
проекта (`<проект>/android/build/libs/release/`) — после ЛЮБОГО форк-патча движка пересобрать,
иначе APK живёт без патчей. Симптомы: старая версия движка на шлеме; SCRIPT ERROR
о ненайденном методе форка на шлеме при живом десктопе (поймали 05.07.2026).
Рецепт (Windows, ~5 мин; NDK 29.0.14206865 через sdkmanager, cmdline-tools лежат как `11.0`):
```bash
cd /d/Godot/godot
ANDROID_HOME="C:/Users/Sergey/AppData/Local/Android/Sdk"   python -m SCons platform=android target=template_release arch=arm64 -j16
cd platform/android/java   # gradle сам дособерёт debug-вариант; scons.exe обязан быть в PATH
PATH="/c/Users/Sergey/AppData/Roaming/Python/Python310/Scripts:$PATH"   ANDROID_HOME="C:/Users/Sergey/AppData/Local/Android/Sdk" ./gradlew generateGodotTemplates
cp /d/Godot/godot/bin/godot-lib.template_release.aar <проект>/android/build/libs/release/
cp /d/Godot/godot/bin/godot-lib.template_debug.aar   <проект>/android/build/libs/debug/
```

---

## 🪤 Грабли: почему обязателен чистый ребилд
Версия зашита в `version.py` (поле `status`). При сборке она попадает в
`core/version_generated.gen.h`, который инклюдят ~45 файлов Godot (footer Project Manager, диалог
About, заголовок окна, `--version` и т.д.). **Баг SCons:** он не считает этот сгенерённый заголовок
зависимостью всех этих файлов, поэтому при инкрементальной сборке после смены `version.py` часть
`.obj` НЕ пересобирается. В итоге в один бинарь слинкованы и старые («rc»), и новые («stable»)
объектники: `--version` (свежий TU) пишет stable, а footer редактора (старый TU) — rc, и **ни
ребут, ни перезапуск не помогают** — версия зашита в .exe. Лечится только удалением объектников
(шаг 5). Поймали 19.06.2026 на 4.7-rc3 → stable, потеряли кучу времени.

## Репозитории / ремоуты
- `origin` → https://github.com/Lestoroer/godot.git — наш форк, пушим сюда.
- `upstream` → https://github.com/godotengine/godot.git — Godot, только fetch.
- `builds` → https://github.com/godotengine/godot-builds.git — только fetch; **репо-метаданные**,
  не исходник. В нём `releases/godot-<ver>.json`, поле `git_reference` = реальный коммит движка,
  из которого собран пре-релиз. Нужен только для пре-релизов (шаг 0).

## Модель веток
```
upstream/<minor>  ──►  origin/<minor>-base  ──►  origin/lestoroer/main  ──►  origin/interior-star/main
 (Godot, не трогаем)    (зеркало, ff-only)        (общие патчи, только мержи)  (Interior Star, только мержи)
                                                        ▲                          ▲
                                               lestoroer/feat-*, fix-*    interior-star/feat-*, fix-*
```
Каждая игра собирает движок из своей ветки:

| Игра | Ветка движка | Содержимое |
|---|---|---|
| Voxel Underworld | `lestoroer/main` | общие патчи из инвентаря ниже |
| Interior Star | `interior-star/main` | всё из `lestoroer/main` и патчи Interior Star, прежде всего Surface Cache GI; их карта — в `fork.md` этой ветки |

Interior Star на `lestoroer/main` не работает: её шейдеры требуют патчей своей ветки.

- `<minor>-base` (напр. `4.8-base`) — чистое зеркало исходника релиза. Напрямую не коммитить.
- `lestoroer/main` — интеграционная. Напрямую не коммитить — только `git merge --no-ff` из
  `lestoroer/feat-*`/`fix-*`. Не rebase, не force-push.
- Фича: ветка `lestoroer/feat-<имя>` от main → коммиты с префиксом `[Lestoroer]` →
  `git merge --no-ff` обратно в main.
- `interior-star/main` принимает `git merge --no-ff` из `lestoroer/main` и из
  `interior-star/feat-*`/`fix-*` (коммиты тоже с префиксом `[Lestoroer]`). Обратно в
  `lestoroer/main` она не вливается. Патч, нужный обеим играм, делают отдельной
  `lestoroer/feat-*` от `lestoroer/main` и проверяют на Voxel Underworld, включая Quest.
- Обновление upstream: шаги выше для `lestoroer/main`, затем `git merge --no-ff lestoroer/main`
  в `interior-star/main`, пересборка и проверки Surface Cache из игры (`game/features/lighting/subsystems/gi/`).

## Чего НЕ делать
- Не коммитить напрямую в `<minor>-base`, `lestoroer/main` и `interior-star/main`.
- Не rebase / не force-push `lestoroer/main`, `interior-star/main` и `*-base` (ломает feat-ветки и ff на origin).
- Не коммитить `bin/` (артефакты сборки).
- Не пропускать шаг 5 (чистый ребилд) при смене версии — иначе призрак старой версии в GUI.

## Текущая база
**`4.8-stable`** — официальный тег Godot, коммит `6b1d9928da`.

## Инвентарь патчей
Все строки патчей помечены `Fork(Lestoroer)` в комментарии — greppable. Формат: ветка | файлы | зачем.

Удалены 05.10.2026 как неиспользуемые: ни Voxel Underworld, ни Interior Star их не вызывали
(тени VU перешли на VSM с обычным `sampler2DArray` и R16G16, данные света — на RGBA16F):
доступ к depth-текстуре вьюпорта (`viewport_get_depth_texture_rd`), `sampler2DArrayShadow` в
языке шейдеров и Shader Globals, identity-swizzle D16, `usampler2D` в Shader Globals с форматом
`R32G32B32A32_UINT`. Откат — revert-коммиты ветки `lestoroer/chore-remove-unused-vu-patches`;
исходные ветки `lestoroer/feat-vu-shadows`, `lestoroer/fix-d16-swizzle`,
`lestoroer/feat-vu-uint-globals` сохранены — понадобятся снова, вливать их обратно merge'ем.

1. **offscreen Vulkan для агентных тестов на Windows** | `lestoroer/feat-offscreen-display` |
   `servers/display/display_server_offscreen.{h,cpp}`, `platform/windows/display_server_windows.cpp`,
   `main/main.cpp`, `servers/rendering/rendering_device.{h,cpp}`,
   `tests/servers/test_display_server_registration.cpp` | Опциональный CLI-режим `--offscreen`:
   настоящий Mobile/Forward Vulkan-рендер и чтение viewport/screenshot без игрового/видимого
   HWND, display surface, swapchain,
   taskbar/Alt-Tab, системного фокуса, захвата физической мыши, звукового устройства и XR.
   Основан на идее draft PR [godotengine/godot#94530](https://github.com/godotengine/godot/pull/94530),
   но реализован как компактный наследник
   `DisplayServerHeadless`; код устаревшего PoC не cherry-pick'ался. Windows-only, только Vulkan,
   только запуск проекта; editor/project manager, XR и OS-subwindows намеренно запрещены.
   Режим выбирается только явно через CLI и никогда не участвует в fallback. Конфликтующий
   живой audio driver или `--xr-mode on` приводит к явной ошибке, а не к тихому небезопасному
   запуску. Явный CLI-выбор также имеет приоритет над project feature `dedicated_server`, чтобы
   тот не подменял offscreen на headless после проверки инвариантов. При отсутствии surface
   `RenderingDevice` остаётся главным singleton-устройством (включая PSO cache и запрет local
   `submit/sync`), но использует `frame_count = 1`: режим проверяет корректность GPU-рендера и
   изображения, однако его frame timing нельзя сравнивать с оконным запуском или Quest.
   Windows IME и GPU-драйвер могут создавать собственные невидимые
   служебные HWND; они не являются окном Godot, не видны, не получают foreground и не входят в
   taskbar/Alt-Tab.

2. **renderer-integrated outline в Forward Mobile** | `lestoroer/feat-highlight-outline` |
   API и instance state: `rendering_server.{h,cpp}`, `rendering_server_default.h`,
   `rendering_method.h`, `renderer_scene_cull.{h,cpp}`, `renderer_geometry_instance.{h,cpp}`,
   `doc/classes/RenderingServer.xml`; Forward Mobile:
   `renderer_rd/forward_mobile/render_forward_mobile.{h,cpp}`,
   `scene_shader_forward_mobile.{h,cpp}`; composite:
   `renderer_rd/effects/tone_mapper.{h,cpp}`, `renderer_scene_render_rd.cpp`,
   `storage_rd/render_data_rd.h`, `shaders/effects/tonemap_mobile.glsl`; sky:
   `environment/sky.{h,cpp}` |
   `RenderingServer.instance_geometry_set_highlighted(instance, enabled)` проводит бинарный
   instance-флаг до Forward Mobile; парный read-only
   `instance_geometry_is_highlighted(instance)` возвращает сохранённое состояние
   `RendererSceneCull` без GPU readback. Только когда в видимом render list есть подсвеченная
   геометрия, Forward Mobile временно резервирует alpha уже существующего scene color под coverage:
   обычные opaque поверхности рисуются первыми и сохраняют alpha, highlighted opaque — последними
   и записывают её с обычным depth test. Поэтому закрытый непрозрачной геометрией объект не даёт
   x-ray-контура. Sky использует отдельное pipeline-state только с `write_a = false`.

   Для настоящей прозрачности сохраняется material RGB blend, а highlighted coverage объединяется
   отдельным alpha blend `src + dst * (1 - src)`. Материалы без depth test/write не помечаются:
   их экранное покрытие неоднозначно. Mobile tonemap читает coverage из alpha исходного color,
   четырьмя диагональными bilinear taps строит только внешний контур заданной ширины и применяет
   его после color conversion, до debanding. Отдельного `R8` attachment, resolve, descriptor binding
   и highlight shader family больше нет. Geometry не дублируется, draw calls и triangles не
   добавляются. При нуле видимых highlighted-instance сохраняются штатные alpha writes, subpass и
   pipeline states.

   Capability `rendering/renderer/highlight_outline/enabled` startup-only: `false` не создаёт
   новые pipeline states; `true` прогревает режимы preserve/write. Первый
   контракт — Forward Mobile, одна бинарная маска, общий depth-tested outline без x-ray и без
   разделения соприкасающихся подсвеченных объектов. Ширина —
   `rendering/renderer/highlight_outline/width` в пикселях; общий цвет — startup-настройка
   `rendering/renderer/highlight_outline/color`, передаваемая tonemap как push constant без
   отдельной текстуры.

   Alpha-mask намеренно отключается для transparent viewport/passthrough, reflection probes и
   background `KEEP`, `CANVAS`, `CAMERA_FEED`: там alpha принадлежит compositing-контракту либо
   не может быть надёжно очищена. В highlight-кадре shader, читающий alpha `SCREEN_TEXTURE`, увидит
   coverage mask; это зарезервированный внутренний канал, а не material alpha экрана.

   Проверка на Quest 3, release, clocks 4/4, одинаковый фиксированный кадр: один outline
   `6.206 ms` против `6.198 ms` baseline; 32 outline `5.643 ms` против `5.680 ms` baseline.
   Разница находится в шуме замера; draw calls одинаковы (`44`), primitives отличаются только
   штатным счётчиком стенда (`118840` против `118836`). Предыдущий вариант с отдельным R8 MRT
   стоил около `+1.70 ms GPU` на этом же стенде и полностью удалён.

3. **fast automated Android export** | `lestoroer/feat-fast-headless-android-export` |
   `platform/android/export/export_plugin.cpp`, `editor/editor_interface.{h,cpp}`,
   `doc/classes/EditorInterface.xml` | Android exporter сохраняет рядом с
   установленным build template время последней Gradle-сборки, build-каталог и набор
   export-плагинов. Новый headless editor восстанавливает это состояние и не принимает
   каждый CLI-export за первую сборку с обязательным `clean`. Настоящий первый export,
   смена build-каталога и изменения Android-плагинов по-прежнему требуют clean; удаление
   или переустановка build template удаляет и состояние. Имена export-плагинов
   сортируются перед сравнением: порядок их регистрации между процессами не считается
   изменением состава. Для APK готовый
   подписанный artifact копируется напрямую из `build/outputs/apk`; отдельный
   второй Gradle-процесс для `copyAndRenameBinary` остаётся fallback на случай
   изменения upstream layout. `EditorInterface.export_project()` даёт проектному
   editor-плагину узкий способ запустить export из прогретого процесса без
   автоматизации GUI.

4. **Dynamic viewport в RD из GDScript** | `lestoroer/feat-rd-draw-list-viewport` |
   `servers/rendering/rendering_device.cpp`, `doc/classes/RenderingDevice.xml` |
   Привязан существующий `draw_list_set_viewport(draw_list, rect)` для пакетного
   рисования независимых тайлов теней в одном render pass. Реализация viewport,
   драйверы и синхронизация не менялись. Scissor обновляется отдельно; clear и
   resolve остаются общими для framebuffer. Проверки качества и стоимости
   выполняются в проекте Voxel Underworld.

5. **CPU-отсечение MSAA2-треугольников для теней VU** | `lestoroer/feat-vu-shadow-experiments` |
   `core/core_bind.{h,cpp}`, `doc/classes/Geometry3D.xml` |
   `Geometry3D.filter_shadow_sample_coverage` принимает реальные FP32-позиции,
   индексы и байты MVP. Сохраняет порядок оставшихся индексов; неопределённые
   clip-пересечения не отсекает. Контракт ограничен 512px-тайлами в полосе
   до восьми тайлов и стандартными позициями MSAA2. Погрешность viewport
   учитывает абсолютную координату в полосе. Принят в main 05.10.2026 как явный
   API проекта: renderer его не вызывает, драйвер и GPU-синхронизация не меняются.
   Строгая граница fixed-function точности и выигрыш на устройствах — предмет
   проб проекта, их результаты в `vu-doc/technical/lighting.md`. Проверка при обновлении —
   `tests/light/shadows/auto/vu_test_shadow_sample_coverage.gd` проекта.

6. **Внешний модуль подачи теней Voxel Underworld** | проектный `custom_modules` |
   `voxel-underworld/game/lighting/native/vu_shadow_submit` |
   Класс `VuShadowSubmit` исполняет готовые проектные команды через публичный
   RenderingDevice на render thread. Порядок draw, барьеры, ресурсы и GPU-код
   не меняются; внутри движка патча renderer нет. Исходники и сборочная команда
   `tools/vu_build_shadow_module.py` принадлежат игровому репозиторию.
   Бинарник содержит класс только при сборке с этим внешним модулем; Android
   templates требуют того же `custom_modules`. Проект сохраняет GDScript-путь
   для бинарников без класса. При upstream-обновлении проверить сигнатуры RD
   и прогнать проектный `vu_test_native_shadow_submission.gd`.

### Чеклист апгрейда для RD-зависимостей проекта (вариант D теней)
Проектный RD-пасс (vu_shadow_system.gd) живёт на сыром RD API и порядке кадра — при каждом
мёрже upstream проверить:
1. Сигнатуры `draw_list_begin` (флаговый API, DrawFlags), `render_pipeline_create`,
   `draw_list_set_push_constant`, `texture_create_shared_from_slice` не поехали.
2. Порядок кадра сохранён: `call_on_render_thread` Callable исполняется в FIFO command_queue
   ДО `_draw` того же кадра (rendering_server_default: sync/draw).
3. Барьеры RD всё ещё автоматические (RenderingDeviceGraph; ручные barrier() — no-op).
4. `draw_list_set_viewport` по-прежнему привязан в ClassDB (патч №4 не потерялся в конфликте).

### Чеклист апгрейда offscreen-режима
1. `DisplayServer::register_create_function()` всё ещё оставляет headless последним;
   порядок на Windows после регистрации — native Windows, offscreen, затем headless.
2. Offscreen по-прежнему пропускается по имени в автоматическом fallback, а ошибка создания
   явно запрошенного offscreen не открывает native Windows server.
3. Dummy accessibility, Dummy audio и XR-off остаются обязательными инвариантами режима;
   выбор через project settings запрещён.
4. Базовый `RenderingContextDriverVulkan` остаётся конкретным и пригодным для initialize без
   platform surface (контрольный upstream-путь — `DisplayServer::is_rendering_device_supported`).
5. Offscreen вызывает `RenderingDevice::initialize(context, INVALID_WINDOW_ID, true)`, чтобы
   только его windowless singleton сохранял main-instance инварианты; общий RD-support probe и
   local device при `INVALID_WINDOW_ID` должны оставаться не-main.
6. `screen_prepare_for_drawing()` тихо возвращает ошибку только для главного windowless RD;
   отсутствие swapchain у обычного оконного RD должно оставаться громкой ошибкой. Оба
   compositor caller'а должны продолжать трактовать non-OK как «не презентовать».
7. При новых методах `DisplayServerHeadless` перепроверить virtual window size, screen list,
   `can_any_window_draw`, mouse-mode state и запрет subwindows в offscreen-наследнике.
8. PR #94530 остаётся историческим источником требований, а не кодом для повторного merge.
