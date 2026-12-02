# ios-sumire — iOS на Sony Xperia Z5

Порт iOS (XNU + реальный iOS userland) на **Sony Xperia Z5 Dual (E6683)**, кодовое имя `sumire`, Qualcomm MSM8994 (Snapdragon 810), Adreno 430.

**Статус: загрузчик разблокирован, TWRP установлен, ядро XNU собрано, наш ELF в `boot` исполняется.**
Блокер — нет канала вывода (лог шима/ядра прочитать нечем). Полная сводка: [`docs/status.md`](docs/status.md).

## Почему это лучший кандидат из трёх

| | Xperia Z5 (`sumire`) | Что это даёт |
|---|---|---|
| Чип | **MSM8994 (Snapdragon 810)**, ARM64 | на этом же чипе есть **рабочий порт** OnePlus 2: iOS 12.5.7 до Home Screen |
| GPU | **Adreno 430** | та же, что у OnePlus 2; открытый драйвер — freedreno (a4xx) |
| Загрузчик | Sony, официальная разблокировка по коду + **`fastboot boot`** | тесты **из RAM без прошивки** — в отличие от HTC, где каждая попытка = запись раздела |
| Userland | iPhone 6 Plus (`n56ap`) iOS 12.5.7 — как у OnePlus 2 | переносится целиком, без смены версии iOS |

## Измеренное железо

| Параметр | Значение | Откуда |
|---|---|---|
| Модель / кодовое имя | Xperia Z5 Dual `E6683` / `sumire` | `getprop` |
| SoC | Qualcomm **MSM8994**, `ro.board.platform = msm8994` | `getprop` |
| ABI | `arm64-v8a` | `getprop` |
| RAM | 2 864 860 kB (~2.8 ГиБ) | `/proc/meminfo` |
| Экран | 1080×1920, 480 dpi | `wm size` / `wm density` |
| Тач | **Synaptics clearpad** (`clearpad.kl`, `clearpad.idc`) | `dumpsys input` |
| Wi-Fi / BT | **Broadcom** (`wlan`, `brcm_bt_drv`, `brcm_hci_ldisc`), FM-драйвер Broadcom | `lsmod` |
| Доп. чипы | MHL **SII8620** (`mhl_sii8620_8061_drv`) | `lsmod` |
| Хранилище | **eMMC** (`mmcblk0`) | `/sys/block` |
| Android | 7.1.1, патч 2017-09-01 | `getprop` |
| Загрузчик | `ro.boot.flash.locked = 1` (заблокирован) | `getprop` |

## База для форка

**`Veerhooda/iOS` + `Veerhooda/xnu`** (OnePlus 2, MSM8994):

- XNU `xnu-4903.270.47` с board config **`ARM64_BOARD_CONFIG_MSM8994`**, 4 КБ страницы, HFS+ корень на eMMC.
- Загрузка: LK `boot.img` → shim → XNU → launchd → SpringBoard (Lock Screen и Home Screen подтверждены логами).
- CPU: 4× Cortex-A53 с термоуправлением (TSENS, троттлинг 70 °C, отсечка 90 °C).
- Репозиторий честно ведёт аудит: `docs/AUDIT-2026-11-11.md` объясняет, какие прежние заявления отозваны.

Что отличается у Z5 и потребует работы: панель и её инициализация (1080p Sony), тач clearpad, Wi-Fi Broadcom (у OnePlus 2 другой чип, и там Wi-Fi всё равно `broken`), кнопки/питание Sony.

## План

| Шаг | Работа | Риск |
|---|---|---|
| 0 | Факты о железе | **готово** |
| 1 | Разблокировка Sony: код с сайта Sony + `fastboot oem unlock 0x…` | **стирает данные** и **теряет DRM-ключи** (камера/шумодав деградируют навсегда) |
| 2 | Форк `Veerhooda/iOS` + `Veerhooda/xnu` → `OWNER/ios-sumire`, новая board config `ARM64_BOARD_CONFIG_SUMIRE` | нет |
| 3 | Панель: инициализация Sony 1080p (MDSS/DSI) по коду Sony-ядра | нет, тест из RAM |
| 4 | Тач clearpad → HID; кнопки питания/громкости | нет |
| 5 | Проверка `fastboot boot` без прошивки: shim → XNU → лог | минимальный |
| 6 | eMMC/HFS+ корень, userland iPhone 6 Plus | запись в userdata |
| 7 | GPU Adreno 430 (freedreno → Metal-путь), затем Wi-Fi и аудио | средний |

## Что переиспользуем

| Источник | Что |
|---|---|
| `Veerhooda/iOS`, `Veerhooda/xnu` | база порта, board config MSM8994, shim, HFS+ root, термоуправление |
| `akshaynexus/iOSPlus10` (`tools/op10tool`, MIT) | образы, `ipsw-get`, `uefi-*`, im4p, сбор логов |
| `akshaynexus/OneiOS` (`tools/oneios-tool`, `runtime/`, MIT) | символизация, логи, kernel collection, подпись, staging по adb |
| Sony `android_kernel_sony_msm8994` | панель, тач, питание — как референс (GPL, только чтение) |

## Что уже лежит в репозитории

| Путь | Что |
|---|---|
| `docs/plan.md` | порядок работ, риски, команды трекера |
| `device/board/sumire_board.h` | панель, splash-регион, тач, подсветка — константы из дерева Sony |
| `device/board/sum_battery.h` | пороги батареи sumire |
| `device/drivers/sum_rmi4.cpp` | транспорт RMI4 для тача (PDT, F12) |
| `device/patches/` | патчи: плата SUMIRE для XNU, адрес журнала для шима |
| `tools/sumboot/` | Rust-утилита boot-образов Sony (2 теста проходят) |

## Правила

- Новый код — **Rust**; C/C++ только XNU, IOKit, патчи существующего C/C++ и vendor ABI. Python — только dev-скрипты, не на устройстве.
- Никаких Apple-образов, прошивок и vendor-файлов в репозитории.
- Заявления чужих портов — это claim, пока нет лога.
