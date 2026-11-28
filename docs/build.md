# Сборка и разработка

[К описанию проекта](../README.md)

## Требования

- Компилятор C++20 с поддержкой календарного API `std::chrono`.
- CMake 3.24+, Ninja.
- Boost 1.83+, SQLite3, libcurl, OpenSSL Crypto и поддержка потоков.
- pkg-config для сборки в MinGW и Linux.

Все библиотеки и инструменты должны принадлежать одной среде сборки. На Windows используется MSYS2 UCRT64; смешивать библиотеки UCRT64, MINGW64, MSYS и MSVC не следует.

## Windows

В терминале MSYS2 UCRT64 установите зависимости:

```bash
pacman -S --needed mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,pkgconf,boost,curl,sqlite3,openssl}
```

В корне репозитория:

```bash
cmake --preset UCRT64-Debug
cmake --build cmake-build-ucrt64-debug
ctest --test-dir cmake-build-ucrt64-debug --output-on-failure
```

Для запуска исполняемых файлов каталог `bin` выбранной среды UCRT64 должен быть доступен через `PATH`.

### CLion

Создайте набор инструментов MinGW с именем `MSYS2 UCRT64` в **Settings → Build, Execution, Deployment → Toolchains**. Для установки MSYS2 по стандартному пути используются следующие параметры:

| Параметр | Значение |
| --- | --- |
| Toolset | `C:\msys64\ucrt64` |
| CMake | `C:\msys64\ucrt64\bin\cmake.exe` |
| Build Tool | `C:\msys64\ucrt64\bin\ninja.exe` |
| C Compiler | `C:\msys64\ucrt64\bin\gcc.exe` |
| C++ Compiler | `C:\msys64\ucrt64\bin\g++.exe` |
| Debugger | Bundled GDB |

Откройте каталог проекта и импортируйте профиль `UCRT64-Debug` из `CMakePresets.json`. При необходимости включите профиль в настройках CMake и выполните **Reset Cache and Reload Project**. Общие конфигурации запуска находятся в `.run/`.

| Конфигурация | Цель | Аргументы |
| --- | --- | --- |
| Bot Check | `jk_bot` | `--local-config --check` |
| Bot Debug | `jk_bot` | `--local-config` |
| Bot Tests | `jk_tests` | — |

Рабочий каталог — `$PROJECT_DIR$`. Перед запуском выполняется сборка. Параметры локальной конфигурации описаны в [руководстве администратора](administration.md). `Bot Tests` не требует токена и настроек Telegram.

При нестандартном расположении MSYS2 задайте локальный профиль в `CMakeUserPresets.json` и соответствующие пути в настройках Toolchain:

```json
{
  "version": 5,
  "configurePresets": [
    {
      "name": "UCRT64-Debug-local",
      "inherits": "UCRT64-Debug",
      "binaryDir": "${sourceDir}/cmake-build-ucrt64-local-debug",
      "environment": {"JK_UCRT64_ROOT": "D:/msys64/ucrt64"},
      "vendor": {"jetbrains.com/clion": {"toolchain": "MSYS2 UCRT64"}}
    }
  ]
}
```

Файл локальных профилей и настройки `.idea/` не включаются в репозиторий.

## Linux

Установите перечисленные зависимости из репозитория используемого дистрибутива. Необходимо проверить минимальные версии CMake, компилятора и Boost. Сборка:

```bash
cmake --preset Linux-Debug
cmake --build cmake-build-linux-debug
ctest --test-dir cmake-build-linux-debug --output-on-failure
```

Для сборки с оптимизацией можно использовать отдельный каталог:

```bash
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build-release
ctest --test-dir build-release --output-on-failure
```

В CLion выберите профиль `Linux-Debug`. Для общих конфигураций запуска при необходимости укажите этот профиль вместо Windows-профиля.

## Контейнерный образ

`Dockerfile` содержит стадии сборки, автономного тестирования и формирования среды исполнения на Debian trixie-slim. Для ARM64 используется Docker Buildx на отдельном компьютере или сервере сборки. Компиляция на маршрутизаторе не требуется. Команды экспорта и импорта образа приведены в [руководстве BE7000](../deploy/be7000/README.md#3-сборка-и-экспорт-образа).

## Автономные испытания

| Тест CTest | Назначение |
| --- | --- |
| `jk_tests` | Правила допуска, SQLite, диалоги и административные сценарии с имитацией Telegram API |
| `jk_config_launch` | Разбор параметров, выбор локальной конфигурации, обязательный прокси и автономные режимы |
| `jk_socks5_transport` | Обмен с локальной имитацией SOCKS5, передача доменного имени и защита от обхода прокси через `NO_PROXY` |

Полный набор запускается через CTest; конфигурация `Bot Tests` выполняет только `jk_tests`. Автономные испытания не заменяют проверку реального Telegram Bot API, целевой ARM64-платформы и восстановления сервисов после отказов.
