# iOS 12.5.7 на Sony Xperia Z5 Dual (`sumire`)

Порт ядра Apple XNU и юзерленда iPhone 6 Plus на Sony Xperia Z5 Dual (E6683,
Qualcomm MSM8994 / Snapdragon 810, Adreno 430). Загрузка временная, через
`fastboot boot`: ничего не прошивается, Android на телефоне остаётся.

Это **не рабочий телефон**. Нет Wi-Fi, Bluetooth, модема, звука и акселерометра,
защитная модель Apple в основном отключена, GPU-путь нестабилен. Подробности и
доказательства — в [`STATE.md`](STATE.md).

## Устройство

| | |
| --- | --- |
| Модель | Sony Xperia Z5 Dual E6683, кодовое имя `sumire` |
| SoC | Qualcomm MSM8994, Snapdragon 810 |
| GPU | Adreno 430 (семейство freedreno a4xx) |
| Память | eMMC (не UFS), рут iOS лежит в `userdata` |
| Тач | Synaptics RMI4, в логах и драйвере — ClearPad, функции F01/F12 |
| Панель | 1080×1920, stride 4352; iOS презентует 1242×2208, scale 3, bpr 5120 |
| Готовый юзерленд | iOS 12.5.7 (16H81), личность iPhone 6 Plus |

## Структура

```
kernel/patches/    21 патч sumire-*.patch — диффы к дереву XNU
kernel/snapshots/  снимки исходников драйверов на момент сборки варианта
tools/host-tests/  display-*.c — хостовые тесты вывода, отдельно от ядра
tools/python/      упаковка payload, разбор и сравнение прогонов
tools/shell/       build-*.sh, prepare-*.sh — сборка образов и томов
tools/lldb/        скрипт отладки
image/powershell/  package-*.ps1 (сборка boot-payload), capture-sumire-serial.ps1 (живой лог COM5)
image/ruby/        apply-*.rb — правка блоков внутри образов iOS
docs/              отчёты по подсистемам, docs/runs/ — журналы прогонов
reference/clearpad/  исходники Linux (rmi4, msm8994) как справка по железу — GPL-2.0
reference/fd4/       дельта freedreno (справочник по драйверу Adreno 4xx)
_manifest/FILES.md   куда переехал каждый файл из work/sumire-hfs/shell
```

## Авторитетный источник

Полное дерево XNU с драйверами `OP2*` живёт **вне этого репозитория**: в WSL,
`/matthew/xnu-work`. Патчи и снимки здесь — то, что из него вынуто; снимки в
`kernel/snapshots/` соответствуют моменту сборки конкретного варианта и могут
отставать от текущего состояния дерева.

Пока дерево не подключено, ничто здесь не собирается целиком: патчи применяются
к `/matthew/xnu-work`, а не к пустому каталогу.

## Как собирается

1. Ядро — в WSL из `/matthew/xnu-work`, на выходе `mach.development.<вариант>`.
2. Boot-payload — `image/powershell/package-*.ps1` на Windows: собирает
   `payload-*.bin` и обёртку `shim-boot-*.img`.
3. Загрузка — `fastboot boot <образ>.img`. Образы и тома iOS в git не лежат.

Строка boot-args последнего прогона (v16) приведена в `STATE.md`.

## Риски

`fastboot boot` ничего не стирает, но установка тома iOS в `userdata`
уничтожает данные Android, если они там есть. Всё, что пишет в разделы
устройства, требует отдельного подтверждения. Дампы, серийные номера, IPSW и
образы Apple в репозиторий не попадают — см. `.gitignore`.

## Источники и лицензии

Рецепт сборки и shim восходят к порту на OnePlus 2 (`Veerhooda/iOS`, отсюда
префикс `OP2` в именах файлов и логов) и к `dipa-studio/ios-sweet`. Справочники
по железу — ядро Linux (msm8994, rmi4) под GPL-2.0 и freedreno под MIT:
`reference/` — только для чтения, лицензии исходных проектов сохраняются, код
оттуда не перелицензируется.
