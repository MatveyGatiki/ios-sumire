# Metal на Xperia Z5 Dual и OnePlus 2: что на самом деле сравнили

2026-12-11. Сравнение нашего `metal=2` с портом на том же MSM8994/Adreno 430
(`Veerhooda/iOS`, коммит `62715dd181ca`) и вывод о том, где искать стоп.

## Результат A/B на телефоне (2026-12-11, после этого документа)

Один образ, одно ядро, одна и та же загрузка—менялся только `metal`:

| | `metal=2` (`sumire-v17-metal-bt.img`) | `metal=0` (`sumire-v17-metal0.img`) |
| --- | --- | --- |
| `presents` к 13-й минуте | 278, дальше встал | 1579, линейно |
| `missing sublayer` / `missing mask layer` | 176 | **0** |
| SpringBoard | жив | жив |
| Экран | обои, «Searching», батарея, клавиатура без поля ввода | **интерфейс целиком** |

То есть на CPU-пути UI полностью работает, а Metal-путь ломает дерево слоёв:
backboardd трижды за прогон сообщает `CoreAnimation: missing sublayer` и
`missing mask layer 0x0`, и на панель доезжает только то, что не идёт через эти
слои. Это не проблема скаутаута: `panel_nz` растёт с 33 до 1984 в обоих прогонах.

Отсюда два вывода, которые важнее всего дальнейшего:
1. Умолчание `metal=2`, введённое ранее в v17, **неверно**—его надо вернуть в 0.
2. Искать надо в плагине `OP2Metal` (обработка слоёв/сюрфейсов), а не в
   доставке кадров и не в ядерном скаутауте.

### `metal=1` и `metal=2`—это разные вещи

Разбор `OP2Framebuffer.cpp` после A/B показал, что аргумент читают **два разных
места**, и порог у них разный:

```
op2_gpu_renders():  cached = (metal_level >= 2);   // кадр рендерит GPU, скан CPU
start():            if (metal > 0) { ...AGXAccelerator + OP2Metal... }  // публикация ускорителя
```

То есть:
- `metal=0`—ускорителя нет, CoreAnimation рисует своим CPU-растеризатором (это
  подтверждено фразой ядра `metal disabled; using native CPU software rasterization`);
- `metal=1`—ускоритель опубликован, плагин `OP2Metal` грузится, но кадр в панель
  кладёт CPU;
- `metal=2`—то же плюс рендер кадра на GPU.

Значит прошедший A/B `2 против 0` менял сразу два фактора. Разделяет их
`metal=1`: если поломка слоёв останется—виноват опубликованный ускоритель и
userspace-плагин; если исчезнет—виноват ядерный путь рендера кадра (`gemNew`,
`dc civac` вычистка кэша, readback в `present`), а не CA.

### Почему теряются слои: уровень `metal` решает, кому давать устройство (2026-12-11)

Причина не в ABI и не в поверхности, а в политике уровней, записанной в самом
`OP2Metal.m` (`levelPolicy`, строки ~3013):

```
metal=0: disabled
metal=1: metal_test only
metal=2: the compositor (backboardd) on the GPU, plus the test tools; SpringBoard and apps see no Metal
         device and draw with the CPU as on a CPU boot (G5b round 12: with Metal in SpringBoard too,
         pages did not snap and no app launched, while CPU boots launch Settings; this is the A/B,
         and the shape the other ports run in)
metal=3: every process (SpringBoard and apps too)
```

То, что мы видим на телефоне, совпадает с этой записью дословно. При `metal=2`
плагин есть **только у `backboardd`** (в логе `M backboardd: Class
OP2MetalDevice registered`, у `SpringBoard`—только `matching1 AGXAccelerator ->
AGXAccelerator` без `open`). Клиент вроде SpringBoard кодирует дерево слоёв без
Metal, композитор декодирует его уже с Metal-устройством—и размеры объектов не
сходятся: `Failed to re-create data_size, encoded: 29312, calculated: 31195`,
вслед за ним `missing mask layer 0x0` и отброшенный хвост дерева.

Это же объясняет, почему при `metal=1` ошибок нет: плагин не загружается ни у
кого, обе стороны на CPU, договариваться не о чем. И объясняет, почему ошибки
не зависели ни от бандла, ни от правки строки поверхности—они не про объекты, а
про разные представления у двух процессов.

