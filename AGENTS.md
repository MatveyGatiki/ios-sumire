# Agent instructions — ios-sumire

Порт iOS на Sony Xperia Z5 Dual (`E6683`, `sumire`, MSM8994 / Snapdragon 810, Adreno 430). Прочитайте `README.md` и `docs/plan.md` перед любой работой: шаг 0 выполнен, телефон не модифицировался, загрузчик заблокирован.

## Языки

- **Новый код — Rust**: загрузчики, инструменты, демоны, логика драйверов за тонким C/C++ шимом.
- **C или C++ только там, где Rust не может**: сам XNU, C++ интерфейсы IOKit, патчи существующего C/C++ кода, vendor ABI.
- **Python не используется в том, что запускается на устройстве**; только мелкие dev-скрипты.
- Переиспользовать (MIT, сохранять лицензии и авторство): `tools/op10tool` из [akshaynexus/iOSPlus10](https://github.com/akshaynexus/iOSPlus10), `tools/oneios-tool` и `runtime/` из [akshaynexus/OneiOS](https://github.com/akshaynexus/OneiOS).

## iOSOnAnd tracker

Статус порта должен жить на трекере iOSOnAnd (https://hackios.appaiproxy.com), репозиторий `OWNER/ios-sumire`, slug устройства **пока не создан** — Xperia Z5 в трекере отсутствует. После появления репозитория на GitHub:

```sh
node cli.mjs repo-add OWNER/ios-sumire --new-device "Xperia Z5 dual" --model sumire --soc "Snapdragon 810 (MSM8994)"
```

Следовать скиллу `iosonand-tracker` (`.claude/skills/iosonand-tracker/SKILL.md`; актуальная версия — https://hackios.appaiproxy.com/SKILL.md):

- держать `cli.mjs` вне репозитория (`~/.local/share/iosonand/cli.mjs`) и сверять sha256 перед запуском (последний известный: `3a9e6fa328df28b0227c047de01ac5c833464cf934ee26a75d7c2c6d9326cbe4`);
- один раз спросить, как обновлять трекер и релизные посты (`auto`, `ask`, `off` в `~/.config/iosonand/agent-prefs.json`);
- **всегда спрашивать и показывать файл и подпись** перед загрузкой любого изображения или видео, даже при `auto`;
- не публиковать персональные данные, vendor-файлы и ключи; писать только подтверждённое логом, снимком или запушенным документом.

## Честность

Только то, что показывает сборка, лог, фото или запушенный документ. Непроверенное — `unknown`. Никаких Apple-образов, IPSW, прошивок и vendor-файлов в репозитории. Достижения соседнего порта OnePlus 2 (iOS 12.5.7 до Home Screen) — это его claim; в нашем порте каждое утверждение подтверждается своим логом.
