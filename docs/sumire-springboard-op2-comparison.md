# Запуск SpringBoard на OnePlus 2 и Xperia Z5 Dual

Оба прогона используют iOS 12.5.7 16H81 (iPhone 6 Plus). Эталон OnePlus 2 — аппаратный Milestone 19 с CPU-рендерингом. Рецепт подготовки сравнивался по доступной версии Veerhooda/iOS в VM. Документированный Milestone 19 и текущий рецепт не считаются побайтово одним образом.

| Этап | OnePlus 2 | Xperia |
|---|---|---|
| XNU → HFS → launchd | launchd запускает системные службы | Ядро монтирует system и отдельный записываемый /var. Запуск launchd, backboardd и SpringBoard подтверждён |
| Службы и первый запуск | Рецепт задаёт migration/FrontBoard, настройки Setup и launchd. LaunchServices строит базу при первом запуске | Миграционные plist, контейнеры, disabled.plist и FrontBoard были перенесены. База фактически построилась и открылась повторно, SpringBoard зарегистрировал приложения |
| Настройки Setup и BackBoard | Рецепт задаёт SetupDone, watchdog-параметры, hideAppleLogoOnLaunch и CA_BACKDROP_SCALE | Перенос prefs целиком изменил видимость яблока, но эксперимент одновременно сбросил базу. Скрытие оверлея через prefs не подтверждает старт интерфейса |
| SpringBoard и dyld | Текущий рецепт правит три метода SpringBoard, затем добавляет ранний возврат CFRelease для NULL | Все четыре участка системного образа содержат штатные байты. Сборщик Xperia отключает tweak_activation целиком, а OP2 вызывает обе функции из неё |
| Сцены и рендеринг | backboardd и SpringBoard отдают Lock Screen через IOSurface/AppleCLCD. Эталонный первый кадр 1242×2208, bpr 5120, nz≈618 | Есть hand-off на surface 2 с такой же геометрией и stride. Первые presents имеют nz≈456, пользователь видит яблоко. После создания Wallpaper процесс многократно завершается с SIGTRAP |
| Ввод | Home и синтетический HID используются после появления часов для перехода к Home Screen | Ввод не нужен для воспроизведения SIGTRAP или вывода первого экрана. В текущем тесте он не исследовался |

## Побайтовое сравнение

Проверено read-only на sumire-ios-op2-system.dmg в VM. Локально извлечённый dyld cache совпал в проверяемых местах.

| Участок | Xperia | Текущий рецепт OP2 |
|---|---|---|
| dyld cache 0xdb0d88 | 40 03 00 b4 — ветка для NULL к ловушке | 40 00 00 b4 — ветка на уже существующий ret по 0xdb0d90 |
| dyld cache 0xdb0e04 | 20 00 20 d4 — BRK #1 | Те же байты, ловушка сохранена |
| SpringBoard 0x2182c | 08 53 00 90 01 95 44 f9 | isInSetupMode возвращает NO |
| SpringBoard 0x2c587c | fd 7b bf a9 fd 03 00 91 | brickedDevice возвращает NO |
| SpringBoard 0x2c58a0 | f4 4f be a9 fd 7b 01 a9 | lockdownState возвращает 2 |

В Xperia PC после вычитания slide равен 0x180db0e04. Это адрес ловушки CFRelease, а LR 0x1932f8a28 попадает в SBFStaticWallpaperView. Первый проверяемый вариант — перенести только ранний возврат CFRelease и сохранить контрольный /var. У трёх правок SpringBoard есть конкретные назначения, но лог не связывает их отсутствие с этим SIGTRAP. Какой объект пришёл пустым и что будет после прохода этой точки, ещё не установлено.

В текущий тест не стоит включать повторный перенос обоев, сброс LaunchServices, HID и включение Metal одновременно. Обои оставили тот же PC/LR. OP2 впервые показал часы без цветных обоев и в CPU-режиме. У Xperia остаётся проверить фактический кадр после устойчивого запуска SpringBoard и события снятия Boot UI. Расхождение во flush cadence (Xperia 1 vsync, эталон 4) само по себе не объясняет пользовательский SIGTRAP.

Источники: Veerhooda/iOS tools/mkop2root.py, docs/HOW-IT-BOOTS.md, docs/milestone-19-lockscreen-homescreen-verified.md, docs/milestone-20-soak-and-wallpaper-verified.md. Xperia: work/sumire-hfs/shell/prepare-op2-system.sh и outputs/sumire-ios-op2-wallpaper-only-boot.txt.
## После выхода на локскрин — проверка Home

В прогоне `sumire-camera-pull-boot.txt` полный спуск камеры доходит до SpringBoard. Перед выбором `SBHomeButtonPressSpeedMesaUnlockTrigger` SpringBoard сообщает `Retrieving resting unlock: 0`. В проверенном исходном снимке /var нет явного переопределения HomeButtonType в CacheExtra. Значение настройки во время исполнения и выбор триггера на эталонном OP2 остаются неизвестными.

SpringBoard сам считает клики для sender 100000120. Первый down обрабатывается как возможное пробуждение. В 04:15:11.953 обработчик запускает таймер, а в 04:15:15.115 контроллер локскрина принимает двойное нажатие. В той же последовательности SpringBoard сообщает `First down to last up processed in 74.5198s`, затем на отпускании пишет `not unlocking`, match=0, timer fired=0. 74,5 секунды — интервал по отчёту SpringBoard. По нему нельзя установить длительность физического нажатия или причину задержки.

В Milestone 19 OP2 после пробуждения следует отдельный Home на уже активном экране. Пакет Consumer Menu (0x0c/0x40) совпадает по формату. Включение HomeButtonType=2 относится к более позднему эксперименту с жестами. Для следующего сравнения нужны два изолированных клика с привязкой к физическому down/up, решению SpringBoard о пробуждении и последующему решению о single/double press, показе ввода кода или переходе на рабочий стол.

