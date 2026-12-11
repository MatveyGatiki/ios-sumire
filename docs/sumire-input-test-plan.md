# Xperia Z5 Dual · проверка ввода после загрузки экрана блокировки

Начать с заряженного телефона в fastboot. Проверенная сборка system и /var остаётся на устройстве. Запускать из корня рабочего каталога.

## Первый запуск: синтетический Home и тач

В отдельном окне PowerShell начать запись COM5 с новым именем журнала:

```powershell
& .\work\sumire-hfs\shell\capture-sumire-serial.ps1 -Output outputs\sumire-input-synthetic-boot.txt -StopOnDisconnect
```

Затем сверить серийный номер и временно загрузить образ:

```powershell
fastboot devices
fastboot -s BH900B4D55 boot outputs\sumire-input-synthetic.img
```

Сделать одну проверку после появления экрана блокировки. Если он не появился, учесть, что рабочий прогон передал первый кадр между 13-й и 14-й минутами. Запись COM5 можно оставить до отключения порта.

```powershell
rg -a -n -i 'synthetic input mode|DISPLAY HAND-OFF|LOCK SCREEN DETECTED|posted TOUCH_|posted HOME_|OP2 Buttons: posted key|queue full|unlocking to home|OP2 FB TL' outputs\sumire-input-synthetic-boot.txt
```

- Режим 2, затем Home и переход к сетке иконок на панели подтверждают, что программный Home проходит до интерфейса. Тач считать проверенным только при видимой реакции на программное касание или свайп.
- Если экран блокировки есть, но сообщений об отправке событий нет, сначала проверить условие запуска сценария и определение активной поверхности. Этот исход ничего не говорит о доставке событий.
- Если события поставлены в очередь, а реакции нет, проверить потребителя IOHID, уведомления очереди и обработку событий BackBoard. Строка posted подтверждает отправку, а не получение.
- Если COM5 отключился до экрана блокировки, результат по вводу не определён.

## Дальше по результату

При успешном синтетическом вводе следующий тест — ClearPad: отдельный чистый журнал, затем fastboot boot outputs/sumire-input-clearpad-probe.img. Синтетика там выключена. Эта сборка проверяет контроллер, но не пересылает физические касания. Для физических кнопок сначала сопоставить описание Xperia в Android/TWRP с маршрутом в XNU. GPIO OP2 относится к другой плате.

Контрольная сборка и полная запись успешной загрузки указаны в sumire-lockscreen-checkpoint.md.
## 10 декабря — обработка одиночной Home в iOS 12.5.7

OP2Buttons сообщает элемент Consumer/Menu, а пакет OP2 (Buttons и Digitizer) обнуляется и задаёт usagePage 0x0c, usage 0x40 и down. В Xperia BackBoard видит pressCount=0. В SpringBoard 16H81 метод emulateHomeButtonEventsIfNeeded: (0x10015bdb4) проверяет поля события и phase. В проверке down значение pressCount=1 само по себе ещё допускает эмуляцию. Эмулятор берёт maximumMultiplePressTimeInterval и ставит dispatch_after на главную очередь. Callback по 0x1003be934 сверяет поколение и sender; при более новом поколении того же sender устаревший callback пропускается. _terminateHomeButtonEventAtCount: (0x1003be814) для одного нажатия ведёт к performSinglePressUpActions. EMU eat up count:1 означает обработку отпускания эмулятором. Это ещё не подтверждает выполнение single-press action.

В sumire-op2-digitizer-multiread-run1.txt один sender 100000120 последовательно даёт EMU down count:1, eat up count:1, down count:2. В sumire-camera-pull-boot.txt зарегистрировано terminate with count:2. В проверенных текстовых журналах не найдено terminate with count:1. Причина пропуска или задержки конкретного одиночного callback пока неизвестна. Изменение одного pressCount или HID-дескриптора не обосновано. Для варианта с драйверным завершением сначала проверить ABI записи и точную фазу terminal в IOHIDEvent из 16H81; не переносить битовые поля более новой iOS по совпадению имён.
## Фаза Home в сборке 16H81

