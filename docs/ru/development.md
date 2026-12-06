# Сборка и тесты

[日本語](../development.md) · [English](../en/development.md) · **Русский**

Настольная версия рассчитана на Windows x64. Проверенный комплект — CMake 3.25 или новее, Ninja, Qt 6.12.0 с Widgets и LinguistTools и MinGW-w64 15.1.0 x64 из того же комплекта Qt. Убедитесь, что CMake и Ninja доступны в PowerShell.

## Настольное приложение

При стандартной установке Qt в `C:\Qt` выполните команды из корня проекта. Первая собирает Debug и выполняет зарегистрированные тесты. Вторая делает то же для Release и затем открывает приложение. Для нативных проверок клавиатуры нужен активный рабочий стол Windows.

```powershell
.\scripts\build.ps1 -Configuration Debug
.\scripts\build.ps1 -Configuration Release -Run
```

Для другого каталога установки передайте скрипту параметры `-QtRoot` и `-MingwRoot`. Собранное приложение находится в `build/release/bin/adw.exe`.

## Библиотеки и тесты без Qt

При доступном C++20-компиляторе и Ninja этот набор можно собрать отдельно. Команды запускаются из корня проекта.

```powershell
cmake -S . -B build/portable -G Ninja -DADW_BUILD_DESKTOP=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build build/portable --parallel 4
ctest --test-dir build/portable -j 1 --output-on-failure
```

Учебные записи и DBC для основного набора лежат в [samples](samples.md). Приёмочные сценарии с внешними автомобильными файлами регистрируются отдельно при наличии соответствующих входов.

[К описанию проекта](README.md)
