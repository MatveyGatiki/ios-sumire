# План порта — 2026-12-11

Составлен по фактическому состоянию дерева и логов, не по общим рецептам. Всё,
что названо «подтверждено», есть в `STATE.md` с журналом; остальное — версия.

## 1. Где порт на самом деле

Подтверждено прогоном v16 (COM5, 2026-12-11 09:24–09:43 MSK):

| Подсистема | Что видно |
| --- | --- |
| Загрузка | iOS 12.5.7 (16H81), launchd → backboardd → SpringBoard; временно, `fastboot boot` shim-образа |
| Экран | AppleCLCD 1080×1920 stride 4352; WindowServer 1242×2208 scale 3, IOSurface bpr 5120 |
| Локскрин и домашний экран | подтверждены на панели, CPU-путь |
| Тач | ClearPad RMI4, F01/F12, `matches_android=1`, работает после сна |
| Кнопки | power/vol через GPIO2/GPIO3 доходят до backboardd |
| Камера, батарея, eMMC | подтверждены счётчиками в логе |
| USB | CDC-ECM, консоль ядра на COM5 |
| CPU | 4 ядра, AP через SCM-фолбэк (PSCI на этой прошивке отвечает 0xffffffff) |

Открыто: Metal-путь (главное), SIGTRAP обоев, `securityd`, звук, нет Wi-Fi,
Bluetooth, модема и акселерометра.

## 2. Что мешает работе прямо сейчас

1. **Дерево сборки живёт на `reims-ctl`, а не здесь.** Авторитетное дерево —
   `~/xnu-work` на локальной macOS-виртуалке QEMU. Сборка идёт
   из `xnu-diagnostic`: `mach.development.sumire` от 2026-12-10 13:02. В `xnu`
   лежат драйверы `OP2*` (`iokit/Kernel/arm/`) и конфиг
   `config/MASTER.arm64.sumire`; там же собранное ядро от 2026-12-02.
   Инструменты — шим `~/bin/xcrun-sumire` поверх `~/clt10` (Apple LLVM 10.0.1);
   `git` в PATH виртуалки не поднят, а `~/bin/clang` сломан (см. шаг 0).
   В WSL дерева нет (там только `xnu-spike` с xnu-6153). Отсюда правило:
   правки и сборка — по SSH на VM, репозиторий здесь — снимок.
2. **Трекер устарел.** Страница `xperia-z5-dual` с 2026-12-02 пишет «blocked on
   an output channel», хотя вывод, тач, камера и eMMC уже работают. Она
   описывает состояние до shim.
3. **Публичный репозиторий расходится с локальным.** `origin/main`
   (`MatveyGatiki/ios-sumire`, 4f48dae, 2026-12-02) — ранний этап; локальный
   `sumire-port` — консолидированный снимок от 2026-12-11, истории не общие
   (origin впереди на 37 коммитов, локально 2 своих). Ни один публичный
   источник не показывает текущее состояние, а трекеру нужен публичный
   `--source`.
4. **`gh` не установлен** — вход в трекер (`login` через gist) недоступен.
5. **Телефон не подключён.** `adb devices` пуст; fastboot не проверялся.

## 3. Референсы

Полный список с коммитами и лицензиями — `REFS.md`. Коротко:

- **Veerhooda/iOS @62715dd + Veerhooda/xnu @msm8994 1f88017** — тот же MSM8994
  и тот же Adreno 430, свежие коммиты 2026-12-06. Единственный порт в трекере,
  где записан native-metal на Adreno 430: CoreAnimation → OP2Metal (`metal=3`)
  → op2mtl (Mesa fd4, AIR → NIR → ir3) → OP2GPU → Adreno 430. Наш порт —
  прямой потомок этого рецепта, наш `metal=2` отстаёт от их `metal=3`.
- **dipa-studio/ios-sweet @45263b (MIT)** — база shim-загрузки, по которой
  собран текущий путь.
- **oosexgang/hakios-xnu-kernel @81aa0e7** — альтернативный путь (UEFI через
  `fastboot boot`). Для нас не нужен: shim уже работает; полезен для сверки
  загрузчика.
- **akshaynexus/OneiOS @5aaad3c (MIT)** — крейты `oneios-tool`, кодировщик
  AppleVideoToolboxParavirtualizationDriver поверх MediaCodec (белые виджеты),
  монтируемая обработка логов.
- **akshaynexus/iOSPlus10 @146e889** — `op10tool` (`img2simg`, `bootlog`,
  `ctl` на UDP 5141) и патчи bootlog/panic: 0367-negroni-bootlog,
  0360-negroni-panic-usb, `scripts/debug/usblog.sh`, `docs/usb-network.md`.

Трекер: `porting --codename sumire` и `porting --component Adreno430` —
пусто, записей UniXNU по этому телефону и GPU нет. `references --area metal`
не отдаёт ни одного телефона с рабочей областью `metal`.

