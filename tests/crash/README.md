# Проверки формата и прототипа сбора

Собрать `tests/crash` через `xenolith-cli` с абсолютными путями проекта
и движка. Базовый набор запускается как `tests/run-checks.py suite crash`.
Фикстуры генерируются стендом. Опубликованные двоичные дампы для проверки
не требуются.

На Linux из корня репозитория:

```sh
crashtest="$PWD/tests/crash/stappler-build/x86_64-unknown-linux-gnu/debug/cc/crashtest"
python3 tests/crash/check-lldb.py "$crashtest"
```

Собрать тот же проект с `--target x86_64-pc-windows-msvc` и запустить
`crashtest.exe` под Wine. Windows-ветка дополнительно проверяет дампы через
`MiniDumpReadDumpStream` из системной DbgHelp.

## Фикстура для WinDbg

Запустить `crashtest.exe --emit-native-windows format.dmp` на Windows или в
Wine. Сохранить выведенные TID, PC и SP, созданный дамп и соответствующие
`crashtest.exe` и `crashtest.pdb` из каталога `debug/cc`. Дамп содержит
синтетический код исключения и реальный контекст вызова из PE. Его запись RSDS
берётся из PE той же сборки.

При финальной приёмке на Windows проверить дамп через DumpChk и открыть в
WinDbg. Настроить путь к локальным PE и PDB. Сверить TID, PC и SP командами
`~`, `.ecxr` и `r`. Проверить загрузку точной PDB через `lmv m crashtest`,
символ упавшего кадра через `k` и доступность памяти стека через `dq @rsp L4`.

## Прототип сборщика Linux

```sh
python3 tests/crash/check-collector.py
```

Стенд проверяет чтение маркера из памяти своего дочернего процесса, обычное
освобождение потоков, отказ при запрете захвата, конкуренцию с отладчиком,
выход сборщика и его тайм-аут после остановки потоков. Управляющий поток цели
остаётся активным и подтверждает, что оба рабочих потока продолжили выполнение.
Сценарий использует штатную конфигурацию Linux и требует разрешённого `ptrace`
для собственных тестовых процессов. Его запускают отдельно от `full`.

## Реальные падения Linux/glibc

```sh
python3 tests/crash/check-capture.py "$crashtest" --lldb lldb
```

Штатный вход запускает тот же бинарник в служебной роли. Проверка использует
изолированный каталог и отключает системные core-файлы дочерних процессов.
Сценарии сравнивают сигнал завершения, потоки, маркер стека и наличие одного
файла с правами 0600. При отказе доступа, завершении или тайм-ауте сборщика
проверяется аварийный минимум. Базовые сценарии включены в `suite crash`.
Опция LLDB добавляет независимое чтение реального снимка.

Для своего приложения задайте `APPCONFIG_CRASH_DUMP_MODE := mini` в Makefile
или запустите его со `SPRT_CRASH_DUMP_MODE=mini`. Каталог по умолчанию
находится в `AppData/crash-dumps`. Явный каталог задаётся абсолютным путём и
должен принадлежать пользователю приложения с правами доступа владельца.
Приложения с собственным `main` вызывают `sprt::tryRunSelfRole` до
инициализации. Режим `full` сохраняет карту и доступную память процесса.
По умолчанию `mini` ограничен 8 МиБ и 2 секундами, `full` — 512 МиБ и
10 секундами. Переопределения действуют через `SPRT_CRASH_DUMP_MAX_BYTES`
и `SPRT_CRASH_DUMP_TIMEOUT_MS` или соответствующие ключи appconfig.

## Полный дамп и символы

Соберите `utils/xldump` через `xenolith-cli`. Для архивируемого приложения
задайте `CRASH_SYMBOLS=1` при его обычной сборке. Например, для release
стенда на x86-64 из корня репозитория:

