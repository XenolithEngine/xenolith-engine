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
