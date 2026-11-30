# План порта iOS на Sony Xperia Z5 (`sumire`)

Дата: 2026-11-30. Составлен до любых изменений на устройстве.

## Что известно

- Телефон: Sony Xperia Z5 Dual `E6683`, `sumire`, MSM8994 (Snapdragon 810), Adreno 430, 3 ГБ RAM, 1080×1920, eMMC, Android 7.1.1, загрузчик **заблокирован**.
- Трекер: OnePlus 2 (`oneplus-2`) — **тот же чип и GPU**, порт HackiOS (`Veerhooda/iOS`, `Veerhooda/xnu`), iOS 12.5.7:
  - `boot` — works (reddit-claim: iOS 12.5.7 запущен)
  - `battery` — works
  - `gpu` — in-progress (делают Metal)
  - `touch` — in-progress (ёмкостная Home работает, навигационные — нет)
  - `wifi`, `bluetooth` — broken
- Xperia Z5 в трекере отсутствует (`catalog` знает `E6633/E6683`, `tracked: null`).

## Порядок работ

1. **Разблокировка загрузчика.** Код с сайта Sony, затем `fastboot oem unlock 0x<код>`.
   - Стирает данные.
   - **Необратимо удаляет DRM-ключи Sony** — на Z5 это бьёт по камере (шумодав, X-Reality и т.п.). Решение пользователя.
   - Плюс: на разблокированной Sony работает `fastboot boot`, то есть тесты можно гонять из RAM, ничего не прошивая.
2. **Форк.** `Veerhooda/iOS` + `Veerhooda/xnu` → `OWNER/ios-sumire`; новая board config `ARM64_BOARD_CONFIG_SUMIRE` на базе `ARM64_BOARD_CONFIG_MSM8994`.
3. **Панель.** Z5 — 1080p Sony; инициализацию брать из `android_kernel_sony_msm8994` (MDSS/DSI, конкретная панель sumire), а не угадывать.
4. **Тач и кнопки.** Synaptics clearpad → HID; кнопки питания и громкости.
5. **Первый запуск без прошивки.** `fastboot boot boot.img` (shim → XNU), лог через UART/`fastboot oem` или экран.
6. **Хранилище и userland.** eMMC, HFS+ корень, userland iPhone 6 Plus (`n56ap`) iOS 12.5.7 — как у OnePlus 2.
7. **GPU, Wi-Fi, аудио.** Adreno 430 через freedreno; Wi-Fi Broadcom BCM43596 (у OnePlus 2 Wi-Fi сломан — здесь своя работа); аудио MSM8994.

## Риски

| Риск | Что значит |
|---|---|
| Разблокировка | данные стираются; DRM-ключи теряются навсегда |
| Панель | неверная инициализация = чёрный экран, без вреда железу |
| `fastboot boot` | если Sony-загрузчик откажется, придётся прошивать `boot` (восстановимо) |
| Чужие claim'ы | «boot works» у OnePlus 2 — reddit; в своём порте проверяем логом |
| eMMC запись | раздел userdata будет перезаписан под HFS+ |

## Трекер

После появления репозитория на GitHub:

```sh
node cli.mjs login
node cli.mjs repo-add OWNER/ios-sumire --new-device "Xperia Z5 dual" --model sumire --soc "Snapdragon 810 (MSM8994)"
node cli.mjs repo-lineage OWNER/ios-sumire --base Veerhooda/iOS --relation ported-from
node cli.mjs repo-lineage OWNER/ios-sumire --base Veerhooda/xnu --relation uses
node cli.mjs status-set <slug> boot in-progress --detail "..." --source "<repo link>"
```

Сейчас недоступно: `gh` не установлен, репозитория на GitHub нет.

## Сборка: проверено 2026-11-30

- База требует **macOS** (macOS 10.14–14.x, Xcode 10.3-совместимый clang, `SDKROOT=macosx`). В README Veerhooda/xnu это написано прямо; Linux и Windows не подходят.
- **GitHub Actions на аккаунте работает** (ubuntu-задача: 20 с, успех), но **macOS-раннер недоступен**: задача висит в очереди и не запускается. Это ограничение аккаунта, а не репозитория.
- Следствие: собрать ядро можно только на реальном Mac. Workflow uild-xnu.yml готов и сработает на любой машине с macOS, либо на раннере, если доступ появится.
- Пока сборки нет, имеет смысл писать код драйверов (SUMFramebuffer, SUMDigitizer, SUMBattery) — он не требует компиляции.