```sh
CRASH_SYMBOLS=1 xenolith-cli build "$PWD/tests/crash" --engine "$PWD" --release
exe="$PWD/tests/crash/stappler-build/x86_64-unknown-linux-gnu/release/cc/crashtest"
xldump="$PWD/utils/xldump/stappler-build/x86_64-unknown-linux-gnu/debug/cc/xldump"
symbols="$(mktemp -d)"
python3 utils/xldump/archive-symbols.py "$symbols" "$exe"
python3 tests/crash/check-full.py "$exe" "$xldump" --symbols "$symbols" --lldb lldb
```

Для отдельной проверки реальной записи за границей 4 ГиБ передайте
`--large`. Для прогона на 64, 128 и 256 МиБ передайте `--bench`.
Быстрые проверки режима, страниц за концом файла, публикации резервного
дампа и очистки входят в `suite crash`.

## Приёмка демостенда Xenolith

На Linux/glibc соберите `tests/window` с `CRASH_SYMBOLS=1`,
`APPCONFIG_CRASH_DUMP_MODE=mini` и `--release`. Запустите `testapp --headless`
из `tests/window` с отдельным сокетом инспектора и приватным
`SPRT_CRASH_DUMP_DIR`. После первого показанного кадра команда `quit`
должна завершить приложение с кодом 0 без снимка.

