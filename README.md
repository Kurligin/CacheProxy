# CacheProxy

HTTP-прокси-сервер с кешированием на C++17 — учебный проект по дисциплине
«Технологии индустриального программирования» (РТУ МИРЭА, 2026–2027 уч. г.).

Прокси ставится на один Linux-сервер организации (Ubuntu Server 22.04 / 24.04) как служба systemd
и обслуживает рабочие станции локальной сети:

- пересылает HTTP-запросы и туннелирует HTTPS (CONNECT) без расшифровки;
- кеширует HTTP-ответы в общем для всех пользователей кеше в памяти (LRU, правила RFC 9111);
- обслуживает только подсети организации и не пускает к внутренним адресам;
- отклоняет запросы к ресурсам из файла правил (домен, точный URL, префикс, регулярное выражение PCRE2);
- ведёт журналы доступа и ошибок; статистика по служебному URL — в Релизе 2.

## Документация

- [Спецификация требований (SRS), PDF](docs/CacheProxy_SRS.pdf) — требования, расчётная нагрузка,
  размещение и эксплуатация, риски, UML-диаграммы.
- [`docs/srs-src/`](docs/srs-src) — исходники документа и диаграмм.

Пересборка документа (macOS, нужны Python 3, PlantUML и Graphviz):

```sh
python3 -m venv .venv && .venv/bin/pip install reportlab==4.2.5
cd docs/srs-src
plantuml -tpng *.puml && dot -Tpng context.dot -o context.png
../../.venv/bin/python build_srs.py ../CacheProxy_SRS.pdf
```

## Сборка и тесты

Нужны Ubuntu 22.04 / 24.04 (или WSL2 с ними), CMake ≥ 3.21 и Ninja:

```sh
sudo apt install -y build-essential clang cmake ninja-build pkg-config libpcre2-dev libgtest-dev
cmake --preset release && cmake --build --preset release && ctest --preset release
./build/release/src/cacheproxy --version
```

Пресеты: `debug`, `release`, `asan` (AddressSanitizer + UBSan), `tsan` (ThreadSanitizer),
`coverage` (gcov), `fuzz` (libFuzzer, нужен Clang).
Сборка выполняется с `-Werror`; отключить можно параметром `-DCACHEPROXY_WERROR=OFF`.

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
sudo apt install -y build-essential cmake git libpcre2-dev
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
С Релиза 2 — ответ `http://127.0.0.1:8080/proxy-stats` за 2 с как признак, что процесс не завис.

**Удаление.**

```sh
sudo systemctl disable --now cacheproxy
sudo rm /usr/local/bin/cacheproxy /etc/systemd/system/cacheproxy.service /etc/logrotate.d/cacheproxy
sudo rm -r /etc/cacheproxy /usr/local/share/doc/cacheproxy /var/log/cacheproxy
sudo userdel cacheproxy && sudo systemctl daemon-reload
```

## Статус

Релиз 1 (обязательные требования) реализован: пересылка HTTP и туннель HTTPS, общий кеш LRU по правилам
RFC 9111, фильтр по правилам и запрет внутренних адресов, журналы, служба systemd. Каждое изменение
проверяется в CI (`.github/workflows/ci.yml`): Ubuntu 22.04 и 24.04 × GCC и Clang, ASan, TSan,
покрытие, фаззинг, clang-format, clang-tidy. Осталось: нагрузочные сценарии П-1 … П-9 (`tests/load`).
Релиз 2: страница блокировки, перечитывание по SIGHUP, плавная остановка, статистика.

## Команда

Группа ЭФБО-03-25:

- Бараникови Георгий Кобаевич
- Евстратов Иван Михайлович
- Чукалов Егор Денисович

Преподаватель: Афонин Сергей Александрович.
