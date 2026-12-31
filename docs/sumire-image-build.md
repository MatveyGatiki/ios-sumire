# Образ для `fastboot boot` — конвейер и откуда взяты части (2026-12-11)

Образ под ядро v17 (`292492a0…`) собран здесь, на рабочем ПК, без телефона.
Ничего не прошивалось и не стиралось.

## Что чинилось

Прошлые образы собирались скриптами `image/powershell/package-*.ps1` из дерева
`2026-12-02/new-chat`, которого нет. На VM (`reims-ctl`) образы не собирались
никогда — там только ядро. Инструменты конвейера уцелели в публичной ветке
`main` этого же репозитория: `device/adt/mkadt_sumire.py`,
`device/payload/mkpayload.py`, `tools/sumboot`, `tools/sumdtb`,
`device/patches/0002…0003`; они скопированы в `tools/adt`, `tools/payload`,
`tools/sumboot`, `tools/sumdtb`, `image/patches` (всё MIT, авторство — тот репозиторий).

В локальном архиве раннего прогона сохранился образ
`outputs/sumire-bbmetal-stall-v16.img`.

Это тот образ, который 2026-12-11 загрузился на телефоне и дал лог COM5
(`STATE.md`). Из него извлечены и лежат в `build/` (в git не идут):

| Часть | Откуда | Размер | Что это |
| --- | --- | --- | --- |
| `v16-shim.bin` | gzip-поток в секции kernel | 32 780 | шим, который реально работал; `code0 = 0x14001028` |
| `v16-dtb.bin` | байты сразу после gzip-потока | 749 878 | настоящий DTB Sony, `SoMC Sumire-DSDS` |
| `upload.hfs` | `work/sumire-hfs/shell/upload.hfs` того же дерева | 1 048 576 | ramdisk payload'а (совпал с образом побайтово) |
| ADT | внутри payload, пропись `/chosen` | 7 580 | сверен по свойствам |

Из этого же образа сняты все поля заголовка: `dt_size = 0`, kernel `0x80000`,
ramdisk `0x02000000`, second `0xf00000`, tags `0x1e00000`, page 4096, имя
`sumire`, cmdline `console=ttyHSL0,115200,n8 androidboot.hardware=qcom
androidboot.sumire_probe=stockram01`. Шим в образе лежит **сжатым**, DTB
приложен после gzip-потока — именно в таком порядке LK его и находит.

## Чем собирается сейчас

| Шаг | Чем | Результат |
| --- | --- | --- |
| Ядро | `xnu-diagnostic` на `reims-ctl` | `mach.development.sumire`, 11 154 752 байта, sha256 `292492a0…` |
| ADT | `tools/adt/mkadt_sumire.py --ramoops-base 0x1fe70000 --seed …` | 7 528 байт; совпал с ADT из v16 по всем свойствам |
| payload | `tools/payload/mkpayload.py kernel adt out --cmdline … --ramdisk upload.hfs` | 12 195 152 байта, `OP2XNU01`, 9 сегментов |
| kernel | `image/gzip-kernel.py shim dtb out` | gzip(шим) + DTB = 759 756 байт |
| образ | `sumboot pack` | `outputs/sumire-v17-metal-bt.img`, 12 963 840 байт |

Одной командой:

```powershell
powershell -ExecutionPolicy Bypass -File image\build-sumire-image.ps1 -Kernel build\kernel\mach.development.sumire
```

Текущий файл: SHA-256 `abd02c70…`. Отличия от v16 — только байты ядра в
payload'е (у сегментов те же адреса и размеры, содержимое новое) и 12 байт
длины gzip-потока. Всё остальное — шим, DTB, ADT, ramdisk, заголовок — то же
самое, что грузилось на телефоне.

Детерминизм: `random-seed` ADT и `mtime` gzip зафиксированы, повторная сборка
даёт тот же файл. Длина boot-args проверяется скриптом (250 из 256 байт): при
превышении XNU обрезает строку молча.

## Раньше собранный вариант (не использовать)

До находки образа v16 был собран вариант с пересобранным шимом (31 064 байта)
и минимальным FDT из `sumdtb` (447 байт) вместо настоящего DTB. Он заменён.
Исходники шима остались в `image/shim-src` для сверки, `sumdtb` — на случай,
если DTB когда-нибудь потеряется окончательно.

Если `build/` сотрётся, `v16-shim.bin`, `v16-dtb.bin` и `upload.hfs` достаются
заново из образа v16 по пути выше: gzip-поток в секции kernel — шим, байты
после него — DTB, payload — в секции ramdisk.

## Тулчейн на этом ПК

- `D:\Codex-Xperia\tools\xpack-aarch64-none-elf-gcc-15.2.1-1.1` — gcc, которым
  шим собирался 2026-11-30 (zip сверен по sha256 из релиза xPack). В текущей
  сборке образа не нужен: шим берётся готовым из v16.
- Rust здесь только `x86_64-pc-windows-gnullvm`, у `cargo` нет линкера
  `x86_64-w64-mingw32-clang`; сборка идёт с
  `RUSTFLAGS="-C linker=…\rust-lld.exe"` (скрипт подставляет сам).

## Дальше

1. Телефон в fastboot, `fastboot devices` — сейчас не виден ни в adb, ни в fastboot.
2. `fastboot boot outputs\sumire-v17-metal-bt.img` — грузится из RAM, разделы не трогаются.
3. В логе COM5 искать `V17 bt begin` и `present`: это то, ради чего собран v17.
