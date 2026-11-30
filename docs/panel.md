# Панель Xperia Z5 (`sumire`) — данные из ядра Sony

Источник: `LineageOS/android_kernel_sony_msm8994`, ветка `cm-14.1`,
`arch/arm/boot/dts/qcom/dsi-panel-sumire.dtsi` (103 КБ, несколько вариантов панелей в одном файле).

## Ключевое совпадение с OnePlus 2

| Параметр | Z5 (`sumire`) | OnePlus 2 (по README порта) |
|---|---|---|
| Режим DSI | **`dsi_cmd_mode`** | **command mode**, кадр толкается через MDP5 `CTL0_FLUSH` → `CTL0_START` |
| Разрешение | 1080×1920 | 1080×1920 |
| Частота | 60 Гц | 60 Гц |
| Кадр | BGRA в памяти, отправка по DSI | то же (`0x03401000` в RAM) |

Это значит, что основной механизм `OP2Framebuffer.cpp` (`op2_fb_kick_panel`) переносится на Z5 без смены архитектуры: меняются тайминги, PHY-параметры и последовательности инициализации панели.

## Тайминги (первый вариант панели в файле)

```
qcom,mdss-dsi-panel-type      = "dsi_cmd_mode";
qcom,mdss-dsi-panel-width     = <1080>;
qcom,mdss-dsi-panel-height    = <1920>;
qcom,mdss-dsi-h-back-porch    = <8>;
qcom,mdss-dsi-h-pulse-width   = <8>;
qcom,mdss-dsi-h-front-porch   = <56>;
qcom,mdss-dsi-v-back-porch    = <8>;
qcom,mdss-dsi-v-pulse-width   = <2>;
qcom,mdss-dsi-v-front-porch   = <233>;
qcom,mdss-dsi-panel-framerate = <60>;
qcom,mdss-dsi-panel-timings   = [E6 38 26 00 68 66 32 3C 2C 03 04 00];
```

Физический размер панели: 64 × 114 мм.

## Команды панели

```
on:  [05 01 00 00 0A 00 01 11]        /* DCS 0x11 = sleep out, 10 мс */
off: [05 01 00 00 14 00 01 28 ...]    /* DCS 0x28 = display off, 20 мс */
on-state:  dsi_lp_mode
off-state: dsi_hs_mode
```

Во втором варианте панели вместо `0x11` используется `0x29` (display on) — то есть **в файле несколько панелей**, и на конкретном аппарате активна одна. Выбор делается в `msm8994-kitakami_sumire_*.dtsi` / по ID панели.

## Что это значит для порта

1. `op2_fb_kick_panel` сохраняет структуру; вместо OP2-таймингов подставляются тайминги sumire, а вместо OP2-последовательности — `on/off` из этого файла.
2. В отличие от OnePlus 2, `0x11` (sleep out) здесь идёт с задержкой 10 мс в low-power режиме — это надо сохранить, иначе панель останется чёрной.
3. Нужно определить, **какой из вариантов панели** стоит в конкретном Z5: смотреть `dsi-panel-sumire.dtsi` + `msm8994-kitakami_sumire_common.dtsi` (там выбор по `panel-name`) либо читать ID панели с телефона.

## Что ещё нужно выяснить

- Адрес splash-буфера, который оставляет загрузчик Sony (LK). У OnePlus 2 это `0x03401000`; у Sony может быть иначе, и тогда буфер надо выделять самим в известной области RAM.
- Пины подсветки и питания панели (`vdd`, `vddio`, `lab/ibb`) из `msm8994-kitakami_sumire_*.dtsi`.

## Подтверждено деревом Sony (2026-11-30)

- **Splash-регион**: `cont_splash_mem` в `msm8994.dtsi` — `reg = <0 0x03401000 0 0x2200000>` (34 МиБ). Это **тот же адрес 0x03401000**, что использует порт OnePlus 2, то есть константу не надо угадывать.
- **Тач**: `synaptics_clearpad@2c` на `i2c@f9928000` (BLSP1 QUP6, i2c_6), `compatible = "synaptics,clearpad"`, IRQ GPIO 42, reset GPIO 109 (`msm8994-kitakami_common.dtsi`).
