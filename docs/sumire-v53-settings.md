# Встроенные обои в Настройках, v53

16 декабря 2026 года, Xperia Z5 Dual. Владелец подтвердил прежний вылет
при выборе новых обоев и сообщил о сбое «Фото». Журнал
`outputs/sumire-v53-audio-run1.txt` фиксирует два SIGABRT Preferences
и один MobileSlideShow. Для SpringBoard таких завершений нет.

## Что открылось на телефоне

В срезе №30 виден вызов `WallpaperController init` из
`PSListController controllerForSpecifier:`. В №33 видны
`WallpaperController _pushAlbumListTableViewController`,
`WallpaperAlbumListTableViewController` и `PUAlbumListViewController`.
В обоих исключениях совпадают все 16 кадров. Стек ведёт от появления
списка альбомов к `PLPhotoLibrary initWithTransientContext:name:pathManager:`
+ 0x500. Здесь iOS сообщает об отказе доступа к данным Фото.
[Разбор причины в v50](sumire-v50-stills.md).

В журнале нет `Sumire stills ready` и `V53 wallpaper event=`.
Ни декодирование, ни превью нового модуля на аппарате не проверены.
В 20 срезах с Preferences не зарегистрирован процесс assetsd.
Исполняемый файл и LaunchDaemon присутствуют, профиль запуска
не отключает эту службу. У MobileSlideShow подтверждён SIGABRT, исходный
стек этого процесса в v53 не собирался. Равенство причин не доказано.

## Почему правка списка не сработала

В сборке 16H81 метод `-[PSUIPrefsListController specifiers]` в обычном
режиме берёт встроенный словарь `_Settings` и делает mutableCopy.
В кеше это ссылка 0x1b92a32c8 на постоянный объект 0x1b557ae10.
В массиве items хранится строка Wallpaper. Правка внешнего
Settings.plist не меняет встроенный объект. В следующей сборке
проверяется точка входа самого пакета Wallpaper.

## Состав и проверки

Кнопка в Пункте управления и код работы с обоями из OP2Metal удалены.
В отдельной копии v49 изменено поле bundle одной из 58 строк
Settings.plist. Сверены все 82 файла системного Wallpaper.bundle.
Модуль W2 использует исходные локализации, системную сетку и декодирование
ImageIO в BGRA. Он ссылается на экспортируемое поле
`PSListController._specifiers`, которое контроллер очищает при перезагрузке
списка. Вариант W1 с отдельным массивом остался на стенде.
На macOS проверены 19 пар файлов. У 37 из 38 декодированных картинок
есть ненулевые цветовые компоненты. Один исходник ожидаемо чёрный.

Запуск `fastboot boot` занял 0,441 с. Запись COM5 с 17:08:44 до 17:12:15
по Москве. Журнал подтверждает 324 блока, `mode=3 var_ram_mib=96 persistent=0`,
11 отчётов с `physical_writes=0`, в последнем занято 41060 КиБ.
Максимум в строках теплового ограничения 77 °C. Обработан 51 полный срез.
Панель открылась через 197,16 мс, 8 контейнеров, 3 регулятора, 2 заливки.
У itunescloudd 13 аварийных завершений. Образ control на телефоне не запускался.

Временный профиль воспроизвёл 6 ГиБ тестового тома побайтно.
Контрольная сумма копии `ab67b51e3ff460a547d315c2f3084c3f9713da2a9a924c79194927d142dac38e`.
Для XNU прошли тесты разбора стека, временного хранилища и 4208 чтений
против копии. Проверены оба загрузочных образа, в том числе отказ на
несовместимой версии, устаревшем профиле и повреждениях.

```sh
python -B tools/host-tests/sumire-boot-check.py 53 --negative
python -B tools/python/sumire-ui-lab.py outputs/sumire-v53-audio-run1.txt --compact
python -B tools/python/ui-stack.py "$CACHE" outputs/sumire-v53-audio-run1.txt --preferences-throw
python -B tools/python/ui-stack.py "$CACHE" outputs/sumire-v53-audio-run1.txt 30 --through 34 --thread 'Preferences t0'
```

| Файл | SHA-256 |
|---|---|
| mach.development.sumire.ui53 | `185642ce86ec628b1723dcf3ce98f4fd529fff437562b9d54275c9baab3e72dc` |
| OP2Metal.v36 | `079ff3f5e82c95d077107cfae14e30cba59ec258d238573c99dca81a887bcc9c` |
| audio.bin | `32b38947582a6571d6b2d16f5a10d7b7389755e8141d1811fe968f37be0043f0` |
| sumire-v53-audio.img | `8c94e6b13e73e9c55787929c7033a6a08e5234c0c83e570c0e30408997556939` |
| sumire-v53-control.img | `b7c89adb01aac049e03399c1d00d0ddb5e07f114f3f90dc6655f685fe4a64ab5` |
| sumire-v53-audio-run1.txt | `67fdd3b1286c41a549050259e21c1fe393957dfa626eb241edef0ec419202588` |
| SumireWallpaper W2 | `11be2cbc92159e54feefc3f0e0b30c97da67271054cad9bea0c5318993777836` |
