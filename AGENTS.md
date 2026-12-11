# Правила работы над портом

## iOSOnAnd tracker

Страница телефона: https://hackios.appaiproxy.com/device/xperia-z5-dual
Репозиторий: `MatveyGatiki/ios-sumire`, телефон `xperia-z5-dual`.

Следовать skill `iosonand-tracker` (`.claude/skills/iosonand-tracker/SKILL.md`;
свежая версия — https://hackios.appaiproxy.com/SKILL.md):

- `cli.mjs` держать вне репозитория (`~/.local/share/iosonand/cli.mjs`),
  перед запуском читать и сверять sha256;
- режим обновлений выбран владельцем: **ask** — показывать точные команды и
  текст, выполнять только после «да» (`~/.config/iosonand/agent-prefs.json`);
- изображения и видео — спрашивать отдельно каждый раз и показывать файл с
  подписью, даже если обновления разрешены;
- никаких личных данных (IMEI, серийники, MAC), вендорных файлов и ключей;
- писать только то, что видно в логе, снимке или опубликованном документе;
  непроверенное остаётся `unknown`.

## Язык

Документация, комментарии в коммитах и ответы — по-русски. Идентификаторы,
имена файлов и код — как принято в источнике, без перевода.

## Импорт кода вместо переписывания

Сначала Cargo, потом ссылки, только в конце — новый код:

1. Популярные крейты crates.io для форматов и протоколов (`uefi`,
   `android-sparse`, `lzfse_rust`, `lzma-rs`, `flate2`, `plist`, `object`,
   `goblin`, `gimli`, `addr2line`, `ureq`, `clap`).
2. Крейты из `akshaynexus/OneiOS` — git-зависимостью с пином на коммит
   (`oneios-image`, `oneios-imagebuild`, `oneios-ios`, `oneios-sym`,
   `oneios-ksym`, `oneios-log`, `oneios-a64`, `oneios-phone`, `oneios-kernel`,
   `oneios-prelink`, `onebridges`, `oneencoder`, `xh-core` и остальные).
3. Готовые CLI — `cargo install --git`: `op10tool`
   (`akshaynexus/iOSPlus10`), `oneios-tool` (`akshaynexus/OneiOS`).
4. Только если ничего из этого не покрывает задачу — новый Rust-код
   (загрузчики, UEFI-приложения на `uefi`, хостовые инструменты, драйверная
   логика за тонким C/C++-шимом).

C/C++ только там, где Rust не может: сам XNU, C++-интерфейсы IOKit, правки
существующего C/C++-кода, вендорные ABI. Python — только в dev-скриптах, не в
том, что едет на телефон.

Лицензии и авторство: GPL-код (Linux `rmi4`, `bcmfmac`, `msm` DRM, Mesa) —
только справка, не копирование; каждый перенесённый фрагмент — с источником в
коммите.

## Сборка

Дерево XNU и сборка — на `reims-ctl` (macOS VM, `ssh -p 10090 matthew@127.0.0.1`),
из `~/xnu-work/xnu-diagnostic`. Здесь, в репозитории, — патчи и снимки того,
что собрано. Перед правкой файла дерева снять его копию в `kernel/snapshots/`.
