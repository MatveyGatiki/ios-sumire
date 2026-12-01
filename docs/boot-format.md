# Формат загрузки Z5 (измерено на живом аппарате)

Получено 2026-12-01 дампом раздела `boot` (`mmcblk0p29`) из TWRP 3.2.3-0 и разбором файла.

## Главное: Sony грузит ELF, а не ANDROID!

Раздел `boot` содержит **ELF64**, а не образ `ANDROID!`:

```
e_ident   : 7F 45 4C 46 02 01 01 61 00...   (64-bit, OSABI 0x61)
e_type    : 2 (ET_EXEC)
e_machine : 0x28        <- не 0xB7 (AArch64), это особенность Sony
e_entry   : 0x00080000
e_phoff   : 0x40, e_phentsize 0x38, e_phnum 3
```

Три сегмента `PT_LOAD` (p_flags = 0, p_align = 0, p_vaddr = p_paddr):

| Сегмент | vaddr | Размер | Содержимое |
|---|---|---|---|
| 0 | `0x00080000` | 24 535 560 | ядро, ARM64 Image (`10 00 00 14` — ветка) |
| 1 | `0x02000000` | 5 371 413 | ramdisk, gzip (`1F 8B 08`) |
| 2 | `0x01e00000` | 749 878 | **device tree blob** (`D0 0D FE ED`), модель `SoMC Sumire-DSDS` |

## Что это значит для порта

1. Загрузчик LK читает ELF и раскладывает сегменты по их `vaddr`. Проверено: `fastboot flash boot <elf>` проходит, запись в раздел успешна.
2. Для `fastboot boot` ELF **не годится**: утилита fastboot сама упаковывает его в `ANDROID!` и отправляет как kernel, после чего LK отвечает `dtb not found` — потому что в `ANDROID!`-заголовке нет секции DTB.
3. Образ `ANDROID!`, который LK **принял** (`Booting OKAY`), устроен так: kernel = gzip(шим) + DTB приложен, `dt_size` (поле 0x28 заголовка) = размер DTB, `tags_addr = 0x1e00000`, `ramdisk_addr = 0x02000000`, страница 4096.
4. Настоящий DTB извлечён из дампа и лежит вне репозитория (`.work/stock/sumire.dtb`) — vendor-файл, в git не кладём.

## Инструменты

| Инструмент | Назначение |
|---|---|
| `tools/sumboot` | образы `ANDROID!` (boot v0): pack / info / unpack, `--dtb` |
| `tools/sumelf` | образы Sony ELF: kernel + ramdisk + dtb сегментами |
| `tools/sumdtb` | минимальный FDT (если настоящего DTB под рукой нет) |

## Открытый вопрос

После записи ELF в `boot` телефон выключился — но это могло быть и разрядом батареи (аппарат долго работал). Нужен контролируемый повтор: ELF, который через 5 секунд пишет в PS_HOLD; если телефон гаснет именно через 5 секунд — цепочка доказана.

## Как достать DTB заново (если потеряется)

```sh
adb shell dd if=/dev/block/mmcblk0p29 of=/tmp/boot.img bs=1M
adb pull /tmp/boot.img
# затем: ELF, сегмент 2 (p_vaddr 0x1e00000) -> это DTB
```
