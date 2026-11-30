# Каркас `sumire` для XNU (на базе порта OnePlus 2)

Этот каталог — дельта к `Veerhooda/xnu` (ветка `msm8994`). Он не заменяет базу, а добавляет в неё вариант платы `sumire` (Xperia Z5).

## Почему не новый board define «с нуля»

114 мест в базе уже обёрнуты в `#if defined(ARM64_BOARD_CONFIG_MSM8994)` — это весь платформенный код MSM8994 (CPU, GIC, I2C, watchdog, GPU, eMMC, HFS+). Переименовывать их в `SUMIRE` бессмысленно: Z5 — тот же SoC.

Поэтому:

- `ARM64_BOARD_CONFIG_MSM8994` остаётся включённым (весь платформенный код),
- добавляется `ARM64_BOARD_SUMIRE` — только для отличий платы (панель, тач, питание, Wi-Fi).

## Что здесь лежит

| Файл | Назначение |
|---|---|
| `MASTER.arm64.sumire` | копия `config/MASTER.arm64.msm8994`, точка входа для сборки варианта sumire |
| `patches/0001-makedefs-sumire.patch` | добавляет `SUMIRE` в список машин и задаёт флаги компиляции |
| `board/sumire_board.h` | данные панели Z5 (тайминги, PHY, команды) и заглушки адресов, которые надо уточнить |

## Как применить

```sh
git clone https://github.com/Veerhooda/xnu && cd xnu
git checkout msm8994
patch -p1 < ../ios-sumire/device/patches/0001-makedefs-sumire.patch
cp ../ios-sumire/device/MASTER.arm64.sumire config/
cp ../ios-sumire/device/board/sumire_board.h iokit/Kernel/arm/
```

Сборка:

```sh
make ARCH_CONFIGS=ARM64 MACHINE_CONFIGS=SUMIRE KERNEL_CONFIGS=DEVELOPMENT
```

## Что нужно дописать после каркаса

1. `SUMFramebuffer.cpp` — копия `OP2Framebuffer.cpp` с таймингами и командами из `board/sumire_board.h`.
2. `SUMDigitizer.cpp` — копия `OP2Digitizer.cpp` под протокол Synaptics clearpad (у OP2 другой Synaptics).
3. `SUMBattery.cpp` — значения Sony (напряжения, пороги), из `android_kernel_sony_msm8994`.
4. `sumire_board.h` — заполнить адрес splash-буфера и I2C-адрес тача (сейчас помечены `TODO`).
