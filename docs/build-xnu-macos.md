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

## РАБОЧИЙ РЕЦЕПТ (2026-12-01): ядро собрано

Получен `kernel.development.msm8994` (11 119 472 байта) в VM (macOS 13.7.8, x86_64).

### Что понадобилось

1. **Старый тулчейн**: Command Line Tools (macOS 10.14) for Xcode 10.2, `.dmg` с developer.apple.com.
   Распакован без установки:
   - `Payload` в пакете — формат **pbzx**; распакован скриптом на Python (см. `docs/build-xnu-macos.md`, раздел про pbzx);
   - из него получены `.../CommandLineTools/usr/bin/clang` — **Apple LLVM 10.0.1 (clang-1001.0.46.3)**;
   - из `CLTools_SDK_macOS1014.pkg` — **SDK 10.14**.

2. **Шимы** (в `~/bin` и `~/libexec`): `migcom`, собранный из `bootstrap_cmds`, и заглушки
   `ctfconvert`/`ctfmerge`/`kextsymboltool`; подменённый `xcrun`, который отдаёт их на `-find`.

3. **Переменные окружения**, без которых сборка не идёт:
   ```
   SDKROOT=<путь к MacOSX.sdk из CLT 10.2>
   SDKVERSION=10.14
   HOST_OS_VERSION=10.14
   HOST_SDKROOT=$SDKROOT
   ARCH_STRING_FOR_CURRENT_MACHINE_CONFIG=arm64
   PATH=<CLT10>/usr/bin:$HOME/bin:$PATH
   ```

### Команда

```sh
make SDKROOT="$SDK" SDKVERSION=10.14 HOST_OS_VERSION=10.14 HOST_SDKROOT="$SDK" \
     ARCH_CONFIGS=ARM64 KERNEL_CONFIGS=DEVELOPMENT MACHINE_CONFIGS=MSM8994
```

### Результат

- `BUILD/obj/DEVELOPMENT_ARM64_MSM8994/kernel.development.msm8994` — 11 119 472 байта;
- `.unstripped` — 13 373 380 байт;
- последний шаг (упаковка `.a` с CTF) был убит сигналом 9 (похоже, нехватка памяти), но **сам бинарник ядра готов**;
  при необходимости достаточно повторить `make` с меньшей параллельностью или дать VM больше RAM.

### Что дальше

Ядро — ещё не payload для шима. Шиму нужен формат `OP2XNU01` (заголовок + сегменты + Apple Device Tree),
который база собирает своими инструментами из репозитория `Veerhooda/iOS`; их и нужно приспособить под `sumire`.
