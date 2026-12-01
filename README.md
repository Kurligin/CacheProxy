<div align="center">

# CacheProxy

**HTTP-прокси-сервер с кешированием на C++17**

Один Linux-сервер раздаёт интернет рабочим станциям организации: пересылает HTTP, туннелирует HTTPS,
хранит популярные ответы в общем кеше и закрывает доступ к запрещённым ресурсам.

[![CI](https://github.com/Kurligin/CacheProxy/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/Kurligin/CacheProxy/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/Kurligin/CacheProxy?label=релиз&color=2ea44f)](https://github.com/Kurligin/CacheProxy/releases/latest)
![C++17](https://img.shields.io/badge/C%2B%2B-17-00599C?logo=cplusplus&logoColor=white)
![Ubuntu](https://img.shields.io/badge/Ubuntu_Server-22.04_%7C_24.04-E95420?logo=ubuntu&logoColor=white)
![systemd](https://img.shields.io/badge/systemd-служба-30D475)
![Tests](https://img.shields.io/badge/тесты-178-brightgreen)
![Coverage](https://img.shields.io/badge/покрытие-95%25-brightgreen)

[Возможности](#возможности) •
[Быстрый старт](#быстрый-старт) •
[Как это работает](#как-это-работает) •
[Установка на сервер](#установка-на-сервер) •
[Эксплуатация](#эксплуатация) •
[Документация](#документация)

</div>

---

Учебный проект по дисциплине «Технологии индустриального программирования», РТУ МИРЭА, 2026–2027 уч. г.
Требования, расчёт нагрузки, UML-диаграммы и сценарии проверки — в [спецификации (SRS)](docs/CacheProxy_SRS.pdf).

## Возможности

|   |   |
|---|---|
| 🔁 **Прокси** | HTTP/1.0 и HTTP/1.1: GET, HEAD, POST, PUT, DELETE, OPTIONS, PATCH; keep-alive; тела `Content-Length` и `chunked` |
| 🔒 **HTTPS** | туннель `CONNECT` без расшифровки трафика; разрешённые порты задаются в конфигурации |
| ⚡ **Кеш** | общий для всех пользователей кеш в памяти: LRU, бюджет `cache_max_bytes`, правила RFC 9111, заголовок `X-Cache: HIT / MISS` |
| 🚫 **Фильтр** | правила `exact`, `domain`, `prefix`, `regex` (PCRE2) из текстового файла; запрещённый ресурс получает 403 |
| 🛡️ **Доступ** | обслуживаются только подсети организации; обращения к внутренним адресам (127/8, 169.254/16, частные сети, адреса самого сервера) запрещены |
| 🧱 **Защита разбора HTTP** | лимиты 8 КБ / 64 КБ / 100 полей, защита от request smuggling, фаззинг на 1 000 000 входов |
| 📜 **Журналы** | `access.log` в Common Log Format со статусом HIT / MISS / BLOCKED / TUNNEL / ERROR, `error.log` с уровнями, ротация logrotate |
| ⚙️ **Служба** | systemd: автозапуск, перезапуск после сбоя, `--check` для проверки конфигурации без запуска |

### Результаты нагрузочных сценариев

| Сценарий | Нагрузка | Критерий SRS | Результат |
|---|---|---|---|
| **П-1** | 500 запросов/с из кеша | p95 ≤ 10 мс, ошибок нет | **p95 0,55 мс**, ошибок 0 |
| **П-3** | 900 туннелей HTTPS + нагрузка П-1 | все туннели живы, 503 нет | **900 / 900**, 503 нет, память 42 МБ |
| **П-5** | 1000 ресурсов × 10 запросов, 100 пользователей | доля попаданий ≥ 85 % | **89 %** (максимум 90 %) |

Генератор, прокси и сервер работали на одной виртуальной машине, поэтому цифры ориентировочные.
Условия и подробности — в [`tests/load/RESULTS.md`](tests/load/RESULTS.md).

## Быстрый старт

Нужен Linux: Ubuntu 22.04 / 24.04, WSL2 в Windows или виртуальная машина.

```sh
# 1. Зависимости и сборка
sudo apt install -y build-essential cmake ninja-build pkg-config libpcre2-dev libgtest-dev
git clone https://github.com/Kurligin/CacheProxy.git && cd CacheProxy
cmake --preset release && cmake --build --preset release

# 2. Запуск с локальной конфигурацией (порт 3128, журналы в ./logs)
mkdir -p logs
./build/release/src/cacheproxy --check -c config/dev.conf
./build/release/src/cacheproxy -c config/dev.conf
```

Прокси работает на переднем плане, остановка — Ctrl+C. Проверка из второго терминала:

```sh
curl -x http://127.0.0.1:3128 -s -o /dev/null -D - http://example.com | grep X-Cache   # X-Cache: MISS
curl -x http://127.0.0.1:3128 -s -o /dev/null -D - http://example.com | grep X-Cache   # X-Cache: HIT (из кеша)
curl -x http://127.0.0.1:3128 -s -o /dev/null -w '%{http_code}\n' https://example.com  # 200 через туннель
curl -x http://127.0.0.1:3128 -s -o /dev/null -w '%{http_code}\n' http://127.0.0.1:22/ # 403
tail -f logs/access.log
```

> [!TIP]
> В кеш попадают только ответы на GET. `curl -I` отправляет HEAD: такой запрос идёт к серверу, но
> после GET отвечается из кеша. Чтобы проверить блокировку, добавьте строку `domain example.org` в
> `config/blacklist.txt` и перезапустите прокси — `http://example.org` получит 403.

<details>
<summary>Подключение с другого компьютера</summary>

Укажите в настройках браузера HTTP- и HTTPS-прокси `<IP Linux-машины>:3128`. IP виртуальной машины
Hyper-V с коммутатором Default Switch меняется после перезагрузки Windows — смотрите его командой
`ip -4 -br addr` в виртуальной машине.

</details>

## Как это работает

```mermaid
flowchart TD
    B([Браузер]) --> M["Главный поток<br/>accept + проверка client_allow"]
    M -- "чужая подсеть" --> X1[["соединение закрыто без ответа"]]
    M --> P["Пул рабочих потоков<br/>1 поток = 1 соединение"]
    P -- "нет свободного потока 5 с" --> X2[["503"]]
    P --> K{Метод}
    K -- CONNECT --> T["порт и правила → DNS → проверка адреса<br/>200 Connection Established"]
    T --> TT[["перекачка байтов в обе стороны"]]
    K -- HTTP --> R["Разбор запроса"]
    R -- "ошибка" --> X3[["400 / 414 / 431"]]
    R --> F{"Фильтр URL"}
    F -- "совпало правило" --> X4[["403"]]
    F --> C{"Свежая копия<br/>в кеше?"}
    C -- да --> HIT[["ответ из кеша<br/>X-Cache: HIT"]]
    C -- нет --> U["DNS → проверка адреса назначения<br/>→ соединение с сервером"]
    U -- "внутренний адрес / нет ответа" --> X5[["403 / 502 / 504"]]
    U --> MISS[["ответ передаётся клиенту по частям<br/>и сохраняется в кеш — X-Cache: MISS"]]
```

Модель обработки — самая простая: **один поток на соединение**, блокирующие сокеты с таймаутами,
пул из 1280 потоков со стеком 256 КБ. Если все потоки заняты, соединение ждёт в очереди не дольше 5 с,
затем получает 503. Сигналы принимает только главный поток: SIGTERM / SIGINT — остановка,
SIGUSR1 — переоткрыть журналы после ротации.

### Модули

| Блок | Файлы `src/cacheproxy/` | Что делает | Требования |
|---|---|---|---|
| Запуск и командная строка | `app`, `command_line`, `main.cpp` | `-c`, `--check`, `--help`; проверка файлов и лимита дескрипторов; коды завершения 0 / 1 / 3 | FR-5.1 – 5.3 |
| Конфигурация | `config` | читает `proxy.conf` («ключ = значение»), проверяет диапазоны, сообщает файл, строку и допустимые значения | FR-5.1, 5.2 |
| Сервер | `proxy_server` | слушает порт, проверяет `client_allow`, раздаёт соединения пулу, обрабатывает сигналы | FR-1.1 – 1.3, 5.3 |
| Пул потоков | `thread_pool` | N потоков с ограниченной очередью; 503 при переполнении или ожидании дольше 5 с | FR-1.3 |
| Сокеты | `socket` | обёртки над POSIX-сокетами: таймауты, полузакрытие, без SIGPIPE | FR-1.5 |
| Обработка соединения | `client_session`, `body_reader` | маршрут запроса из схемы выше, keep-alive, тела, туннель CONNECT, ответы с ошибками | FR-1.4, 2.x, 3.5, 4.2 |
| Разбор HTTP | `http_parser`, `http_message`, `http_headers` | стартовая строка и заголовки, лимиты, границы тела, защита от request smuggling, hop-by-hop и Via | FR-2.1, 2.3, 2.4; NFR-8, 9 |
| URL | `url` | разбор и нормализация (регистр, порт по умолчанию, `%41` → `A`) — ключ кеша и строка для правил | FR-3.4, 4.1 |
| Фильтр | `url_filter` | правила `exact`, `domain`, `prefix`, `regex` (PCRE2); для HTTPS — `domain` и `regex` | FR-4.1, 4.2 |
| Адреса | `net_acl`, `upstream_client` | подсети клиентов; DNS (IPv4); запрет внутренних адресов назначения; соединение с таймаутом | FR-1.2, 2.5, 2.6 |
| Кеш | `lru_cache`, `cache` | хеш-таблица + список LRU под мьютексом, бюджет `cache_max_bytes`, вытеснение давно неиспользуемых записей | FR-3.4 – 3.6 |
| Правила кеширования | `cache_policy`, `cache_control` | что можно хранить (`no-store`, `private`, `Vary`…), срок свежести (`max-age` → `Expires` → `Last-Modified` → `default_ttl_sec`), сброс после POST | FR-3.1 – 3.3, 3.7, 3.8 |
| Журналы | `logger` | `access.log` и `error.log` с уровнями; права 0640 | FR-6.1 – 6.3 |

Названия классов совпадают с диаграммой классов SRS (раздел 4.2).

<details>
<summary>Диаграммы из SRS</summary>

**Контекст системы**

![Контекстная диаграмма](docs/srs-src/context.png)

**Развёртывание**

![Диаграмма развёртывания](docs/srs-src/deployment.png)

**Классы**

![Диаграмма классов](docs/srs-src/classes.png)

**Последовательность обработки запроса**

![Диаграмма последовательности](docs/srs-src/sequence.png)

</details>

## Сборка и тесты

```sh
cmake --preset debug && cmake --build --preset debug && ctest --preset debug
```

| Пресет | Назначение |
|---|---|
| `debug`, `release` | обычные сборки (Release — `-O3`) |
| `asan` | AddressSanitizer + UBSan: ошибки памяти, утечки, неопределённое поведение |
| `tsan` | ThreadSanitizer: гонки данных (тесты запускаются через `setarch -R` — обход несовместимости TSan с ядрами Ubuntu 24.04) |
| `coverage` | покрытие строк; отчёт: `gcovr -r . --filter src/ --exclude-throw-branches build/coverage` |
| `fuzz` | фаззинг разбора HTTP через libFuzzer (нужен Clang): `./build/fuzz/fuzz/http_parser_fuzz -runs=1000000 <копия fuzz/corpus>` |

Тесты лежат в `tests/`: модульные — по файлу на блок, интеграционные (`session_test.cpp`,
`server_test.cpp`) поднимают прокси и тестовый сервер на 127.0.0.1 и работают через настоящие соединения.

Сборка идёт с `-Werror` (отключается `-DCACHEPROXY_WERROR=OFF`). Стиль — `clang-format`, статический
анализ — `clang-tidy -p build/debug src/cacheproxy/*.cpp`.

**CI** ([`.github/workflows/ci.yml`](.github/workflows/ci.yml)) на каждый push и pull request:
Ubuntu 22.04 и 24.04 × GCC и Clang (сборка, тесты, установка), ASan, TSan, покрытие не ниже 70 % для
разбора HTTP, кеша и фильтра, фаззинг на 1 000 000 входов, clang-format и clang-tidy.

<details>
<summary>Нагрузочное тестирование (П-1, П-3, П-5)</summary>

Сценарии запускаются одной командой на Linux-машине с sudo. Тестовый целевой сервер
(`tests/load/load_tool`) работает в отдельном network namespace с адресом 10.0.1.2: прокси запрещает
обращения к собственным адресам сервера, а такой адрес для него — «другая машина».

```sh
# k6 (генератор нагрузки), один раз
curl -sSL https://github.com/grafana/k6/releases/download/v0.54.0/k6-v0.54.0-linux-amd64.tar.gz | tar xz
sudo install -m 0755 k6-v0.54.0-linux-amd64/k6 /usr/local/bin/k6

# сборка и запуск (около 6 минут)
cmake --preset release && cmake --build --preset release
tests/load/run.sh            # или выборочно: tests/load/run.sh p1
```

Итог печатается в конце и сохраняется в `/tmp/cacheproxy-load/summary.txt`.

</details>

## Установка на сервер

Порядок соответствует SRS, раздел 2.8. Сервер: Ubuntu Server 22.04 / 24.04 LTS, для 100 пользователей —
4 ядра, 4 ГБ ОЗУ, диск 40 ГБ. В примере подсеть рабочих станций — `10.0.0.0/8`, подсеть администраторов —
`10.0.10.0/24`; подставьте свои.

> [!IMPORTANT]
> Подсети в правилах межсетевого экрана и в `client_allow` должны совпадать. Правило для SSH
> добавляйте до `ufw enable`, иначе потеряете доступ к серверу.

```sh
# 1. Межсетевой экран
sudo ufw allow from 10.0.10.0/24 to any port 22 proto tcp
sudo ufw allow from 10.0.0.0/8 to any port 8080 proto tcp
sudo ufw enable

# 2. Сборка и установка
sudo apt install -y build-essential cmake git pkg-config libpcre2-dev
git clone --branch v1.0.0 https://github.com/Kurligin/CacheProxy.git cacheproxy && cd cacheproxy
cmake -B build -DCMAKE_BUILD_TYPE=Release -DCACHEPROXY_BUILD_TESTS=OFF && cmake --build build -j
sudo cmake --install build

# 3. Пользователь, каталоги, права
sudo useradd --system --no-create-home --shell /usr/sbin/nologin cacheproxy
sudo install -d -m 2750 -o cacheproxy -g adm /var/log/cacheproxy
sudo chown root:cacheproxy /etc/cacheproxy/* && sudo chmod 0640 /etc/cacheproxy/*

# 4. Настройка и проверка файлов
sudo nano /etc/cacheproxy/proxy.conf      # client_allow = 10.0.0.0/8
sudo nano /etc/cacheproxy/blacklist.txt
sudo -u cacheproxy cacheproxy --check -c /etc/cacheproxy/proxy.conf

# 5. Запуск службы и проверка с рабочей станции
sudo systemctl daemon-reload && sudo systemctl enable --now cacheproxy
curl -x http://proxy.org.lan:8080 -I http://example.com
```

Сборку можно выполнить на отдельной машине с той же версией Ubuntu и перенести установленные файлы.
`-DCACHEPROXY_BUILD_TESTS=OFF` убирает зависимость от GoogleTest на сервере.

| Файл | Путь | Назначение |
|---|---|---|
| `cacheproxy` | `/usr/local/bin/` | исполняемый файл |
| `proxy.conf`, `blacklist.txt` | `/etc/cacheproxy/` | образцы конфигурации и правил с комментариями; при повторной установке не перезаписываются |
| `cacheproxy.service` | `/etc/systemd/system/` | служба systemd: запуск при загрузке, перезапуск при сбое через 5 с; при ошибке конфигурации (код 1) — состояние `failed` без перезапусков |
| `cacheproxy` | `/etc/logrotate.d/` | ежедневная ротация журналов, хранение 14 файлов |
| `README.md` | `/usr/local/share/doc/cacheproxy/` | эта инструкция |

Все параметры и формат правил описаны комментариями в [`config/proxy.conf`](config/proxy.conf)
и [`config/blacklist.txt`](config/blacklist.txt).

<details>
<summary>Пример конфигурации</summary>

```ini
listen_address          = 0.0.0.0
listen_port             = 8080
client_allow            = 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16
block_private_dest      = true
worker_threads          = 1280
accept_queue            = 256
connect_timeout_ms      = 5000
io_timeout_ms           = 15000
keepalive_timeout_ms    = 5000
tunnel_idle_timeout_sec = 60
connect_ports           = 443

cache_max_bytes  = 536870912      # 512 МБ
max_object_bytes = 10485760       # 10 МБ
default_ttl_sec  = 300
cache_set_cookie = false

filter_rules = /etc/cacheproxy/blacklist.txt
access_log   = /var/log/cacheproxy/access.log
error_log    = /var/log/cacheproxy/error.log
log_level    = INFO
```

</details>

<details>
<summary>Разрешение имён</summary>

Имена хостов из запросов разрешаются через DNS как абсолютные: домены поиска из `/etc/resolv.conf`
к ним не добавляются, иначе запрос к `http://intranet/` ушёл бы во внутреннюю сеть
(`intranet.org.lan`). Имена, заданные только в `/etc/hosts` сервера, на glibc 2.35 (Ubuntu 22.04)
без systemd-resolved при этом не находятся.

</details>

### Настройка рабочих станций

В браузере или настройках ОС укажите прокси `proxy.org.lan:8080` для HTTP и HTTPS и исключения для
локальных адресов (`*.org.lan`, `10.0.0.0/8` и других внутренних подсетей): внутренние ресурсы
открываются напрямую, так как прокси обращения к ним отклоняет. Массово это делается групповой
политикой домена. Прямой выход рабочих станций в Интернет должен быть закрыт на межсетевом экране,
иначе ограничения обходятся отключением прокси.

<details>
<summary>Windows: проверка отзыва сертификатов</summary>

Windows проверяет отзыв сертификатов HTTPS (CRL, OCSP) службой WinHTTP, которая не использует
настройки браузера. Без прокси для WinHTTP такие проверки при закрытом выходе в Интернет не проходят,
и часть программ (например, `curl.exe`) сообщает `CRYPT_E_NO_REVOCATION_CHECK`. Настройте и его:
`netsh winhttp set proxy proxy.org.lan:8080 "<local>;*.org.lan"` (или групповой политикой).

</details>

## Эксплуатация

| Действие | Команда |
|---|---|
| Запустить, остановить, перезапустить | `sudo systemctl start \| stop \| restart cacheproxy` |
| Проверить файлы без запуска | `sudo -u cacheproxy cacheproxy --check -c /etc/cacheproxy/proxy.conf` |
| Применить изменённые правила или параметры | проверить `--check`, затем `sudo systemctl restart cacheproxy` (кеш очищается, туннели разрываются) |
| Состояние и ошибки запуска | `systemctl status cacheproxy`; `journalctl -u cacheproxy -p warning` |
| Журналы | `tail -f /var/log/cacheproxy/access.log` (`error.log`) |
| Мониторинг | `systemctl is-active cacheproxy`; свободное место — `df -h /var/log` |

Строка журнала доступа — Common Log Format и дополнительные поля:

```
10.0.1.20 - - [23/Nov/2026:12:00:00 +0300] "GET http://example.com/ HTTP/1.1" 200 10240 MISS 12 87
клиент            время                     запрос                          код байт статус мс байт_от_клиента
```

| Статус | Значение |
|---|---|
| `HIT` | ответ из кеша |
| `MISS` | ответ от сервера |
| `BLOCKED` | отказ 403: правило фильтра, внутренний адрес, запрещённый порт CONNECT |
| `TUNNEL` | туннель HTTPS (строка пишется при закрытии) |
| `ERROR` | ошибка, сформированная прокси |

Журнал ошибок содержит уровни `INFO` / `WARN` / `ERROR`; каждый отказ в обслуживании и каждый ответ с
ошибкой пишется с уровнем `WARN` или `ERROR`.

<details>
<summary>Обновление, откат, резервное копирование, удаление</summary>

**Обновление.** Соберите новую версию; сохраните текущий файл как `cacheproxy.prev`
(`sudo cp /usr/local/bin/cacheproxy /usr/local/bin/cacheproxy.prev`); выполните `sudo cmake --install build`
(конфигурация сохраняется); проверьте `--check`; в нерабочее время выполните `sudo systemctl restart cacheproxy`.

**Откат.** `sudo cp /usr/local/bin/cacheproxy.prev /usr/local/bin/cacheproxy && sudo systemctl restart cacheproxy`.

**Резервное копирование.** Включите каталог `/etc/cacheproxy/` в резервное копирование сервера; кеш
(только в памяти) и журналы не копируются.

**Удаление.**

```sh
sudo systemctl disable --now cacheproxy
sudo rm /usr/local/bin/cacheproxy /etc/systemd/system/cacheproxy.service /etc/logrotate.d/cacheproxy
sudo rm -r /etc/cacheproxy /usr/local/share/doc/cacheproxy /var/log/cacheproxy
sudo userdel cacheproxy && sudo systemctl daemon-reload
```

</details>

## Документация

- 📘 [Спецификация требований (SRS), PDF](docs/CacheProxy_SRS.pdf) — требования, расчётная нагрузка,
  размещение и эксплуатация, риски, UML-диаграммы.
- 🧩 [Исходники SRS и диаграмм](docs/srs-src) — `build_srs.py`, PlantUML, Graphviz.
- 📊 [Результаты нагрузочных сценариев](tests/load/RESULTS.md).
- 🏷️ [Релизы](https://github.com/Kurligin/CacheProxy/releases).

<details>
<summary>Пересборка SRS (macOS: Python 3, PlantUML, Graphviz)</summary>

```sh
python3 -m venv .venv && .venv/bin/pip install reportlab==4.2.5
cd docs/srs-src
plantuml -tpng *.puml && dot -Tpng context.dot -o context.png
../../.venv/bin/python build_srs.py ../CacheProxy_SRS.pdf
```

</details>

## Статус

- [x] **Релиз 1** (требования приоритета M) — реализован и проверен: модульные и интеграционные тесты,
  CI, установка как служба на Ubuntu Server 24.04, нагрузочные сценарии П-1, П-3, П-5.
- [ ] **Релиз 2** (приоритет S): страница с причиной блокировки, применение изменений без перезапуска
  (SIGHUP), остановка без обрыва загрузок, статистика `/proxy-stats`.

## Команда

<div align="center">

**Группа ЭФБО-03-25**

| Участник |
|:---:|
| Бараникови Георгий Кобаевич |
| Евстратов Иван Михайлович |
| Чукалов Егор Денисович |

Преподаватель — Афонин Сергей Александрович

РТУ МИРЭА · 2026

</div>