Эталонный порт это уже проходил (их `docs/GPU-PLAN.md`, G5b): при `metal=3`
домашний экран рисуется с правильными иконками и цветами, но страницы не
перелистываются и приложения не запускаются; при `metal=2` запускаются
настройки, но «SpringBoard's own layers are missing / text in black boxes».
Они остались на `metal=2`.

Собран `outputs/sumire-v24-metal3.img` (SHA-256 `02d69df0…`, ядро
`75ee3bdd…` с правкой строки, `metal=3`). На телефоне не проверялся.

### Маска 648×648: версия проверена и отпала (2026-12-11)

С новым бандлом (`sumire-v22-metal2-run1.txt`) ошибок стало 4 вместо 47, и
каждая стояла ровно за отказом создания поверхности-маски:

```
OP2 SURF: SpringBoard create id 0 648x648 fmt 0x34323066 bpe 4 bpr 656 planes 0 size 0 keys 7 -> 0xe00002c2
|backboardd| Failed to re-create data_size, encoded: 29312,calculated: 31195
|backboardd| CoreAnimation: missing mask layer 0x0
|backboardd| CoreAnimation: serialization error from context 1084d2e1
```

`0xe00002c2`—`kIOReturnBadArgument` из `op2_surface_layout`
(`iokit/Kernel/arm/OP2Surface.cpp`): `IOSurfaceBytesPerElement` по умолчанию
равен 4, поэтому для строки 656 при ширине 648 проверка требовала 2592 байта и
поверхность отвергалась, хотя CA передаёт только `IOSurfaceBytesPerRow`.

Правка (доверять явной строке и выводить `bytesPerElement` из неё) собрана в
ядро `75ee3bdd…` и проверена на телефоне
(`outputs/sumire-v23-bprfix-run1.txt`). Поверхность теперь создаётся:

```
OP2 SURF: SpringBoard create id 3 648x648 fmt 0x34323066 bpe 1 bpr 656 planes 2 size 655360 keys 7 -> 0x0
```

**Но ошибка осталась точно такой же**—те же `29312` против `31195`, те же
`4544/5984`, `9792/11678`, `24992/29892`; `serialization error` 8 за прогон,
`missing mask layer 0x0` тоже 8, а `missing sublayer` стало даже больше (363
против 1). Значит отказ поверхности был **следствием того же сбоя, а не его
причиной**, и корреляция «отказ → потеря слоёв» оказалась совпадением по
времени, а не причиной.

Что ещё установлено в этом прогоне:

- плагин загружает **только `backboardd`**; `SpringBoard` находит
  `AGXAccelerator`, но user client не открывает и устройства не создаёт. То есть
  кодирует дерево одна сторона без Metal, а декодирует другая—с Metal;
- ни одного `unimpl` за прогон нет: необработанных селекторов у новых классов
  нет, дело не в недостающем методе;
- панель при этом получает кадры (`panel_nz` 1984, `presents` растёт).

Правка строки оставлена: она соответствует поведению Apple и безвредна сама по
себе, но причиной потери слоёв не является. Снимок до правки—
`/tmp/OP2Surface.before-bpr.cpp` на ВМ.

### Результат `metal=1` на телефоне (2026-12-11)

Образ `outputs/sumire-v19-metal1.img` (SHA-256 `48ee04b5…`) загружен, лог—
`outputs/sumire-v19-metal1-run1.txt` (720 594 байта, ~7 минут после
`Early boot complete`):

| маркер | `metal=0` | **`metal=1`** | `metal=2` |
| --- | --- | --- | --- |
| `boot-args` | `metal=0` | `metal=1` | `metal=2` |
| кадров отдано | 10800+ | **63**, и только с 8-й минуты | 278 |
| `OP2MetalDevice` / плагин | — | **не загрузился** (0) | загружен |
| `serialization error` | 0 | **0** | 47 |
| `missing sublayer` | 0 | **0** | 134 |
| `panel_nz` | до 1984 | **33 первые 7 минут, затем 1984** | 33 → 1984 |

Место отказа видно дословно:

```
OP2 GPU: new user client connected (task=0xfffffff083096890 type=0x1)
IOK backboardd: open AGXAccelerator type 1 -> 0x0
OP2 GPU Client: unhandled selector 0x7
OP2 GPU Client: unhandled selector 0x2
OP2 GPU HELD: client exit: 0 buffers (0 bytes) held, 0 reports so far
IOK SpringBoard: matching … AGXAccelerator -> AGXAccelerator   (без open)
```

