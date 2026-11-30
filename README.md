# CacheProxy

HTTP-прокси-сервер с кешированием на C++17 — учебный проект по дисциплине
«Технологии индустриального программирования» (РТУ МИРЭА, 2026–2027 уч. г.).

Прокси ставится на один Linux-сервер организации (Ubuntu Server 22.04 / 24.04) как служба systemd
и обслуживает рабочие станции локальной сети:

- пересылает HTTP-запросы и туннелирует HTTPS (CONNECT) без расшифровки;
- кеширует HTTP-ответы в общем для всех пользователей кеше в памяти (LRU, правила RFC 9111);
- обслуживает только подсети организации и не пускает к внутренним адресам;
- отклоняет запросы к ресурсам из файла правил (домен, точный URL, префикс, регулярное выражение PCRE2);
- ведёт журналы доступа и ошибок.

Требования — в [спецификации (SRS)](docs/CacheProxy_SRS.pdf).

## Содержание

1. [Как это работает](#как-это-работает)
2. [Быстрый старт без установки](#быстрый-старт-без-установки)
3. [Сборка и тесты](#сборка-и-тесты)
4. [Установка на сервер](#установка-на-сервер)
5. [Настройка рабочих станций](#настройка-рабочих-станций)
6. [Эксплуатация](#эксплуатация)
7. [Нагрузочное тестирование](#нагрузочное-тестирование)
8. [Документация и статус](#документация-и-статус)

## Как это работает

### Путь запроса

```
браузер ──► главный поток: принимает соединение, проверяет IP клиента по client_allow
                  │          (чужой адрес — соединение закрывается без ответа)
                  ▼
           пул рабочих потоков: один поток ведёт одно соединение от начала до конца
                  │
   HTTP   1. разобрать запрос                       → 400 / 414 / 431 при ошибке
          2. проверить по файлу правил              → 403
          3. свежая копия в кеше?                   → ответ из кеша, X-Cache: HIT
          4. разрешить имя, проверить адрес         → 403 (внутренний адрес) / 502
             назначения, подключиться к серверу     → 504 (таймаут)
          5. переслать запрос, передать ответ по частям клиенту и по пути
             сохранить в кеш                        → X-Cache: MISS
          6. записать строку в журнал доступа
   HTTPS  CONNECT host:443 → порт и правила → адрес → «200 Connection Established» →
          прозрачная перекачка байтов в обе стороны (содержимое зашифровано и не кешируется)
```

Модель обработки — самая простая: **один поток на соединение**, блокирующие сокеты с таймаутами,
пул из 1280 потоков (стек 256 КБ). Если все потоки заняты, соединение ждёт в очереди не дольше 5 с,
затем получает 503. Тысяча одновременных соединений обходится примерно в 40 МБ памяти.

### Блоки

| Блок | Файлы `src/cacheproxy/` | Что делает | Требования |
|---|---|---|---|
| Запуск и командная строка | `app`, `command_line`, `main.cpp` | `-c`, `--check`, `--help`; проверка файлов и лимита дескрипторов; коды завершения 0 / 1 / 3 | FR-5.1 – 5.3 |
| Конфигурация | `config` | читает `proxy.conf` («ключ = значение»), проверяет диапазоны, сообщает файл, строку и допустимые значения | FR-5.1, 5.2 |
| Сервер | `proxy_server` | слушает порт, проверяет `client_allow`, раздаёт соединения пулу, обрабатывает сигналы (SIGTERM — стоп, SIGUSR1 — переоткрыть журналы) | FR-1.1 – 1.3, 5.3 |
| Пул потоков | `thread_pool` | N потоков с ограниченной очередью; 503 при переполнении или ожидании дольше 5 с | FR-1.3 |
| Сокеты | `socket` | обёртки над POSIX-сокетами: таймауты, полузакрытие, без SIGPIPE | FR-1.5 |
| Обработка соединения | `client_session`, `body_reader` | маршрут запроса из схемы выше, keep-alive, тела `Content-Length` / `chunked`, туннель CONNECT, ответы с ошибками | FR-1.4, 2.x, 3.5, 4.2 |
| Разбор HTTP | `http_parser`, `http_message`, `http_headers` | стартовая строка и заголовки, лимиты 8 КБ / 64 КБ / 100 полей, границы тела, защита от request smuggling, hop-by-hop и Via | FR-2.1, 2.3, 2.4; NFR-8, 9 |
| URL | `url` | разбор и нормализация (регистр, порт по умолчанию, `%41` → `A`) — ключ кеша и строка для правил | FR-3.4, 4.1 |
| Фильтр | `url_filter` | правила `exact`, `domain`, `prefix`, `regex` (PCRE2) из файла; для HTTPS — `domain` и `regex` | FR-4.1, 4.2 |
| Адреса | `net_acl`, `upstream_client` | подсети клиентов; DNS (только IPv4); запрет 127.0.0.0/8, 169.254.0.0/16, адресов сервера, частных сетей; соединение с таймаутом | FR-1.2, 2.5, 2.6 |
| Кеш | `lru_cache`, `cache` | хеш-таблица + список LRU под мьютексом, бюджет `cache_max_bytes`, вытеснение давно неиспользуемых записей | FR-3.4 – 3.6 |
| Правила кеширования | `cache_policy`, `cache_control` | что можно хранить (GET, статусы, `no-store`, `private`, `Vary`…), срок свежести (`max-age` → `Expires` → `Last-Modified` → `default_ttl_sec`), сброс после POST | FR-3.1 – 3.3, 3.7, 3.8 |
| Журналы | `logger` | `access.log` (Common Log Format + HIT/MISS/BLOCKED/TUNNEL/ERROR) и `error.log` с уровнями; права 0640 | FR-6.1 – 6.3 |

Названия классов совпадают с диаграммой классов SRS (раздел 4.2). Тесты лежат в `tests/`: модульные —
по файлу на блок, интеграционные (`session_test.cpp`, `server_test.cpp`) поднимают прокси и тестовый
сервер на 127.0.0.1 и общаются с ними через настоящие соединения.

## Быстрый старт без установки

Нужен Linux: Ubuntu 22.04 / 24.04, WSL2 в Windows или виртуальная машина.

```sh
# 1. Зависимости и сборка (из корня репозитория)
sudo apt install -y build-essential cmake ninja-build pkg-config libpcre2-dev libgtest-dev
cmake --preset release && cmake --build --preset release

# 2. Запуск с локальной конфигурацией (порт 3128, журналы в ./logs)
mkdir -p logs
./build/release/src/cacheproxy --check -c config/dev.conf
./build/release/src/cacheproxy -c config/dev.conf
```

Прокси работает на переднем плане; остановка — Ctrl+C. Проверка из второго терминала:

```sh
curl -x http://127.0.0.1:3128 -s -o /dev/null -D - http://example.com | grep X-Cache   # X-Cache: MISS
curl -x http://127.0.0.1:3128 -s -o /dev/null -D - http://example.com | grep X-Cache   # X-Cache: HIT (из кеша)
curl -x http://127.0.0.1:3128 -s -o /dev/null -w '%{http_code}\n' https://example.com  # 200 через туннель
curl -x http://127.0.0.1:3128 -s -o /dev/null -w '%{http_code}\n' http://127.0.0.1:22/ # 403
tail -f logs/access.log
```

В кеш попадают только ответы на GET (`curl -I` отправляет HEAD — такой запрос всегда идёт к серверу,
но после GET отвечается из кеша). Чтобы проверить блокировку, добавьте строку `domain example.org` в
`config/blacklist.txt` и перезапустите прокси: `http://example.org` получит 403.

С другого компьютера (например, из Windows, если прокси запущен в виртуальной машине) укажите в
настройках браузера HTTP- и HTTPS-прокси `<IP Linux-машины>:3128`. IP виртуальной машины Hyper-V
с коммутатором Default Switch меняется после перезагрузки Windows — смотрите его командой
`ip -4 -br addr` в виртуальной машине.

## Сборка и тесты

```sh
cmake --preset debug && cmake --build --preset debug && ctest --preset debug
```

| Пресет | Назначение |
|---|---|
| `debug`, `release` | обычные сборки (Release — `-O3`, как на эталонном стенде) |
| `asan` | AddressSanitizer + UBSan: ошибки памяти, утечки, неопределённое поведение |
| `tsan` | ThreadSanitizer: гонки данных (тесты запускаются через `setarch -R` — обход несовместимости TSan с ядрами Ubuntu 24.04) |
| `coverage` | покрытие строк; отчёт: `gcovr -r . --filter src/ --exclude-throw-branches build/coverage` |
| `fuzz` | фаззинг разбора HTTP libFuzzer (нужен Clang): `./build/fuzz/fuzz/http_parser_fuzz -runs=1000000 <каталог с копией fuzz/corpus>` |

Сборка идёт с `-Werror` (отключается `-DCACHEPROXY_WERROR=OFF`). Стиль — `clang-format`, статический
анализ — `clang-tidy -p build/debug src/cacheproxy/*.cpp`.

**CI** (`.github/workflows/ci.yml`) на каждый push и pull request: Ubuntu 22.04 и 24.04 × GCC и Clang
(сборка, тесты, установка), ASan, TSan, покрытие не ниже 70 % для разбора HTTP, кеша и фильтра,
фаззинг на 1 000 000 входов, clang-format и clang-tidy.

## Установка на сервер

Порядок соответствует SRS, раздел 2.8. Сервер: Ubuntu Server 22.04 / 24.04 LTS, для 100 пользователей —
4 ядра, 4 ГБ ОЗУ, диск 40 ГБ. В примере подсеть рабочих станций — `10.0.0.0/8`, подсеть администраторов —
`10.0.10.0/24`; подставьте свои. Подсети в правилах межсетевого экрана и в `client_allow` должны совпадать.

```sh
# 1. Межсетевой экран: сначала SSH, иначе включение ufw закроет доступ
sudo ufw allow from 10.0.10.0/24 to any port 22 proto tcp
sudo ufw allow from 10.0.0.0/8 to any port 8080 proto tcp
sudo ufw enable
# 2. Сборка и установка (репозиторий приватный: нужен доступ или ключ развёртывания)
sudo apt install -y build-essential cmake git pkg-config libpcre2-dev
git clone --branch v1.0.0 git@github.com:Kurligin/CacheProxy.git cacheproxy && cd cacheproxy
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

Что устанавливается:

| Файл | Путь | Назначение |
|---|---|---|
| `cacheproxy` | `/usr/local/bin/` | исполняемый файл |
| `proxy.conf`, `blacklist.txt` | `/etc/cacheproxy/` | образцы конфигурации и правил с комментариями; при повторной установке не перезаписываются |
| `cacheproxy.service` | `/etc/systemd/system/` | служба systemd: запуск при загрузке, перезапуск при сбое через 5 с; при ошибке конфигурации (код 1) — состояние `failed` без перезапусков |
| `cacheproxy` | `/etc/logrotate.d/` | ежедневная ротация журналов, хранение 14 файлов |
| `README.md` | `/usr/local/share/doc/cacheproxy/` | эта инструкция |

Параметры конфигурации и формат правил описаны комментариями в [`config/proxy.conf`](config/proxy.conf)
и [`config/blacklist.txt`](config/blacklist.txt).

Имена хостов из запросов разрешаются через DNS как абсолютные: домены поиска из `/etc/resolv.conf`
к ним не добавляются, иначе запрос к `http://intranet/` ушёл бы во внутреннюю сеть
(`intranet.org.lan`). Имена, заданные только в `/etc/hosts` сервера, на glibc 2.35 (Ubuntu 22.04)
без systemd-resolved при этом не находятся.

## Настройка рабочих станций

В браузере или настройках ОС укажите прокси `proxy.org.lan:8080` для HTTP и HTTPS и исключения для
локальных адресов (`*.org.lan`, `10.0.0.0/8` и других внутренних подсетей): внутренние ресурсы
открываются напрямую, так как прокси обращения к ним отклоняет. Массово это делается групповой
политикой домена. Прямой выход рабочих станций в Интернет должен быть закрыт на межсетевом экране,
иначе ограничения обходятся отключением прокси.

Windows проверяет отзыв сертификатов HTTPS (CRL, OCSP) службой WinHTTP, которая не использует
настройки браузера. Без прокси для WinHTTP такие проверки при закрытом выходе в Интернет не проходят,
и часть программ (например, `curl.exe`) сообщает `CRYPT_E_NO_REVOCATION_CHECK`. Настройте и его:
`netsh winhttp set proxy proxy.org.lan:8080 "<local>;*.org.lan"` (или групповой политикой).

## Эксплуатация

| Действие | Команда |
|---|---|
| Запустить, остановить, перезапустить | `sudo systemctl start \| stop \| restart cacheproxy` |
| Проверить файлы без запуска | `sudo -u cacheproxy cacheproxy --check -c /etc/cacheproxy/proxy.conf` |
| Применить изменённые правила или параметры | проверить `--check`, затем `sudo systemctl restart cacheproxy` (кеш очищается, туннели разрываются; применение без перезапуска — Релиз 2) |
| Состояние и ошибки запуска | `systemctl status cacheproxy`; `journalctl -u cacheproxy -p warning` |
| Журналы | `tail -f /var/log/cacheproxy/access.log` (`error.log`) |

Строка журнала доступа — Common Log Format и дополнительные поля:

```
10.0.1.20 - - [23/Nov/2026:12:00:00 +0300] "GET http://example.com/ HTTP/1.1" 200 10240 MISS 12 87
клиент            время                     запрос                          код байт статус мс байт_от_клиента
```

Статусы: `HIT` — из кеша, `MISS` — от сервера, `BLOCKED` — отказ 403 (правило, внутренний адрес, порт
CONNECT), `TUNNEL` — туннель HTTPS (строка при закрытии), `ERROR` — ошибка, сформированная прокси.
Журнал ошибок содержит уровни `INFO` / `WARN` / `ERROR`; каждый отказ в обслуживании и каждый ответ с
ошибкой пишется с уровнем `WARN` или `ERROR`.

**Обновление.** Соберите новую версию; сохраните текущий файл как `cacheproxy.prev`
(`sudo cp /usr/local/bin/cacheproxy /usr/local/bin/cacheproxy.prev`); выполните `sudo cmake --install build`
(конфигурация сохраняется); проверьте `--check`; в нерабочее время выполните `sudo systemctl restart cacheproxy`.

**Откат.** `sudo cp /usr/local/bin/cacheproxy.prev /usr/local/bin/cacheproxy && sudo systemctl restart cacheproxy`.

**Резервное копирование.** Включите каталог `/etc/cacheproxy/` в резервное копирование сервера; кеш
(только в памяти) и журналы не копируются.

**Мониторинг.** `systemctl is-active cacheproxy` и свободное место в `/var/log` (`df -h /var/log`).

**Удаление.**

```sh
sudo systemctl disable --now cacheproxy
sudo rm /usr/local/bin/cacheproxy /etc/systemd/system/cacheproxy.service /etc/logrotate.d/cacheproxy
sudo rm -r /etc/cacheproxy /usr/local/share/doc/cacheproxy /var/log/cacheproxy
sudo userdel cacheproxy && sudo systemctl daemon-reload
```

## Нагрузочное тестирование

Минимальный набор сценариев SRS 3.6 — П-1 (500 запросов/с, p95 ≤ 10 мс), П-3 (900 туннелей
одновременно с нагрузкой П-1) и П-5 (доля попаданий ≥ 85 %) — запускается одной командой на Linux-машине
с sudo. Тестовый целевой сервер (`tests/load/load_tool`) работает в отдельном network namespace с
адресом 10.0.1.2: прокси запрещает обращения к собственным адресам сервера, а такой адрес для него —
«другая машина».

```sh
# k6 (генератор нагрузки), один раз
curl -sSL https://github.com/grafana/k6/releases/download/v0.54.0/k6-v0.54.0-linux-amd64.tar.gz | tar xz
sudo install -m 0755 k6-v0.54.0-linux-amd64/k6 /usr/local/bin/k6

# сборка и запуск (около 6 минут)
cmake --preset release && cmake --build --preset release
tests/load/run.sh            # или выборочно: tests/load/run.sh p1
```

Итог печатается в конце и сохраняется в `/tmp/cacheproxy-load/summary.txt`. Последние результаты и
условия — в [`tests/load/RESULTS.md`](tests/load/RESULTS.md): все три сценария пройдены с запасом
(p95 ≈ 0,5 мс при критерии 10 мс). Генератор, прокси и сервер при этом работают на одной машине,
поэтому это ориентировочные цифры, а не приёмка на эталонном стенде SRS.

## Документация и статус

- [Спецификация требований (SRS), PDF](docs/CacheProxy_SRS.pdf) — требования, расчётная нагрузка,
  размещение и эксплуатация, риски, UML-диаграммы; исходники — [`docs/srs-src/`](docs/srs-src).
  Пересборка (macOS, нужны Python 3, PlantUML и Graphviz):

  ```sh
  python3 -m venv .venv && .venv/bin/pip install reportlab==4.2.5
  cd docs/srs-src
  plantuml -tpng *.puml && dot -Tpng context.dot -o context.png
  ../../.venv/bin/python build_srs.py ../CacheProxy_SRS.pdf
  ```

**Статус.** Релиз 1 (обязательные требования) реализован и проверен: модульные и интеграционные
тесты, CI, установка как служба на Ubuntu Server 24.04, нагрузочные сценарии П-1, П-3, П-5.
Релиз 2 (не реализован): страница с причиной блокировки, применение изменений без перезапуска (SIGHUP),
остановка без обрыва загрузок, статистика `/proxy-stats`.

## Команда

Группа ЭФБО-03-25:

- Бараникови Георгий Кобаевич
- Евстратов Иван Михайлович
- Чукалов Егор Денисович

Преподаватель: Афонин Сергей Александрович.
