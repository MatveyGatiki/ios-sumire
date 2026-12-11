# `securityd` и `CKException`

В полном прогоне `sumire-ios-crash-note-boot.txt` `libc++abi` дважды записала `terminating with uncaught exception of type CKException` перед `SIGABRT` (строки 960 и 1254). В аварийном потоке остаётся стек `libdispatch` и обработчика завершения. Исходный CloudKit-вызов к этому моменту отсутствует в стеке.

Статические кандидаты в `securityd` из iOS 12.5.7, адреса без ASLR основного Mach-O:

| Адрес инструкции | Путь | Вызов |
| --- | --- | --- |
| `0x100081b1c` | `CKKSViewManager makeCKContainer:usePCS:` | `+[CKContainer containerWithIdentifier:]` |
| `0x100081ba0` | тот же метод | `initWithContainerID:options:` |
| `0x1000c1ff4` | `OTContext makeCKContainer:` | `+[CKContainer containerWithIdentifier:]` |

Подписанный бинарник содержит `com.apple.developer.icloud-container-identifiers` с `iCloud.com.apple.security.keychain`, `com.apple.developer.icloud-services` с `CloudKit` и `com.apple.private.cloudkit.systemService`. Передачу этих entitlements в работающем порте предстоит проверить. Ни один из трёх статических кандидатов пока не связан с аварийным потоком.

Для точной локализации нужен backtrace при входе в `objc_exception_throw` внутри `securityd`. Сохранить `lr`, ID потока и кадры вызывающего кода. Сопоставить событие с последующим `CKException` и стендом ASLR этого процесса. Сценарий `work/sumire-hfs/shell/sumire-diagnostics.lldb` уже содержит эту точку.
