# Состояние порта — 2026-12-11

Наблюдения отделены от выводов: всё, что ниже помечено «подтверждено», есть в
журнале, отчёте или на панели. Остальное — версия, а не факт.

## Последний прогон

Живой лог COM5, 2026-12-11 09:24:39–09:43:27 MSK, образ `sumire-bbmetal-stall-v16.img`,
символизация `sumire-bbmetal-stall-v16-run1-symbols.txt` (218 срезов backboardd,
192 SpringBoard).

Boot-args этой загрузки:

```
debug=324 serial=3 rd=emmcroot0 sumire_emmc_probe=1 emmcrw=0 rootrw=0 sumire_var=1
sumire_stack=2 gpu_xl=1 op2_emmc_dma=0 op2_emmc_multi=1 emmcroot=userdata
op2_autoinput=0 sumire_camera_home=1 cpus=4 op2fb_client_ui=1 op2fb_keepon=0
metal=2 stouch=2
```

## Работает (подтверждено)

| Подсистема | Доказательство |
| --- | --- |
| Загрузка | iOS 12.5.7 (16H81), launchd → backboardd → SpringBoard; лог прогона |
| Вывод изображения | `AppleCLCD 1080x1920 stride 4352`; window server `1242x2208 scale:3`, IOSurface bpr 5120 |
| Экран блокировки | подтверждён на панели, `sumire-lockscreen-checkpoint.md` |
| Домашний экран | подтверждён на панели, `sumire-springboard-op2-comparison.md` |
| Тач ClearPad | `L22 full vote ack=1 readback=1 matches_android=1`; работа после сна подтверждена в прогоне v15 |
| Кнопки power/vol | GPIO2/GPIO3, доходят до backboardd (v15) |
| Камера | `poll=52000 errors=0 snapOK=1 snap=81 focusOK=1 focus=80` |
| Батарея | `soc 0xeb (92%) 4152mV 500ma temp=63.00C external=1` |
| eMMC | CMD13, `op2_emmc_multi=1`, чтение томов |
| USB | CDC-ECM, консоль ядра идёт на последовательный порт (COM5 в записи), `OP2 USB: 960s: cfg 1` |
| Многоядерность | 4 CPU (`cpus=4`); запуск AP через SCM-фолбэк, PSCI на этой прошивке отвечает `0xffffffff` |

## Открыто

**GPU-путь через Metal в backboardd (`metal=2`), v16 — свежая и главная работа.**
Устройство `OP2MetalDevice` регистрируется, пайплайны создаются, но первые 15
окон интерфейса дали ноль кадров при 269 событиях тача; в том же прогоне
`present` занимает около 142 мс, четыре зависания GPU восстановлены
(`ready=1 fence-mode=1 hangs=4`). Точка ожидания локализована до «ждём перед
SwapEnd»; конкретный вызов не найден — стеков композитора за этот эпизод нет.
Отдельно: белая сетка иконок в Spotlight.

**SIGTRAP обоев.** CFRelease по NULL на `0x180db0e04`, `LR` попадает в
`SBFStaticWallpaperView`. Правки SpringBoard из эталонного рецепта (три метода)
не переносились; связь их отсутствия с этим SIGTRAP не показана.

**`securityd`.** Два `CKException` перед `SIGABRT`; `profiled` входит в
`SecItemCopyMatching` и ждёт синхронного ответа от `securityd`. Точка на
`objc_exception_throw` описана, на железе не снималась.

**Звук.** `VirtualAudio.plugin` лежит в `HAL.disabled`; включение плагина вместе
с демоном не проверялось.

**Нет железа:** Wi-Fi, Bluetooth, модем, акселерометр (отсюда
`No accelerometer; not detecting orientation!`).

**Паузы интерфейса в CPU-пути.** SIGSEGV backboardd в
`CA::OGL::AsynchronousDispatcher::stop_timer` был исправлен правкой одного блока
(`sumire-quartzcore-stop-timer-delta.zip`): после неё падений нет, прокрутка
«Настроек» проходит. Это отдельная линия от GPU-пути.

## Что дальше

Порядок работ на момент этой записи:

1. Дерево XNU из WSL (`/matthew/xnu-work`) подключить к репозиторию, чтобы
   патчи и снимки перестали быть единственной копией.
2. GPU-путь: понять, чего ждёт композитор перед SwapEnd, и почему первые окна
   пустые, — нужны стеки композитора в момент паузы (сейчас их нет).
3. SIGTRAP обоев: перенести только ранний возврат CFRelease, контрольный `/var`
   сохранить, не смешивать с другими изменениями.
4. Звук: включить плагин и демон с возможностью отката.

## Где лежат артефакты

Журналы, образы, символизация и отчёты — в каталоге треда
`outputs/` (476 файлов): `sumire-*.img`, `sumire-*-run1.txt`,
`sumire-*-symbols.txt`, `sumire-*.md`. Крупные тома и снимки — в
`D:\Codex-Xperia`: `gpu-live-v15.dmg`,
`preserved/sumire-system-before-op2-paired.bin`.
