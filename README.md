# CacheProxy

HTTP-прокси-сервер с кешированием на C++17 — учебный проект по дисциплине
«Технологии индустриального программирования» (РТУ МИРЭА, 2026–2027 уч. г.).

Прокси ставится на один Linux-сервер организации (Ubuntu Server 22.04 / 24.04) как служба systemd
и обслуживает рабочие станции локальной сети:

- пересылает HTTP-запросы и туннелирует HTTPS (CONNECT) без расшифровки;
- кеширует HTTP-ответы в общем для всех пользователей кеше в памяти (LRU, правила RFC 9111);
- обслуживает только подсети организации и не пускает к внутренним адресам;
- отклоняет запросы к ресурсам из файла правил (домен, точный URL, префикс, регулярное выражение PCRE2);
- ведёт журналы доступа и ошибок, отдаёт статистику по служебному URL.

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

Пресеты: `debug`, `release`, `asan` (AddressSanitizer + UBSan), `tsan` (ThreadSanitizer).
Сборка выполняется с `-Werror`; отключить можно параметром `-DCACHEPROXY_WERROR=OFF`.

Установка на сервер и эксплуатация будут описаны здесь по мере реализации (SRS, раздел 2.8).

## Статус

Этап требований и проектирования завершён. Идёт реализация Релиза 1 (обязательные требования):
готовы каркас сборки, чтение и проверка конфигурации и правил фильтра
(`cacheproxy --check -c proxy.conf`), нормализация URL и фильтр запросов, разбор HTTP-сообщений
(лимиты, `chunked`, защита от request smuggling, фаззинг-тест), кеш LRU и правила кеширования RFC 9111.
Образцы файлов конфигурации и правил — в каталоге [`config/`](config).

## Команда

Группа ЭФБО-03-25:

- Бараникови Георгий Кобаевич
- Евстратов Иван Михайлович
- Чукалов Егор Денисович

Преподаватель: Афонин Сергей Александрович.
