# Пункт управления и исходное исключение обоев в v50

16 декабря 2026 года, Москва. Временная загрузка v50-audio через
`fastboot boot` за 0,432 с. COM5 с 15:32:16 до 15:39:12.
Хранилище и пороги нагрева те же, что в [v49](sumire-v48-v49-ui.md).
Последняя сводка показывает 41028 КиБ RAM и `physical_writes=0`.
У 505 из 511 START фаза в первой четверти, шесть без опоры. После
пробуждения `mode=1 plan=1 phase=0`. В 35 срезах есть mediaserverd и
mediaremoted. Нажатий громкости на этой загрузке не было. В журнале
30 SIGABRT itunescloudd и один Preferences. Вариант control не запускался.

## Панель

После отпускания свайпа через 190,45 мс контроллер вернул `code=10`.
После задержки 420 мс плагин обошёл 266 представлений в SBControlCenterWindow.
Найдено 8 контейнеров модулей, 3 объекта класса ползунка, 2 доступных
слоя непрерывной заливки, 4 фона круглых кнопок. На фото владельца
появились фон плиток и две заливки. Остались прямоугольные узоры и
неровные пиксели вокруг скруглений. Наличие кнопок не подтверждает
работу радио, яркости, аудиомаршрута и остальных устройств.

## Выбор новых обоев

В срезах №28–30 Settings запрашивает превью. №33–34 содержат подготовку
модели альбомов. Во всех 16 срезах с Preferences не обнаружены процессы
с именами assetsd и photolibraryd. Основное свидетельство причины падения
содержится в исходном стеке исключения.

CoreFoundation 16H81 заполняет секцию `__cf_except_bt` в обработчике
`___handleUncaughtException`. После проверки UUID системного кеша ядро
разбирает список, оставляя только выровненные адреса из его исполняемой
части. Печать одной строки остановилась на 255-м байте и склеилась со
следующей строкой SIGABRT. Из заявленных 27 кадров восстановлены 19
полных, последний фрагмент отброшен. Метки tick и slide совпали. Для
воспроизведения на неизменённом журнале нужен флаг `--partial`.
В обычном режиме неполные записи отклоняются.

```sh
python -B tools/python/ui-stack.py "$CACHE" outputs/sumire-v50-audio-run1.txt --preferences-throw --partial
python -B tools/python/ui-stack.py "$CACHE" outputs/sumire-v50-audio-run1.txt --preferences-abort
python -B tools/python/sumire-ui-lab.py outputs/sumire-v50-audio-run1.txt --compact
```

Последовательность от интерфейса к исключению

1. `PUAlbumListViewController viewWillAppear:` и `_resetPreheating`.
2. `PHCachingImageManager stopCachingImagesForAllAssets`.
3. `PHCoreImageManager` запрашивает `PHPhotoLibrary photoLibrary`.
4. `PLPhotoLibrary initWithTransientContext:name:pathManager:` + 0x500.
5. `objc_exception_throw` и `__exceptionPreprocess`.

Адрес возврата без смещения равен 0x18e8b84b0. Перед вызовом в
0x18e8b84ac код 16H81 формирует исключение с постоянной причиной
«This application is not allowed to access Photo data.» Причина отказа
со стороны системы разрешений пока не установлена. Разрешения и личная
медиатека не изменялись. Старый сбой превью в SpringBoard относится к
другому пути.

## Воспроизведение

Четыре патча v50 применены поверх v49. OP2Metal v33 проверен с исходными
ресурсами v27-quiet. Хостовый тест `tools/host-tests/sumire-cf-trace-test.c`
подключает функцию `s50_parse_cf` из собранного exception.c как cf-host.inc.
Под ASan и UBSan проверены границы, обрыв, фильтрация и 12500 искажений.
Для обоих временных образов пройдены сверка содержимого и проверки
`tools/host-tests/sumire-boot-check.py 50 --negative`.

| Файл | SHA-256 |
|---|---|
| mach.development.sumire.ui50 | `a5b5c2faf5111e3debb3c8bc2ee8a5b27a3d773aeb76d09ee0d209bda03a5af5` |
| OP2Metal.v33 | `a45715971321bb65b54c101fa21cc01615660a46eb15917df0ad560fd0738e78` |
| audio.bin | `38c3fdf2c00c6a517b0d83ab87caddd016d50bb89810805690561ec7d2dea67f` |
| sumire-v50-audio.img | `18ef2e55cbec38f781b0639aaf1bc5e873fa84daebcd438412a923ac241fb2bc` |
| sumire-v50-control.img | `3658bbf18d8a9ca7f88cf9d920a4749eb0225e6aad4efc4ea8d9e6e1c95d6a42` |
| sumire-v50-audio-run1.txt | `1e3fb79a96fd192d98006574a3c353f45d97a952d7803ee319f084a923ebfa90` |
