# CacheProxy

HTTP-прокси с кешированием (forward proxy) на C++17 для одного Linux-сервера организации,
работает как служба systemd. Учебный проект РТУ МИРЭА. Источник требований —
`docs/CacheProxy_SRS.pdf` (текст в `docs/srs-src/build_srs.py`, классы — `docs/srs-src/classes.puml`).
Требования обозначаются BR-, US-, FR-, NFR-; сценарии проверки — П-1…П-9.

## Стек

- C++17, CMake ≥ 3.16 (пресеты требуют ≥ 3.21), Ninja.
- GCC ≥ 11 или Clang ≥ 14; целевая платформа — Ubuntu Server 22.04 / 24.04 x86-64.
- Только POSIX: сокеты, `poll()`, pthreads, сигналы. Без epoll/io_uring, без `std::regex`.
- Сторонние библиотеки: PCRE2 (`libpcre2-dev`) и GoogleTest (`libgtest-dev`). Остальное пишем сами.

## Структура

- `src/cacheproxy/` — ядро (статическая библиотека `cacheproxy_core`), заголовки и исходники рядом.
- `src/main.cpp` — исполняемый файл `cacheproxy`.
- `tests/` — модульные тесты GoogleTest (`unit_tests`).
- `docs/` — SRS и исходники диаграмм; код с ними не связан.

## Команды

Зависимости на Ubuntu:

```sh
sudo apt install -y build-essential clang cmake ninja-build pkg-config libpcre2-dev libgtest-dev
```

Сборка и тесты (пресеты: `debug`, `release`, `asan`, `tsan`, `coverage`; `fuzz` — отдельно):

```sh
cmake --preset debug && cmake --build --preset debug && ctest --preset debug
```

Без пресетов: `cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j && ctest --test-dir build`.

TSan на ядрах Ubuntu 24.04 падает с `unexpected memory mapping` (vm.mmap_rnd_bits = 32).
`ctest --preset tsan` уже запускает тесты через `setarch -R`; любой другой бинарник под TSan
запускать так же: `setarch $(uname -m) -R ./build/tsan/src/cacheproxy …`.

Покрытие (нужен `gcovr`):

```sh
cmake --preset coverage && cmake --build --preset coverage && ctest --preset coverage
gcovr -r . --filter src/ --exclude-throw-branches build/coverage
```

Фаззинг разбора HTTP (NFR-5, нужен Clang; корпус — `fuzz/corpus`, файлы двоичные из-за CRLF):

```sh
cmake --preset fuzz && cmake --build --preset fuzz
./build/fuzz/fuzz/http_parser_fuzz -runs=1000000 -max_len=4096 -rss_limit_mb=600 <копия fuzz/corpus>
```

Форматирование и статический анализ:

```sh
clang-format -i src/**/*.cpp src/**/*.hpp tests/*.cpp fuzz/*.cpp
clang-tidy -p build/debug src/cacheproxy/*.cpp
```

Миграций и БД в проекте нет.

## CI

`.github/workflows/ci.yml` — на каждый push в `main` / `release1/**` и на каждый PR:
Ubuntu 22.04 и 24.04 × GCC и Clang (сборка, тесты, установка в DESTDIR), asan, tsan,
покрытие с порогом 70 % для http_parser / http_headers / lru_cache / cache_policy /
cache_control / url_filter / url, фаззинг 1 000 000 входов, clang-format, clang-tidy
(`--warnings-as-errors`). Тест на несуществующее имя пропускается, если DNS окружения
отвечает на любое имя (VPN с fake-IP).

## Правила

- Сборка без предупреждений: `-Wall -Wextra -Wpedantic -Werror` (отключается `-DCACHEPROXY_WERROR=OFF`).
- Новый модуль ядра — сначала тесты в `tests/`, потом код. Покрытие модулей разбора HTTP,
  кеша и фильтра — не меньше 70 % строк.
- Имена классов и полей — как в диаграмме классов (`Config`, `HttpParser`, `LruCache` …);
  поля `Config` — camelCase от ключей конфигурации (`cache_max_bytes` → `cacheMaxBytes`).
- Релиз 1 = требования приоритета M (SRS, раздел 3.7); приоритет S — Релиз 2, не делать раньше времени.
- Работа идёт этапами: одна ветка `release1/NN-name` и один PR на этап; ветка следующего этапа
  отходит от предыдущей. В `main` напрямую не коммитить.