В IOHIDEventCreateWithBytes запись начинается после 28 байт заголовка и attributeLength и копируется в объект по +112. IOHIDEventGetPhase и SetPhase читают и пишут байт объекта +123: это +11 записи, старшие 8 бит rec.options, а при attributeLength=0 байт 39 пакета. IOHIDEventProcessorFilter из системного образа в обработчике начала ставит phase |= 1 и счётчик 1. ButtonEvent::createSyntheticEvent(bool) в ветке terminal ставит phase |= 4. Для rec.options это 0x01000000 и 0x04000000 соответственно. SpringBoard проверяет бит 0 результата GetPhase на down; при установленном бите возвращает false из emulateHomeButtonEventsIfNeeded:. Это выход из эмуляции, а не решение о разблокировке. Для проверки настройки штатного фильтра в бинарнике найдены PressCountTrackingEnabled и PressCountUsagePairs; факт подключения фильтра и значения этих свойств у OP2Buttons в живой системе пока не установлены.
## 16H81 — подключение фильтра к OP2Buttons

IOHIDEventProcessor::match (0x4d44) читает числовой QueueSize: отсутствие или ненулевое значение дают оценку 200. OP2Buttons в fable-final ставит 4096. open (0x57ec) переносит свойства сервиса в setPropertyForClient. PressCountTrackingEnabled должен быть kCFBooleanTrue; для keyboard при выключенном флаге filter пропускает обработку. PressCountUsagePairs — массив чисел, Home задаётся как (0x0c << 16) | 0x40. В исходнике OP2 нет обоих свойств, их буквальные имена также не найдены в ядре camera-pull и проверенном ADT. Пользовательские переопределения и фактический match этим не исключены. Вариант sumire-home-press-count.patch меняет свойства только у OP2Buttons. git apply --check прошёл на fable-final. Критерий проверки на Xperia — одна физическая камера, один sender, pressCount=1, наблюдаемое завершение серии и решение SpringBoard; результат перехода на рабочий стол проверяется отдельно. Таймауты и другие свойства, которые может задавать пользовательская часть, в патче не переопределяются.

## Физический Home v2 и следующий контроль

После одного полного щелчка BackBoard записал Began, через 1,628 мс Ended (downEvent:1), затем через 174,574 мс от начала физический up. На экране остались часы. В захваченном хвосте SpringBoard продолжил работу, явного действия одиночного Home не найдено. В строке Ended счётчик не печатается.

16H81 IOHIDEventProcessorFilter: конструктор (0x4200) обнуляет double/triple. Setter (0x4704–0x4718) читает CFNumber как long long в +0x50. FDEnter (0x6370–0x6404) сохраняет timestamp первого down и при нулевом double вызывает функцию завершения сразу. FUEnter не перезапускает окно. Timer::updateTimeout (0x7074–0x7080) умножает остаток на 1000 перед dispatch_time: свойства задаются в микросекундах. setMultiEventCount (0x600c) пишет HID-поле 0x30004. Значение свойств в живом процессе не считано.

Следующий вариант поверх v2 — sumire-home-double-timeout.patch, одно числовое свойство PressCountDoublePressTimeout = 350000. Это тестовое окно 350 мс от down. Для короткого щелчка ожидается Began → up → Ended. Сверять порядок и время в BackBoard, отдельно отметить решение SpringBoard и экран. Если Ended по-прежнему приходит сразу, проверить фактическое свойство сервиса и источник события до следующей правки.

## v3 — результат на Xperia

sumire-home-350ms-v3-run1.txt: один физический клик в окне UI locked, sender 0x100000120. Время BackBoard: Began 04:10:32.440074, up 04:10:32.618033 (+178 мс), terminal phase 0x4 timeout 04:10:32.781388 (+341 мс от Began). В v2 terminal был до up. Счётчик в строках Began/up по-прежнему 0, в terminal не указан. Пользователь видел часы; подтверждения single-press действия SpringBoard нет. Следующая проверка — значение поля в логгере BackBoard и передача завершённого события обработчику SpringBoard; повторный прогон с тем же таймаутом не требуется.