`backboardd` открывает user client ускорителя, получает отказ на селекторах
`0x2` и `0x7`, закрывает клиент. Плагин `OP2Metal` после этого так и не
загружается (ноль `OP2MetalDevice`), ошибок CoreAnimation нет. Селектора не из
нашего DRM-диапазона (`0x40…0x7f`, см. `iokit/Kernel/arm/OP2GPU.h`): это
нативный ABI `AGXAccelerator`.

**Что это доказывает.** Поломка слоёв наступает **только когда плагин реально
работает**. При `metal=1` ускоритель опубликован, `op2_gpu_renders()` возвращает
false, `gemNew`/`dc civac`/readback не участвуют, плагин не грузится—и экран,
пусть с семиминутным простоем, в итоге показывает интерфейс, а `serialization
error` ноль. При `metal=2` плагин грузится и рисует—и появляются 47 ошибок
десериализации. Значит версия «виноват ядерный путь скаутаута» **отпадает**, а
искать надо в том, как `OP2Metal` описывает CA свои текстуры и устройства.

Отдельный, нерешённый вопрос: почему при `metal=1` первые 7 минут нет кадров, а
потом темп ≈1 кадр/с. На рабочем `metal=0` кадры идут с первой секунды.

Дальше по плагину—две конкретные зацепки:
1. `MTLCommandBuffer does not implement fragmentRenderCommandEncoderWithDescriptor:`
   — такого метода нет ни в исходниках `OP2Metal`, ни в бандле. Надо понять, кто
   его зовёт и не поэтому ли часть проходов теряется.
2. Расхождение `encoded < calculated` относится к объектам дерева, у которых с
   приходом Metal меняется представление (изображение против сюрфейса). Проверять
   надо поля, которые плагин отдаёт CA: `width/height/pixelFormat` текстуры и
   дескриптор, с которым её просили.

### Результат `metal=3` на телефоне (2026-12-11)—предсказание подтвердилось

Образ `outputs/sumire-v24-metal3.img` (SHA-256 `02d69df0…`, ядро `75ee3bdd…`,
`metal=3`), живой лог `outputs/sumire-v24-metal3-run1.txt`:

| маркер | `metal=2` | **`metal=3`** |
| --- | --- | --- |
| `OP2MetalDevice` в `SpringBoard` | нет (только `matching1`) | **загружен, рисует** |
| `OP2MetalDevice` в `backboardd` | загружен | загружен |
| `serialization error` | 47 | **0** |
| `Failed to re-create data_size` | 40 | **0** |
| `missing sublayer` / `missing mask layer 0x0` | 134 / 42 | **0 / 0** |
| кадры на панели | 278, затем пауза под SwapEnd | **с 9-й минуты: `presents` 4→107→177→571 по минутам** |
| `panel_nz` | 33 → 1984 | **1964–1984** |
| падения `SpringBoard`/`backboardd` | — | **нет** (15 `PROC_EXIT_CRASH`—`launchd`, `logd`, `itunescloudd`) |

Плагин впервые работает сразу в двух процессах:
`M SpringBoard: Initialized OP2MetalDevice …`, загрузка кэша shader'ов
freedreno, `P5 ok 87ms …` и `S 1 commits, 5 draws (0 failed, 0 skipped), GPU
0.5 ms`; у `backboardd`—450 строк: пайплайны, чтение текстур (`R 93x93 … corner
00000000 centre 04030410`), blit'ы (`X f0 … gpu P269`). Клиент и композитор
теперь говорят на одном ABI—поэтому ни одного сообщения о несовпадении
`encoded/calculated` нет.

Побочный дефект этого прогона—8 кадров с меткой `HALF-BLACK?` из ~180
(`top_nz` 1…518 при `bottom_nz=0`): верх поверхности отрисован, низ ещё нули,
то есть скаутаут иногда берёт недорисованный кадр. Часть из них (`top_nz~1`)—
это, похоже, штатные пустые кадры перехода блокировки, а не разрыв.

Вывод: **уровень 3 убирает потерю слоёв полностью**; цена—первый кадр
появляется на 9-й минуте (компиляция шейдеров и первый проход) и редкие
полукадра. Остаётся проверить на панели взаимодействие: у эталонного порта при
`metal=3` картинка правильная, но страницы не перелистываются и приложения не
запускаются.

### Откуда берётся `metal`: не из ядра

