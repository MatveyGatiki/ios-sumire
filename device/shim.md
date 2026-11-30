# Шим загрузки: что совпадает у Z5 и OnePlus 2, а что нет

Разобрано по `Veerhooda/iOS/shim` (start.S, loader.c, fdt.c) и по build-конфигу LineageOS для sumire/kitakami.

## Совпадает (важно)

| Что | OnePlus 2 | Xperia Z5 |
|---|---|---|
| Формат образа | ARM64 Linux Image: `b _start`, `text_offset 0x80000`, магия `ARM\x64` (`0x644d5241`) | тот же формат грузит LK Sony |
| Точка входа | физический **`0x00008000`** | `BOARD_KERNEL_BASE := 0x00000000` + offset `0x8000` → **тот же `0x8000`** |
| DTB | по смещению **`0x1000`** от начала | `BOARD_KERNEL_TAGS_OFFSET := 0x00000100`… но Sony грузит DTB отдельным регионом, проверяется на unlock |
| Регистр x0 на входе | указатель на FDT | Linux-протокол ARM64: x0 = FDT (стандарт LK) |
| Страница boot.img | 4096 | **4096** (`BOARD_FLASH_BLOCK_SIZE 262144 / 64`) |
| Splash | `0x03401000` | `0x03401000` (`cont_splash_mem`) |

То есть **формат и точка входа у Z5 те же**, что и у OnePlus 2. Это снимает главный риск «ядро прыгнет не туда».

## Не совпадает (проверить)

| Что | OnePlus 2 | Замечание для Z5 |
|---|---|---|
| Ramoops-консоль | `0xac0be000` | адрес отдан OP2; у Sony другой. Влияет только на диагностический лог, не на загрузку |
| PS_HOLD (сброс) | `0xfc4ab000`, писать 0 | тот же PMIC-регион у MSM8994, но проверить |
| Раскладка RAM | payload мапится в VA `0x10200000+` | у Z5 3 ГБ против 4 ГБ у OP2; таблицы страниц в start.S надо пересчитать |
| Payload в ramdisk | `OP2XNU01` в ramdisk | имя/разметку payload надо переименовать под sumire |

## Что из этого следует

1. **Ядро и шим совместимы по протоколу** — сборку можно не переписывать под Sony.
2. Реальная работа по шиму: таблицы страниц под 3 ГБ RAM, адрес ramoops, имя payload.
3. Проверять это можно только на разблокированном телефоне: `fastboot boot` загрузит образ из RAM, и первое, что мы увидим — либо лог в ramoops, либо чёрный экран.

## Что дальше по коду

- `device/shim/` — патч к `start.S` (размер RAM, таблицы) и `loader.c` (имя payload).
- `SUMDigitizer` — RMI4 (см. `device/drivers/README.md`).
- `SUMBattery` — значения из `batterydata-kitakami-sumire-*.dtsi`.

### Патч 0002: адрес журнала

amoops у OnePlus 2 — `0xac0be000`, у Xperia Z5 — **`0x1FE00000`** (`ramoops_region` в `msm8994-kitakami_common.dtsi`, буфер 2 МБ, консоль 1 МБ). Патч `device/patches/0002-shim-sumire.patch` делает адрес переопределяемым при сборке:

`sh
make CROSS_COMPILE=arm-none-eabi- EXTRA_CFLAGS="-DRAMOOPS_CONSOLE=0x1FE00000UL"
`

Это важно не только для логов: запись журнала по адресу OnePlus 2 на Z5 — это запись в чужую область памяти.

FB_STRIDE (`4352`) в том же патче сделан переопределяемым: если картинка поедет по диагонали, шаг строки у Sony другой.