Для второго запуска задайте `XL_CRASH_TEST=1`. После первого кадра вызовите
`crash-demo` через команду инспектора `invoke`. На x86-64 ожидается `SIGILL`
и один файл `.dmp` с правами `0600`. Проверьте `crashDemo` в стеке
`xldump` с символами той же сборки и сравните PC/SP с LLDB. Чтобы проверить
`full`, задайте режим через `SPRT_CRASH_DUMP_MODE` и при необходимости увеличьте
`SPRT_CRASH_DUMP_MAX_BYTES`. При исчерпании бюджета ожидается `partial`.
[Подключение к инспектору](../window/README.md#talking-to-the-socket).

## Реальные падения Windows x64

Соберите `tests/crash` и хостовый `utils/xldump` через `xenolith-cli`.
Для release добавьте `CRASH_SYMBOLS=1` и `--release` к сборке стенда.
Выберите каталог сборки в `win` и запустите из корня репозитория:

```sh
win="$PWD/tests/crash/stappler-build/x86_64-pc-windows-msvc/debug/cc"
xldump="$PWD/utils/xldump/stappler-build/x86_64-unknown-linux-gnu/debug/cc/xldump"
symbols="$(mktemp -d)"
python3 utils/xldump/archive-windows-symbols.py "$symbols" "$win/crashtest.exe" "$win/crashtest.pdb"
python3 tests/crash/check-windows.py "$win/crashtest.exe" "$xldump" --symbols "$symbols"
```

Стенд проверяет 32-битный статус завершения, доступность потоков и памяти,
ограничение размера, аварийный снимок при потере сборщика и возобновление
рабочего потока перед вызовом предыдущего фильтра. DbgHelp читает потоки
реальных снимков. `abort()` и стандартный `std::terminate()` SPRT под Wine
дают `STATUS_ILLEGAL_INSTRUCTION`. При прогоне release под Wine можно передать
`--allow-wine-overflow-skip`. Стенд подтверждает пропуск трассой Wine, когда
Wine завершает поток в `virtual_setup_exception` до вызова SEH-фильтра.
Переполнение стека рабочего потока входит в нативную приёмку.
Захват рассчитан на исключения, дошедшие
до верхнего SEH-фильтра. Fail-fast и принудительное завершение его обходят.
Если приложение устанавливает собственный верхний фильтр, установите его
до инициализации SPRT, чтобы SPRT продолжил обработку через него.

Для финальной проверки используйте реальный снимок из `--supervise-windows write`
при заданных `SPRT_CRASH_DUMP_MODE` и `SPRT_CRASH_DUMP_DIR`. Сохраните точные
EXE и PDB того же билда. Выполните проверки WinDbg из раздела выше.
Для запуска внутри AppContainer соберите отдельный экземпляр стенда с
`APPCONFIG_APP_PATH_COMMON=3`. На Windows проверьте допустимый и запрещённый
запуск сборщика, завершение при подключённом отладчике и контрольные адреса
полного дампа.

DumpChk, CDB и пакетный WinDbg работают из SSH-сессии. На проверенном хосте
AppContainer запускался из активной консольной сессии пользователя через
временную задачу планировщика. Для проверки отказа создайте Windows Job
с лимитом в два процесса и запустите в нём экземпляр стенда в приостановленном
состоянии. После возобновления два места займут запускатель и приложение в
AppContainer. Отказ в запуске сборщика должен дать один аварийный дамп с
исходным кодом исключения.

## Реальные падения Android

Вариант стенда использует обычные JNI и NativeActivity. Соберите нативную
библиотеку через `xenolith-cli`, затем упакуйте APK инструментами Android SDK.
Для release используйте `--release`, `APPCONFIG_CRASH_DUMP_MODE=full` и путь
`release/ndk-build/obj/local`. Для сборки с отключённым захватом задайте `off`.

```sh
export ANDROID_NDK_ROOT="$HOME/Android/Sdk/ndk/29.0.14206865"
sdk="$HOME/Android/Sdk"
jdk="$HOME/Android/android-studio/jbr"
out="$(mktemp -d)"
APPCONFIG_CRASH_DUMP_MODE=mini CRASH_SYMBOLS=1 NDK_ABIS="x86_64 arm64-v8a" \
  xenolith-cli build "$PWD/tests/window" --engine "$PWD" --target unknown-ndk-linux-android -j1
obj="$PWD/tests/window/stappler-build/unknown-ndk-linux-android/debug/ndk-build/obj/local"
python3 tests/crash/package-android.py "$obj" "$out/fixture.apk" \
  --sdk "$sdk" --ndk "$ANDROID_NDK_ROOT" --java "$jdk" --debuggable
python3 utils/xldump/archive-symbols.py "$out/symbols" "$obj/x86_64/libapplication.so"
xldump="$PWD/utils/xldump/stappler-build/x86_64-unknown-linux-gnu/debug/cc/xldump"
python3 tests/crash/check-android.py "$out/fixture.apk" "$xldump" "$out/results" \
  --adb "$sdk/platform-tools/adb" --serial emulator-5554 --mode mini --symbols "$out/symbols"
```

Упаковщик включает тестовый провайдер только в APK стенда, создаёт ключ
для этой папки и проверяет zipalign для страниц 16 КиБ. Скрипт проверок
очищает данные пакета `org.stappler.xenolith.gui.crashfixture` перед
каждым случаем. Сохраняйте APK, результаты, точные ELF и архив по Build ID.

Локальный снимок включает упавший поток и потоки, зарегистрированные через
SPRT. Для них используется `SIGURG` с коротким бюджетом удержания. При
занятом или заблокированном сигнале результат помечается `partial`.
Идентификаторы модулей берутся из ELF, загруженных при инициализации
захвата. В режиме `full` приложение запускает закрытую службу
`:sprt_crash`. Ей нужен штатный доступ к памяти и потокам, а приложению
нужен pidfd службы для ограниченного ожидания. Если проверка доступа не
проходит, используется локальный снимок со статусом `partial`.

На штатном x86_64-эмуляторе Android 35 с SELinux Enforcing проверены
`off` и debug `mini`. Подписанный release APK запустил службу в режиме
`full` и сохранил локальные `partial`. В обоих вариантах `xldump`
восстановил кадры с функциями и строками из ELF. Проверку `full` с разрешённым
доступом и освобождение потоков при гибели службы выполнить на устройстве
ARM64 с целевой ROM после общей приёмки демостенда.
[Порядок приёмки с ROM](../../crash-dump-plan.md#8-приёмка-с-rom).

## macOS

Локальный Mach-сборщик поддерживает `mini` на ARM64 и x86-64. По умолчанию
захват выключен. `APPCONFIG_CRASH_DUMP_MODE` и `SPRT_CRASH_DUMP_MODE` принимают
`off`, `mini`, `full`. Если каталог не задан, рантайм создаёт `crash-dumps` в
AppData, в том числе внутри контейнера sandbox. Для явного пути нужен
существующий каталог владельца с правами `0700`. Файлы создаются с правами
`0600`. Бюджеты по умолчанию составляют 8 МиБ и 2 секунды для `mini`, 512 МиБ
и 10 секунд для `full`. Их переопределяют `SPRT_CRASH_DUMP_MAX_BYTES` и
`SPRT_CRASH_DUMP_TIMEOUT_MS`.

`full` запускает тот же бинарник с внутренней ролью коллектора. Доступ к
целевому task port зависит от подписи и решения macOS. Тестовый профиль
`developer` подписывает временную копию приложения с `get-task-allow` и
`com.apple.security.cs.debugger`. Для Hardened Runtime без разрешения
отладки и для App Sandbox `full` даёт локальный `partial`. При разрешённом
task port результат содержит карту VM и захваченные диапазоны. Дамп с
достигнутым лимитом, отсутствующими читаемыми страницами или неполным списком
потоков также помечается `partial`. Чтение отображений ввода-вывода IOKit
исключено. В обоих режимах исходный сбой возвращается macOS, включая
системный отчёт `.ips` там, где он разрешён.

Соберите стенд и CLI на Mac. Для release добавьте `--release` и сохраните
`CRASH_SYMBOLS=1`, чтобы получить DWARF 4 и dSYM. Для Rosetta соберите стенд
с `x86_64-apple-macosx` и запустите скрипт с `--arch x86-64`.

```sh
target=aarch64-apple-macosx
CRASH_SYMBOLS=1 xenolith-cli build "$PWD/tests/crash" --engine "$PWD" --target "$target"
xenolith-cli build "$PWD/utils/xldump" --engine "$PWD" --target "$target"

app="$PWD/tests/crash/stappler-build/$target/debug/cc/crashtest.app"
exe="$app/Contents/MacOS/crashtest"
xldump="$PWD/utils/xldump/stappler-build/$target/debug/cc/xldump.app/Contents/MacOS/xldump"
symbols=$(mktemp -d)
python3 utils/xldump/archive-macos-symbols.py "$symbols" "$exe" "$exe.dSYM"
python3 tests/crash/check-macos.py "$app" "$xldump" "$symbols" \
  --arch aarch64 --lldb lldb --system-report
```

Архиватор проверяет совпадение UUID и архитектуры Mach-O и dSYM. Он кладёт
каждый срез в `.uuid/<uuid>/image` и `.uuid/<uuid>/symbols`. Этот архив
используется командой `xldump stack <dump> --symbols <archive>` на любых
хостах, где собран CLI. В `info` код и флаги исключения соответствуют Mach,
а строки `signal`, `si_code` и `address` сохраняют исходные данные POSIX.

Скрипт подписывает копии ad-hoc, проверяет исходный сигнал, переполнение
стека, предыдущий обработчик, LC_UUID и строки dSYM, сравнивает PC с LLDB и
читает контрольную страницу в широком дампе. При остановке или гибели
сборщика предыдущий обработчик проверяет, что другой поток продолжил
исполнение. На Mac без допуска к task port можно проверить локальные
профили с `--skip-developer`.

На macOS 26.3.1 проверены debug и release для ARM64 и x86-64 под Rosetta.
Во всех четырёх сборках тесты подтвердили `.ips`, PC/SP в LLDB, строки dSYM,
контрольную страницу из широкого дампа и выход при отказе сборщика. В
отдельном прогоне ARM64 записан дамп со статусом `full` и прочитан диапазон
из блока `Memory64ListStream` за границей 4 ГиБ.