Первая попытка поставить `metal = 1` дала ровно `metal=2` в загрузке. Причина в
`image/build-sumire-image.ps1`: строка `$Cmdline` по умолчанию оканчивалась
`… op2fb_keepon=0 metal=2 stouch=2`, и она целиком уезжает в `/chosen/boot-args`
ADT. Ядро только читает `PE_parse_boot_argn`, поэтому **умолчание в
`OP2Framebuffer.cpp` при загрузке через этот скрипт не работает вовсе**—аргумент
всегда есть. Лог это подтвердил дословно:

```
boot-args = debug=324 … op2fb_keepon=0 metal=2 stouch=2
```

Следствия, которые надо помнить:
- `sumire-v18-metal0.img` собран этим же скриптом, то есть он **не** `metal=0`,
  несмотря на правку ядра и имя файла; грузить его как «CPU-путь по умолчанию»
  нельзя.
- Умолчание в скрипте исправлено на `metal=0`, но управлять режимом надо
  аргументом `-Cmdline`.

Собран заново `outputs/sumire-v19-metal1.img` (12963840 байт, SHA-256
`48ee04b5…`, ядро `db3abd6a…`, в образе ровно одна строка `metal=1 stouch=2`).
Предыдущий файл с тем же именем (SHA-256 `8f13a06b…`) содержал `metal=2` из-за
этой ошибки; его прогон сохранён как `outputs/sumire-v19-metal2-buildbug-run1.txt`
(2 минуты, UI не успел подняться, `presents=0`—для выводов не годится).

### Почему пропадают слои: что говорит лог

`metal=2` лог, 04:08:15 (первое срабатывание, дальше 39 повторов):

```
|backboardd| .../SpringBoard (48) : Failed to re-create data_size, encoded: 29312,calculated: 31195
|backboardd| CoreAnimation: missing mask layer 0x0
|backboardd| CoreAnimation: serialization error from context 7c086069
|backboardd| CoreAnimation: missing sublayer 0x105608770
```

Счётчики по двум прогонам (grep по тем же файлам):

| маркер | `metal=2` | `metal=0` |
| --- | --- | --- |
| `Failed to re-create data_size` | 40 | **0** |
| `serialization error from context` | 47 | **0** |
| `missing sublayer` | 134 | **0** |
| `missing mask layer` | 42 | **0** |
| `doesn't have the proper data alignment` | 1 | 0 |
| `OP2 SURF: … create` | 19 (1 отказ `0xe00002c2`) | 38 (0 отказов) |

Размер в сообщении всегда один и тот же для одного и того же дерева
(`29312/31195`, `64448/66318`, `32896/35338` повторяются слово в слово), и
всегда `encoded < calculated`: при кодировании объект занял меньше байт, чем
ожидает декодер, поэтому хвост дерева отбрасывается, а `backboardd` запрашивает
слой, которого в пакете нет (`missing sublayer`), с указателем `0x0` у маски.

Это **не** отказ создания сюрфейса: отказ ровно один из 19
(`648x648 fmt 0x34323066 bpr 656 -> 0xe00002c2`, `kIOReturnBadArgument`), и он
не повторяется для тех же размеров. Одна жалоба CA на выравнивание
(`IOSurface 0x2 [102 x 144] Expected 64 base address and 64 row byte alignment`)
тоже однократная—но обе относятся к тем же путям, где CA ждёт от ускорителя
`IOSurface` с 64-байтовым выравниванием базы и `rowBytes`.

Следствие для работы: расследовать надо не «сериализацию CA» как таковую, а то,
что делает с деревом опубликованный ускоритель. Эксперимент `metal=1` отделит
плагин от ядерного рендера кадра и сузит поиск втрое.

## Что у нас в v16

`OP2MetalDevice` регистрируется, пайплайны создаются, `present` ≈142 мс, за
первые 15 окон—ноль кадров при 269 событиях тача, четыре зависания GPU
восстановлены (`ready=1 fence-mode=1 hangs=4`). Ожидание локализовано до
«перед SwapEnd», стеков композитора нет.

Почему стеков нет—видно в `sumire-stall-v16.patch`: он снимает **ядерные**
стеки процессов через `proc_iterate`, а поток композитора в этот момент стоит в
userspace (в `mach_msg`/`semaphore_wait`), поэтому ядерный стек пуст по смыслу:
он показывает ожидание, но не то, кто и на чём ждёт.

## Что на самом деле у OnePlus 2

Их `docs/GPU-PLAN.md` (2026-11-11) говорит прямо:

