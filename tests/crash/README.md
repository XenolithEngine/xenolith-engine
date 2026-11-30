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