## ABI клавиатурного события 16H81

В dyld cache BackBoardServices форматирует счётчик из IOHIDEventGetIntegerValue(0x30004). Сравнение с 1 перед форматированием скрывает поле ровно при 1. Поэтому у terminal в v3 pressCount=1, а у исходных Began/up действительно 0. SpringBoard emulateHomeButtonEventsIfNeeded: на down сначала проверяет бит Began (0x10015be18), затем поле 0x30004 (0x10015be24). Наличие Began выводит из эмуляции раньше проверки счётчика.

IOKit 16H81: IOHIDEventCreateKeyboardEvent (0x1811404ac) выделяет запись 0x20 байт и задаёт байт объекта +140 равным 1. Для поля 0x30004 getter 0x181141e94 и setter 0x18114447c читают/пишут этот же байт. Запись начинается на +112, следовательно pressCount находится на смещении 0x1c внутри записи. OP2 IOHIDKeyboardRecord заканчивается сразу после down (размер 0x18), пакет с заголовком — 52 байта. Следующий тест: восстановить формат 32 байта и начальный count=1, обновить размеры пакета и static_assert, сохранить окно 350 мс. Проверять три события по отдельности и фактическое действие SpringBoard. Разблокировка этим разбором не доказана.

v4 run1: физический клик при UI locked. BackBoard Began 04:10:26.150690, up .371506, terminal .491360; форматтер опустил pressCount во всех трёх строках (=1). В 04:10:29.426142 idle timer начал сон, в .463155 SpringBoard записал Initial button down (state:Ended), в .618878 prepareToWakeForSource: home button. Завершённая разблокировка не зафиксирована. COM5 отключился в 11:57:05 по Москве; два дополнительных нажатия в файле не видны.
После переподключения COM5 прочитан буфер этой же загрузки: sumire-home-kbd32-v4-resume1.txt. В 04:11:45 триггер Mesa зарегистрировал menu button down и запустил таймер unlock/priming. Затем SpringBoard: Accelerated single press recognizer should not begin -- coversheet; Initial button up (state:Ended). Эти строки предшествуют серии 04:11:58–04:12:04. В ней минимум четыре чистых одиночных Home, но ответ на конкретный второй клик и UI unlocked не установлены.

## v4 — два маршрута Home в SpringBoard 16H81

Mesa menuButtonDown вызывает _startTimer (0x100164074). Берёт slowPressDuration и планирует BSTimer на главной очереди; блок 0x1004bced8 вызывает _timerFired. Это отдельный таймер от HID 350 мс. Ветвь menuButtonUp вызывает _evaluateUnlock (0x100165680); успешная ветвь проверяет состояние биометрического совпадения, таймера, отпускания и пальца и уведомляет mesaUnlockTriggerFired: (0x100165764).
Ускоренный распознаватель отдельно отказывает для CoverSheet (0x100160790). Обычный Normal single press up (0x100161234) вызывает _singlePressUp:, затем при подходящем состоянии performSinglePressUpActions (0x100161390). Там есть preflight, noteMenuButtonSinglePress, проверка proximity/idle, handlesHomeButtonSinglePresses и передача handleHomeButtonPress; возможные решения включают ignored because we don't unlock on button up (0x100161d2c) и CoverSheet handled it (0x1001621e8).
В двух захватах v4 строки Normal single press up, Received menu button single press и конкретная причина отказа обычного распознавателя не обнаружены. Initial button up — другая стадия. В серии после переподключения было четыре реальных клика по подтверждению пользователя. Точка следующей диагностики: решение обычного распознавателя Home и его зависимости, до входа в _singlePressUp:. Наличие диагностических строк зависит от уровня логирования.

## v4 — зависимости обычного одиночного Home

