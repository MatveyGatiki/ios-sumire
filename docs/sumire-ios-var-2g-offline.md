# Xperia Z5, анализ загрузки с `/var` на 2 ГиБ

## `securityd`

В аварийном стеке адрес `0x180088788` указывает на вход обработчика завершения рядом с `__cxa_bad_cast`. Кадр содержит адрес возврата с `0x180088784`, где стоит `bl`. Метка `__cxa_bad_cast+0x0` в отчёте символизации сама по себе не доказывает, что программа выбросила `std::bad_cast`.

Точки остановки по локальному dyld cache до прибавления slide текущей загрузки:

| Функция | VA | Что снять при входе |
| --- | --- | --- |
| `__cxa_throw` | `0x1800940ec` | PID/TID, `lr`, `fp`, стек и `x1` (указатель на RTTI) |
| `objc_exception_throw` | `0x18009f9c0` | PID/TID, `lr`, `fp`, стек и `x0` (объект исключения) |
| `__cxa_rethrow` | `0x1800943a4` | PID/TID, `lr`, `fp`, стек повторного выброса |

Остановки нужны только для процесса `securityd`. Для каждого события следует сопоставить TID с дальнейшим `abort`. При использовании программной ловушки требуется выполнить вытесненную инструкцию и продолжить обработку исключения штатно. Поддержка подключения отладчика к `securityd` на этой сборке ещё не проверена.

## SpringBoard и `profiled`

По адресу `0x183e03ad8` SpringBoard через `ManagedConfiguration` вызывает `checkInWithCompletion:` на прокси `publicXPCConnection`, созданном через `synchronousRemoteObjectProxyWithErrorHandler:`. Выше по стеку виден `checkInIfNeeded`. В launchd `profiled` объявляет `com.apple.managedconfiguration.profiled.public` и `com.apple.managedconfiguration.profiled`. Публичное имя согласуется с наблюдаемым вызовом. Сопоставление конкретного сообщения с Mach-портом этого сервиса ещё не получено.

Поток `profiled` входит в `SecItemCopyMatching` из `ManagedConfiguration` и ждёт синхронного ответа от `securityd`. Это видно непосредственно по `_securityd_message_with_reply_sync`.

## Keychain

На `sumire-ios-var-fresh-2g.dmg`, из которого установлен расширенный том, `Keychains` имеет `64:0` и `0755`. `keychain-2.db`, `-wal` и `-shm` имеют `64:0` и `0600`. WAL занимает 749 568 байт, сохранённый SHM пуст. Проверка временной копии базы вместе с WAL вернула `ok`, SQLite видит 179 страниц и 171 запись схемы. Каталог `keybags` в этом снимке отсутствует. В аппаратном логе есть `ENOENT` для `/private/var/keybags/usersession.kb`. Связь этого события с исключением `securityd` пока не установлена.
