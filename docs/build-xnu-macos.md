# Сборка XNU на современной macOS: что выяснено

Попытка собрать `Veerhooda/xnu` (XNU 4903, 2018) на macOS 13.7.8 с Command Line Tools 13.3 (clang 15).
Ниже — по порядку, что пришлось обойти и где упёрлись.

## 1. Нет утилит Xcode: migcom, ctfconvert, ctfmerge, kextsymboltool

CLT их не содержит. Обход:

- **migcom** собран из исходников Apple: `apple-oss-distributions/bootstrap_cmds`, каталог `migcom.tproj`.
  ```sh
  cd bootstrap_cmds/migcom.tproj
  flex -o lexxer.c lexxer.l
  bison -y -d parser.y
  clang -w -O1 -DMIG_VERSION='"980"' -o migcom \
      mig.c error.c global.c header.c routine.c server.c statement.c string.c type.c user.c utils.c lexxer.c y.tab.c -I. -lm
  ```
  Файл `handler.c` **не включать** — он новее, чем `type.h` в этом дереве (нет полей `itDeallocate`/`itLongForm`).
- **`mig`** — это скрипт `mig.sh` из того же каталога; он берёт `migcom` из `$MIGCOM` или из `../libexec/migcom`.
- **ctfconvert/ctfmerge/kextsymboltool** — заглушки `exit 0` (CTF — только отладочная информация).
- Все они подключаются через **подменённый `xcrun`** (`~/bin/xcrun`), который на `-find <tool>` отдаёт наши пути: сборка вызывает `xcrun -find`, а не PATH.

## 2. Пустая строка архитектуры

`makedefs/MakeInc.def` вычисляет `ARCH_STRING_FOR_CURRENT_MACHINE_CONFIG` через внутренний Apple-инструмент `$(EMBEDDED_DEVICE_MAP)`, которого в публичном дереве нет. Результат — `-arch <пусто>`, и clang получал `-arch -mmacosx-version-min=...`.

Обход: `export ARCH_STRING_FOR_CURRENT_MACHINE_CONFIG=arm64`.

## 3. clang 15 против XNU 4903

Пришлось отключить:

- `-Werror` целиком (`-Wno-error`);
- `-Wno-implicit-function-declaration` (в clang 15 это жёсткая ошибка);
- `-fcommon` (иначе дубли символов `DEFINITION__*` в сгенерированном ассемблере).

Внешний ассемблер (`-no-integrated-as`) не подходит: сборка передаёт `as` флаг `-Q`, а он его не понимает.

## 4. Где останавливается

После всех обходов сборка доходит до `osfmk` и падает на ассемблере:

```
osfmk/arm64/locore.s:841  msr DAIFSet, #(DAIFSC_IRQF | DAIFSC_FIQF)
osfmk/arm64/cswitch.s:211 index must be an integer in range [-256, 255]
```

Похоже, что смещения из сгенерированных заголовков (`genoffsets`) пусты — то есть макросы `ACT_CPUDATAP`, `CPU_ISTACKPTR` не подставились. Это уже не «строгость нового clang», а последствие того, что часть хост-инструментов XNU собрана в этой среде не полностью.

## Вывод

XNU 4903 реально собирается на **clang 10** (Xcode 10.3 / CLT для 10.14) — как и написано в README базы. На clang 15 это отдельный проект по портированию сборочной системы.

Пути дальше:

1. Достать **CLT для macOS 10.14** (Xcode 10.3). Пакеты Apple лежат в публичном каталоге
   `swscan.apple.com` (продукт `061-26573-A`), но `Payload` внутри — **pbzx**, его надо распаковывать
   отдельным декодером; либо скачать `.dmg` с developer.apple.com (нужен Apple ID).
2. Продолжать патчить сборку под clang 15: чинить `genoffsets` и ассемблерные макросы.