SBHBSinglePressUpGestureRecognizer не определяет собственных методов, родитель UIHBClickGestureRecognizer. SpringBoard привязывает singlePressUp: (0x1003bdac0). В _reconfigureGestureRecognizersForNewMaximumPressCount:oldMaximumPressCount: (0x1003bdfc4) при изменении максимума и новом значении >=2 одиночному up назначаются две зависимости requireGestureRecognizerToFail: — doublePressDown и doublePressUp (0x1003be228..244). При максимуме <2 зависимости снимаются. Равные старое и новое значения дают ранний выход. Диагностика GR config использует debug-уровень. В v4 строка new button definition для Home сообщает maximumPressCount=2; соседний maximumPressCount=1 относится к Lock. Состояния обоих двойных распознавателей в захватах не видны. Для singlePressUp: вызывается _singlePressUp:, который допускает state=3 (Ended/Recognized), затем при отсутствии признака длинного нажатия вызывает performSinglePressUpActions. Initial button up — другой callback.
Штатный диагностический переключатель: SBDefaults.localDefaults.hardwareDefaults.disableHomeButtonDoublePress (0x1003bd290..360); при true эффективный максимум становится 1. Проверка на той же v4 с сохранением всех HID-параметров позволит отделить зависимость от дальнейшей обработки. Перед применением установить домен и точный ключ на диске, исходное значение и способ отката; наблюдать изменение именно Home и Normal single press up. Имя Objective-C свойства само по себе не определяет plist-ключ. Применение настройки и её эффект на устройстве пока не проверены.

## Подтверждённый ключ одиночного Home (16H81)

SpringBoardFoundation: SBHardwareDefaults наследует SBAbstractSpringBoardDefaultDomain. Его init (0x1932dc72c) передаёт com.apple.springboard в _initWithDomain:. В _bindAndRegisterDefaults (0x1932dd820–0x1932dd870) свойство disableHomeButtonDoublePress связано с ключом SBDisableHomeButtonDoublePress и значением NSNumber(false) по умолчанию. Для теста значение — plist boolean true.
Целевой пользователь — mobile; путь /private/var/mobile/Library/Preferences/com.apple.springboard.plist. В двух доступных извлечённых копиях (системная: 5 ключей; парная SumireVar: 0) этот ключ отсутствует. Актуальный файл телефона может отличаться. При подготовке следующего прогона взять его с активного var, сохранить копию, поменять только один ключ, сохранить владельца и режим, перечитать результат. Работать при остановленном iOS, чтобы cfprefsd не затёр изменение. Откатить только этот ключ к его фактическому исходному значению. Подтверждение применения — maximumPressCount: 1 у representsHomeButton: YES (не у Lock); следом проверить Normal single press up / performSinglePressUpActions и экран.
Тест single-only применён к актуальному var из TWRP: исходный plist имел 29 ключей, диагностический отсутствовал. После добавления boolean true остальные значения сверены. Резервная копия outputs/sumire-var-before-home-single-v4.dmg, точный исходный plist outputs/home-single-v4/original.plist. SHA-256 всех 2 GiB на телефоне после записи совпал с проверенной копией: 8c1851f448181a020eb4e78ec03004a0502cf5e0e88cc06876ba05f30db8d3c8. Тот же v4 запущен временно через fastboot boot, журнал outputs/sumire-v4-single-only-run1.txt.
Результат single-only run1: Home maximumPressCount=1 (строка 8271). Единственный клик в окне: BackBoard Began 04:10:26.843743, up 04:10:27.064187, terminal 04:10:27.184605. Idle sleep 04:10:30.304612; SpringBoard Initial button down 04:10:30.343555 — спустя 3.500 с от Began и 39 мс после решения уснуть. Затем prepareToWakeForSource: home button. Пользователь видит часы. В проверенной части журнала Normal single press up не найден. Отключение double само по себе симптом не устранило. Следующий контроль: развести программное гашение по idle timer и обработку клика, с подтверждением состояния логического экрана на момент обработки.

## Полная цепочка Home и отдельная Power, v5

