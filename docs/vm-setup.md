# macOS в виртуалке: как поднять и собрать ядро

Сборка XNU требует macOS (Apple clang + macOS SDK). На этой машине macOS нет, GitHub-раннеры macOS аккаунту недоступны, хакинтош без сети. Поэтому — VM на Windows через [reims-vgpu](https://github.com/steelbrain/reims-vgpu).

## 1. Установка инструмента

```powershell
irm https://raw.githubusercontent.com/steelbrain/reims-vgpu/master/scripts/install.ps1 | iex
```

Известная ошибка на Windows: `Postconf script '...symlink-install-tree.py' failed with exit code 1`.
Причина — создание симлинков без прав. Лечится включением режима разработчика (Параметры → Система → Для разработчиков) либо запуском установщика от администратора. После этого повторный запуск установщика занимает около минуты.

## 2. Образ macOS

`reims-ctl` по умолчанию качает **только текущую** macOS (26). Нам нужна 13/14, поэтому образ берётся отдельно, с серверов Apple:

```sh
python3 macrecovery.py -b Mac-EE2EBD4B90B839A8 -m 00000000000000000 download -o sonoma13
```

- `Mac-EE2EBD4B90B839A8` → macOS **13.7.8 Ventura** (скачано и проверено: 674 МБ).
- `Mac-827FAC58A8FDFA22` → macOS 14.8.9, но этот board-id отдавал 403.

Получается `BaseSystem.dmg` — именно тот формат, который `reims-ctl` принимает через `--installer`.

## 3. Создание VM

```powershell
reims-ctl create mac --installer "C:\Users\Matthew\Documents\deepseek-harness\default-workspace\.work\macrecovery\v\BaseSystem.dmg" --start
```

В Recovery: Disk Utility → стереть самый большой QEMU HARDDISK как APFS → Reinstall macOS. Установщик тянет систему с Apple через NAT хоста, Wi-Fi в госте не нужен.

## 4. Сборка

```bash
xcode-select --install
git clone https://github.com/MatveyGatiki/ios-sumire
cd ios-sumire && bash tools/build-on-macos.sh
```

Скрипт клонирует `Veerhooda/xnu` (ветка `msm8994`), применяет `device/patches/0001-makedefs-sumire.patch`, кладёт `MASTER.arm64.sumire` и `sumire_board.h`, собирает `MACHINE_CONFIGS=SUMIRE`.

Если SUMIRE падает: `bash tools/build-on-macos.sh base` — сборка немодифицированной базы, чтобы отделить наши правки от проблем окружения.

## Риски

| Риск | Что делать |
|---|---|
| Драйверы reims-vgpu рассчитаны на macOS 26.4+, на Ventura не загрузятся | скорее всего откат на программный дисплей; для сборки хватает |
| SDK 13 окажется слишком новым/старым для XNU 4903 | `--macos 14 --offline` (13–20 ГБ) или правки в MakeInc |
| Нет дисплея вовсе | `reims-ctl doctor`, опции вывода; в крайнем случае SSH (System Settings → Sharing → Remote Login) |
