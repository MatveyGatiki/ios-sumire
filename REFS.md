# Референсы порта

Пины — на 2026-12-11, по API GitHub. Клонировать рядом с этим репозиторием,
не внутрь.

| Репозиторий | Ветка / коммит | Зачем | Лицензия |
| --- | --- | --- | --- |
| `Veerhooda/iOS` | `main` @ `62715dd181ca` | Тот же MSM8994 и Adreno 430. Native-metal: CoreAnimation → OP2Metal (`metal=3`) → op2mtl (Mesa fd4, AIR→NIR→ir3) → OP2GPU. Источник рецепта нашего порта | не указана (NOASSERTION) |
| `Veerhooda/xnu` | `msm8994` @ `1f880176251a` | Патчи XNU того же порта; свежие коммиты 2026-12-06 — сравнить с нашим `metal=2` | не указана (NOASSERTION) |
| `dipa-studio/ios-sweet` | `main` @ `45263bee51df` | База shim-загрузки (`fastboot boot`), на которой собран текущий путь | MIT |
| `oosexgang/hakios-xnu-kernel` | `common` @ `81aa0e7c76d9` | Альтернативный путь загрузки (UEFI); для сверки загрузчика, не для перехода | не указана |
| `akshaynexus/OneiOS` | `main` @ `5aaad3c2b680` | Крейты `oneios-*` (символизация, логи, образы), кодировщик VideoToolbox поверх MediaCodec (белые виджеты) | MIT |
| `akshaynexus/iOSPlus10` | `main` @ `146e889430ba` | `op10tool`: sparse-образы, `ipsw-get`, `bootlog`, `ctl` UDP 5141; патчи bootlog/panic | не указана (NOASSERTION) |

## Правила использования

- GPL-код (Linux `rmi4`, `bcmfmac`, `msm` DRM, Mesa) — только справка по
  железу: регистры, последовательности питания, загрузка прошивки. Не
  копировать в MIT-части без проверки лицензии.
- MIT-крейты подключать как Cargo git-зависимости с пином на коммит, а не
  копированием.
- Каждый перенесённый фрагмент — с указанием источника и автора в коммите.

## Локальные справочники (уже в репозитории)

- `reference/clearpad/` — msm8994 DTS, `rmi4`/`rmi_driver.c`, `rmi_f01.c`,
  `rmi_f12.c`, регуляторы, pinctrl; GPL-2.0, только чтение.
- `reference/fd4/` — дельта freedreno по Adreno 4xx (см. `manifest`).