> Userland `OP2Metal.bundle`: a Metal *shell*. Device/queue/texture objects
> exist, nothing is drawn. With metal=2, CA routes to it and frames come out
> blank, hence metal=0 today.

То есть **у них Metal тоже не рисует**, и они сидят на `metal=0`. Их
`milestone-16` («SpringBoard Metal accelerated, 100% verified») подтверждает
только то, что `backboardd` и `SpringBoard` прожили 600 секунд без падений;
кадров там нет, а в «next steps» первым пунктом стоит композиция Retina-слоя.
Считать их `metal=3` решением нашего стопа нельзя.

Что из их работы у нас уже есть (проверено по дереву):

| Их исправление | У нас |
| --- | --- |
| `ns_returns_retained` на фабриках | есть, 23 вхождения |
| `IOGLESBundleName`/`IOGLESMetalBundleName` = `AGXGLDriver` | есть, `OP2Framebuffer.cpp:946` |
| `metal` по умолчанию 2, чтобы обрезка boot-args не отключала GPU | пробовали в v17, A/B отверг; режим задаётся `-Cmdline` в сборщике образа |
| boot-args короче 256 байт | 250 байт, запас 6 |

Их ловушка с `BOOT_LINE_LENGTH` (256) важна и для нас, но у нас она решена иначе:
строка `boot-args` живёт в ADT (`/chosen/boot-args`) и длины не ограничена, а
Android-cmdline длиной 250 байт—это отдельное поле заголовка boot.img.

Правку умолчания в ядре (`sumire-metal-default-v17.patch`, затем
`…default0-v17b.patch`) можно считать безвредной, но **бесполезной**: при
загрузке через `build-sumire-image.ps1` аргумент `metal` есть всегда, и ядро
его только читает. Фактическое состояние ядра—`metal = 0` в `start()` и
`metal_level >= 2` в `op2_gpu_renders()` (ядро `b24b92a4…`), снимки
`kernel/snapshots/OP2Framebuffer.metal-default0.cpp` и `…-default1.cpp`.

## Куда смотреть вместо этого

Единственный документированный путь к настоящим кадрам на этом семействе—тот,
что описан у них же в `GPU-PLAN.md`: AIR → NIR → ir3 из hakios
(`oosexgang/hakios-xnu-kernel`, MIT) под Adreno 6xx. У них же отмечено, что и
там CoreAnimation через него ещё не рисует. Для Adreno 430 нужен ir3 под
`0x04030002` и пакеты PM4 type-3 (fd4), а не type-4/7.

Практический вывод: следующий шаг—не перенимать чужой драйвер, а выяснить, на
чём именно стоит наш поток композитора. Это дешевле, чем переносить Mesa-путь
целиком: если стоп в нашем плагине (`M.wait`), правка будет в нём; если в CA
над ним—никакой чужой `metal=N` не поможет, пока не начнут приходить кадры в
IOSurface.

## Патч v17: свой стек вместо ядерного

`kernel/patches/sumire-wait-backtrace-v17.patch` добавляет в `OP2Metal.m`
снятие **userspace**-стека в момент медленного `commit+wait`:
при `ms > 50` вызывается `backtrace()`, в лог уходят `V17 bt begin commit=…
ms=… n=…` и до 24 кадров `V17 bt i <pc>`, не чаще раза в 2 с.

Проверено: исходник собран чистым clang 10 (`~/clt10/.../clang`, SDK
iPhoneOS12.2, `-target arm64-apple-ios12.0`) в 132 136-байтный бинарник—ошибок
и предупреждений нет. На VM исходник применён, копия до патча—`OP2Metal.m.v16`.

Оговорка, которая важнее самого патча: `backtrace()` может выделять память, а
вызывается он под `gPassLock`. Если после этой строки появится зависание,
сначала подозревать сам сэмплер, а не GPU. Кадры адресные—их надо
символизировать по dyld-кешу 16H81; в репозитории для этого есть
`tools/lldb/` и `sumire-stack-symbols.rb` на VM.

## Что мерить в следующем прогоне

1. Есть ли `V17 bt` в логе и на каком кадре кончается стек (наш плагин или CA
   выше).
2. Совпадает ли число `V17 bt begin` с числом окон без кадров; если да—стоп
   детерминированный, а не гонка.
3. Растёт ли `op2_fb_present_count` в ядре в те же секунды. Если растёт, а
   панель пустая—проблема не в ожидании, а в скаутауте IOSurface.