## 4. Базовый проект

Остаёмся на собственном `ios-sumire` (линия ios-sweet/OP2). В трекере линия:
`fork-of dipa-studio/ios-sweet`, `ported-from Veerhooda/iOS`. Менять базу
незачем: загрузка, экран, тач и eMMC уже работают, смена базы уничтожит
подтверждённое.

## 5. Порядок работ

### Шаг 0 — подключить машину сборки
Дерево на `reims-ctl` найдено и живое. Собирается не из `xnu`, а из
`~/xnu-work/xnu-diagnostic`: последний `mach.development.sumire` — 2026-12-10
13:02 (11.1 МБ), рядом логи `build-*.log`. Скрипты вида
`build-sumire-home-press-count.sh` берут SDK iPhoneOS и MacOSX10.14 из
Xcode.app, а компилятор — через шим `~/bin/xcrun-sumire`, который отдаёт
`~/clt10/root/.../clang` (Apple LLVM 10.0.1). Так сборка воспроизводима.
Важная деталь: удобный `~/bin/clang` сейчас **сломан** — он идёт в
`/usr/bin/clang` → `xcrun` → `xcodebuild`, а тот падает с `Bus error: 10`
(в VM, похоже, не переживает вызов). Для сборки это не мешает, но вручную
компилятор вызывать только полным путём или через `xcrun-sumire`.

Задача шага — воспроизводимость: пересобрать ядро по SSH и сверить символы с
символизацией v16. Пока это не сделано, дерево остаётся единственной копией,
а VM — единственным местом, где что-то собирается.
Риск: `git` в PATH VM не поднят, история правок дерева не проверяется;
проверять изменения по снимкам `kernel/snapshots/`, которые лежат здесь.

**Результат 2026-12-11: сборка воспроизведена.** Первый запуск ничего не
пересобрал — `make` вернул тот же `mach.development.sumire` (`6e13895c…`),
потому что дерево уже собрано. После `touch OP2GPU.cpp` ядро собралось за
75 с: новый `mach.development.sumire` — `1c20bc72…`, размер тот же
(11 154 752 байта), символы совпали с базовым полностью — 33 088 имён, ноль
различий, 550 из них `OP2*`/`AppleCLCD`/`sumire`. Отличается только
встроенная метка сборки (`Darwin Kernel Version 18.7.0`; 11 декабря 00:41
против 10 декабря 13:01). То есть исходники → то же ядро, а не «что-то
собралось».

Операционная деталь: `nm`, `otool`, `strings` и `clang` в `/usr/bin` — заглушки
через сломанный `xcrun`. Работать полными путями из
`/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/`
или через `~/bin/xcrun-sumire`.

### Шаг 1 — один канал отладки
Один CLI в репозитории (имя — `sumire-tool`), обёртка, без переписывания:
`boot-log` (снять и раскодировать лог последней загрузки), `panic` (последняя
паника + символизация), `log --follow` (живой лог COM5 через CDC-ECM),
`ctl` (команды по UDP 5141), `phone` (разложить образы, проверить, что на
телефоне). Внутри — вызовы `op10tool` и `oneios-tool` как зависимостей Cargo
(`cargo install --git`), плюс `oneios-sym`/`oneios-ksym` для символизации.
Перенести в первый образ патчи 0367 (bootlog на userdata — переживает
потерю USB) и 0360 (USB после паники). Наш путь — native boot, значит
работает USB-ветка (UDP 5140), а не adb-ветка OneiOS.
Критерий: загрузка, которая падает, оставляет читаемый лог на телефоне.

### Шаг 2 — Metal (главная открытая работа)
Факты v16: `OP2MetalDevice` регистрируется, пайплайны создаются; первые 15
окон — ноль кадров при 269 событиях тача; `present` ≈142 мс; 4 зависания
восстановлены (`ready=1 fence-mode=1 hangs=4`); точка ожидания —
«ждём перед SwapEnd», стеков композитора нет.

**Итог 2026-12-11: вопрос «что ломает интерфейс» закрыт, вопрос «почему»
открыт.** A/B с одним образом и одним ядром, менялся только `metal`:
`metal=0` даёт на панели рабочий домашний экран (тач с настоящими координатами,
`presents` до 8418, ноль предупреждений CA), `metal=2` теряет слои—176 строк
`missing sublayer` / `missing mask layer 0x0`, `presents` встаёт на 278, на
экране обои, «Searching» и клавиатура без поля. Отчёт—`sumire-metal0-run.md`.
Умолчание ядра возвращено в `metal=0`.

1. ~~Сравнить с Veerhooda `metal=3`~~ — сделано, см. `sumire-metal-op2-comparison.md`:
   у них Metal тоже не рисует, они сидят на `metal=0`.