Продолжение single-only run1 исправляет ранний вывод о результате: строки 9605, 9611, 9613 подтверждают ordinary single press Ended, получение менеджером и отказ "ignored because we don't unlock on button up". В этой записи был один физический Home. В SpringBoard 16H81 _dontUnlockOnButtonUp (ivar entry 0x100a9d260) сбрасывается в 0x10015cec4 при начале обработки и устанавливается в 0x10015d470 на ветке wake, когда UI locked, экран выключен или засыпает и пробуждение ещё не начато. Отпускание читает флаг в 0x100161cd4..cdc. Биометрический match=0 зарегистрирован отдельно. Время между prepareToWakeForSource и подтверждением unblank по системным часам около 75 с в этом прогоне. Ориентироваться только по картинке невозможно.
OP2 milestone 19 и OP2Digitizer.cpp fable-final: первый Home для wake, затем отдельный Home для активного дисплея; исходник ждёт фиксированные 2200 мс после первого up. Sweet (NOTES.md boot 0060u) и Fajita (NOTES-FAJITA.md) имеют физический путь Power через PMIC. SweetHIDButtons публикует Power 0x0c/0x30, Menu 0x0c/0x40. Код Home-button-less профиля D22 относится к другой идентичности устройства.
Stock E6683 DTB: PM8994 SID0 power-on@800, pon-type 0, linux,code 116. Драйвер Sony qpnp-power-on.c: RT_STS=base+0x10, KPDPWR_N bit0. v5 опрашивает этот регистр в существующем цикле камеры, регистрирует стабильные фронты боковой клавиши в OP2Buttons. Камера по-прежнему отдельный 32-байтовый Consumer/Menu; синтетика выключена. Первая нажатая при старте Power не создаёт события. Исходники: work/sumire-hfs/shell/sumire-native-power-home.patch. Испытание: логический сон, боковая Power, подтверждённое SpringBoard unblank и положительный backlight, затем камера. Работа Power в iOS, реакция локскрина и предъявление кода или сетки иконок требуют проверки на железе. Запущен через fastboot boot: outputs/sumire-native-power-home-v5.img SHA256 9867b7dcc78fd9cae567a54c71c75d49a6cefb58b11c7aa5b75bbc861f271f8d. Журнал outputs/sumire-native-power-home-v5-run1.txt.
v5 на аппарате: BackBoard различает боковую Power (Lock 0x30) и полный спуск камеры (Home 0x40). SpringBoard: performSinglePressUpActions result: attempting unlock with home button source, затем state=UI unlocked. Пользователь подтвердил видимый рабочий стол. Позднее SBPowerDownController появился и был деактивирован. Полунажатие камеры не привязано к клавише iOS.
## v6 — первый совместный прогон тача, вывода и подсветки

Рабочий стол и меню выключения наблюдались на v5. Контрольная копия лежит в outputs/sumire-homescreen-v5-checkpoint.zip. Для временной загрузки v6 использовать outputs/sumire-touch-display-v6.img (SHA256 35cd132ad407cb42cbab839567227c811850c993ac4d1c372b7de948ec4111dd). Образ сверили с v5, ядро с результатом сборочной VM. В командной строке изменены только stouch=2 и op2fb_keepon=0. Аппаратный тест v6 ожидает подключения.

1. Включить запись COM5 до fastboot boot. На локскрине один раз провести пальцем и отпустить. Сверить mode/init и down/up с экраном. Если init ненулевой, сначала выяснить стадию отказа. Первая реализация передаёт один палец.
2. На рабочем столе коснуться иконки один раз. Отдельно оценить время реакции и артефакты в нижней трети. Сравнить строки PERF с v5. Среднее время обработки present в v5 около 6 мс, это только одна стадия.
3. Коротко нажать боковую Power, проверить гашение подсветки, затем нажать ещё раз и проверить возврат изображения. Сверить display off/on и Sumire WLED с фактической реакцией. Это проверка подсветки, полный suspend не реализован.

Результат v6 на Xperia 10 декабря. Владелец подтвердил автоматическое гашение экрана, блокировку боковой Power и пробуждение. COM5 зарегистрировал off=00 (7), on=80 (6). На локскрине удержание со сдвигом не дало down/up. ClearPad init=0, DATA1=7, DATA15=0xb. В v7 проверить первый callback, IRQ, уровень GPIO42, маску и сырые записи при удержании. Образ v6 для возврата: outputs/sumire-touch-display-v6.img.
