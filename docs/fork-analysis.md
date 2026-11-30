# Разбор базы OnePlus 2 (MSM8994) и что менять для Z5

Источник: `Veerhooda/xnu` (ветка `msm8994`) и `Veerhooda/iOS` (ветка `main`), скачаны 2026-11-30 в `.work/` (вне репозитория).

## Как устроен порт OnePlus 2

Всё устройство-специфичное лежит рядом с XNU и включается одним define:

```
makedefs/MakeInc.def:  MACHINE_FLAGS_ARM64_MSM8994 = -DARM64_BOARD_CONFIG_MSM8994 -march=armv8-a
config/MASTER.arm64.msm8994                  — конфиг сборки
pexpert/pexpert/arm64/board_config.h         — #ifdef ARM64_BOARD_CONFIG_MSM8994
```

Драйверы (`iokit/Kernel/arm/`, `bsd/dev/`):

| Файл | Что делает | Переносится на Z5 |
|---|---|---|
| `OP2PlatformExpert.cpp` | платформа, инициализация | шаблон, адреса свои |
| `OP2CPU.cpp`, `OP2InterruptController.cpp`, `OP2I2C.cpp` | CPU, GIC, I2C | почти как есть (тот же MSM8994) |
| `OP2Watchdog.cpp` | сторож APCS | как есть |
| `OP2Framebuffer.cpp` | **continuous-splash буфер `0x03401000`**, MDP5 + DSI command-mode, `op2_fb_kick_panel` (CTL0_FLUSH/CTL0_START) | механизм тот же, панель и режим DSI — свои |
| `OP2Surface.cpp`, `OP2Scaler.cpp` | композиция слоёв | как есть |
| `OP2GPU.cpp` | Adreno 430 | как есть (та же GPU) |
| `OP2Digitizer.cpp` | тач **Synaptics** по I2C, HID-пакеты | протокол свой (clearpad) |
| `OP2Battery.cpp`, `op2_rpm.c` | питание, RPM | значения Sony |
| `op2_emmc.c` | eMMC (SDCC) + HFS+ | как есть, разметка своя |
| `op2_usb.c` | USB | как есть |
| `op2_hfs/` | HFS+ | как есть |

Шим загрузки — в `Veerhooda/iOS/shim/`: `start.S`, `loader.c`, `fdt.c`, `sdhci.c` (читает образ с eMMC), `console.c`, `shim.ld`. Сборка `shim/build.py`.

## Что это значит для `sumire`

Хорошая новость: **80% кода устройства — платформенное (MSM8994), а не «опедевушное»**. Отличия Z5 — ровно те четыре места, которые и ожидались:

1. **Панель.** У OnePlus 2 — command-mode DSI и splash-буфер по `0x03401000`. У Z5 панель Sony 1080p; надо выяснить режим (video или command) и адрес буфера загрузчика. Источник: `android_kernel_sony_msm8994`, драйвер панели sumire (MDSS/DSI).
2. **Тач.** У OnePlus 2 — Synaptics по I2C; у Z5 — Synaptics **clearpad** (другой протокол/регистры). Источник: Sony-ядро, драйвер clearpad.
3. **Питание.** PMIC-конфигурация Sony (зарядка, термо, батарея) отличается от OnePlus 2.
4. **Wi-Fi/BT.** У OnePlus 2 Wi-Fi всё равно `broken` по трекеру; у Z5 Broadcom (BCM43596-класс) — отдельная работа, и её можно отложить.

## Порядок для `sumire`

1. Завести `ARM64_BOARD_CONFIG_SUMIRE`, скопировав `MASTER.arm64.msm8994` и OP2-файлы как `SUM-*` (как в базе — префикс по устройству).
2. Панель: вытащить из Sony-ядра последовательность инициализации sumire и режим DSI, заменить `op2_fb_kick_panel` на sumire-вариант.
3. Тач: адаптировать clearpad под HID-слой `OP2Digitizer`.
4. Собрать, загрузить через `fastboot boot` (после разблокировки) — образ из RAM, без прошивки.

## Что нужно решить до кода

- Режим панели Z5 и адрес splash-буфера — без этого пункт 2 угадывается.
- Разблокировка загрузчика (Sony-код) — без неё `fastboot boot` недоступен; цена: данные + DRM-ключи.