2. Снять стеки композитора в момент отказа: бандл v17 с `backtrace()` уже
   собран (`sumire-wait-backtrace-v17.patch`, 132 136 байт), его надо положить
   в том iOS и повторить `metal=2`. Запись в `userdata`—только с согласия.
3. По стекам искать, где `OP2Metal` теряет подслои: сейчас известно только
   следствие (`missing sublayer 0x105306f00`, `missing mask layer 0x0`).
Критерий: либо кадры пошли целиком, либо в логе есть точное место отказа.

### Шаг 3 — SIGTRAP обоев
`CFRelease` по NULL на `0x180db0e04`, LR в `SBFStaticWallpaperView`. Перенести
только ранний возврат `CFRelease`, контрольный `/var` сохранить, не смешивать
с Metal.
Критерий: SpringBoard не падает на обоях при CPU-пути.

### Шаг 4 — `securityd`
Два `CKException` перед `SIGABRT`; `profiled` ждёт синхронного ответа. Снять
точку на `objc_exception_throw` (описана в `docs/sumire-securityd-ckexception.md`,
на железе не снималась).

### Шаг 5 — звук
`VirtualAudio.plugin` лежит в `HAL.disabled`. Включить плагин и демон с
возможностью отката. Кодек в DT — узел `tomtom_codec`; точный part number
сверить по vendor-ядру. Новый драйвер — только после того, как отказ
локализован.

### Шаг 6 — Wi-Fi и Bluetooth
Отдельный крупный кусок, не «ещё один драйвер». По DT: Broadcom `bcmdhd`,
`WL_REG_ON` GPIO113, host wake GPIO108, PCIe (wlan-pci-number 1). Эталон —
brcmfmac из mainline (инициализация, загрузка прошивки, питание). В iOS
драйвера нет вообще, писать с нуля; лицензия GPL — только справка.

### Шаг 7 — вне ближайшего плана
Модем, акселерометр (отсюда `No accelerometer; not detecting orientation!`).

## 6. Трекер

Порядок (требует `gh` и явного согласия — правила skill: только то, что
показывает лог или опубликованный документ):

```sh
# один раз: как обновлять (auto | ask | off) — в ~/.config/iosonand/agent-prefs.json
node cli.mjs login
node cli.mjs whoami
node cli.mjs repo-add MatveyGatiki/ios-sumire --device xperia-z5-dual
node cli.mjs repo-lineage MatveyGatiki/ios-sumire --base dipa-studio/ios-sweet --relation fork-of
node cli.mjs repo-lineage MatveyGatiki/ios-sumire --base Veerhooda/iOS --relation ported-from
# после публикации состояния (шаг 1 плана, публичный источник):
node cli.mjs status-set xperia-z5-dual boot works --version "iOS 12.5.7" \
  --detail "..." --source "<публичный commit или журнал>"
node cli.mjs status-set xperia-z5-dual touch works ...
node cli.mjs gpu-issue-add xperia-z5-dual "..." --kind gpu-fault ...
```

Без публичного источника обновление делать нельзя — сначала push
(см. «Решения» ниже). Картинки и видео — только после отдельного «да».

Записано 2026-12-11: `boot`, `touch`, `battery` — `works`; `camera`, `metal`,
`gpu`, `audio` — `in-progress`; `sensors` — `broken`; репозиторий переведён на
ветку `consolidated-2026-12-11`, добавлена линия `fork-of dipa-studio/ios-sweet`,
GPU-стоп занесён как `gpu-fault` (id 29). Все источники — `STATE.md` на коммите
`1edb55f`.

Важно для следующих сессий: запись через `cli.mjs` на этом трекере падает
(`ClientHttp2Stream` — прокси рвёт HTTP/2 с телом). Чтение работает, запись
делать `curl --http1.1` по `/api/openapi.json` с токеном из
`~/.config/iosonand/tokens.json`.

## 7. Риски

- `fastboot boot` ничего не стирает, но установка тома iOS в `userdata`
  уничтожает данные Android. Всё, что пишет в разделы, — только с
  подтверждением.
- Дерево сборки на VM: правки только через SSH, иначе они расходятся с тем,
  что реально собирается. Перед любой правкой — снять снимок затронутого
  файла сюда, в `kernel/snapshots/`.
- Расхождение историй с `origin`: force-push перезапишет 37 коммитов раннего
  этапа. Безопаснее — ветка (см. ниже).

## 8. Решения, которые нужны от владельца

1. Трекер: `auto`, `ask` (по умолчанию по правилам skill) или `off`.
2. Как публиковать текущее состояние: force-push в `main` (перезапись
   37 коммитов) или отдельная ветка `consolidated-2026-12-11` с сохранением
   старой линии.
3. ~~Где дерево XNU~~ — решено: `reims-ctl`, `~/xnu-work/xnu`, по SSH.
4. Подключить телефон (adb или fastboot) для следующего прогона.
