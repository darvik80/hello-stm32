# hello_rtos — микроядро и загружаемые апплеты (ABI 4) на STM32F407VET6

Прошивка для платы **DevEBox STM32F4XX M** (STM32F407VET6, Cortex-M4F, 168 МГц, 512 КБ Flash, 128 КБ SRAM + 64 КБ CCMRAM) с вытесняющим планировщиком **`kernel::rtos`**.

Ядро содержит только железо, планировщик, файловые системы, криптографию, сеть и загрузчик модулей. Всё остальное — HTTP, CoAP, MQTT, IoT-клиент, веб-сайт и даже консоль оператора (`uart.app`) — лежит во внешней SPI-флеш в `/flash/apps/*.app` и загружается в RAM по требованию. Апплеты ставятся, запускаются, останавливаются и обновляются без перепрошивки.

> Живой мониторинг платы: [iot.cogitor.dev](https://iot.cogitor.dev) (логин `cogitor`, пароль `demodemo`).

![Дашборд мониторинга STM32F407 · CPU, Memory & Storage](docs/iot-monitoring-dashboard.png)

---

## Структура репозитория

```
CMakeLists.txt      общий entry point: собирает все target из корня репозитория
targets/stm32/      прошивка hello_rtos: src/ (микроядро и транспорт), cmake/, cmsis/, ld/, пресеты
applets/            загружаемые образы .app: runtime/, uart/, http/, site/, store/, coap/, mqtt/, iot/, rpc/
targets/esp32c3/    прошивка моста 802.3 для ESP32-C3 (проект ESP-IDF)
common/netlink/     общий контракт и COBS/CRC-кодек: компилируется в оба firmware и в хост-тесты
tests/              хост-тесты (doctest + CTest), отдельный CMake-проект
tools/              сборка апплетов, публикация, прошивка через UART/SWD, провижининг
docs/ site/ third_party/
```

Каждый target сохраняет собственную сборку: у `targets/stm32` свои пресеты CMake и кросс-тулчейн, `targets/esp32c3` — проект ESP-IDF, `tests` — сборка хостовым компилятором. Корневой проект сам ничего не компилирует: он оркестрирует эти три сборки (`firmware`, `host-tests`, `esp32c3`) и служит единой точкой входа.

---

## Архитектура

![Архитектура микроядра hello_rtos и апплетов ABI 4](docs/architecture.svg)

Два уровня с версионированной границей **`KernelApi` (ABI 4)**:

1. **Микроядро (`targets/stm32/src/`)** владеет железом, планировщиком, LittleFS, mbedTLS, сетевым мультиплексором, загрузчиком модулей, счётчиком загрузок (`boot_guard`) и каналом консоли (байты USART2 и SWD-мост).
2. **Апплеты (`applets/`)** — переносимые бинарные модули без libc (`-nostdlib`, ETL вместо STL). С ядром они говорят через `KernelApi`, между собой — через экспортируемые интерфейсы (`get_function`).

---

## Микроядро (`targets/stm32/src/kernel/`)

| Приоритет | Поток | Стек | Роль |
| --- | --- | ---: | --- |
| `0` | `net-driver` | 4096 Б | Единственный владелец USART3 (DMA RX) и стека lwIP 2.2 (`NO_SYS=1`, raw API): netlink-мост до ESP32-C3, netif `wl0`, заглушка Ethernet `eth0` |
| `1` | `app-loop` | 5120 Б | Кооперативный `EventLoop`, `NetMux`, `ModuleLoader`, все апплеты, heartbeat PD12 (500 мс), аппаратный `IWDG` (≈8 с) |

### Подсистемы

* **`rtos`** — `rtos.{h,cpp}` + `rtos_port_cm4f.S`: `PendSV` с ленивым сохранением FPU, приоритетный битмап до 8 потоков, `Event`, `Mutex`, `sleep_ms`, `stack_unused_bytes`, `cpu_permille`.
* **`EventLoop`** — одноразовые и периодические таймеры, `post()`-колбэки, шина событий (`KERNEL_EVT_NET_UP`, `KERNEL_EVT_NET_DOWN`, `KERNEL_EVT_APP_CHG`).
* **`NetMux` + `LwipNetDriver`** — до 8 TCP/UDP-сокетов через lwIP 2.2 на самом STM32. Кадры 802.3 ходят по netlink-протоколу (COBS + CRC-32C, кредиты в байтах) через USART3 к ESP32-C3; тот прозрачно мостит их в Wi-Fi STA. `eth0` — заглушка под будущий PHY: линк всегда опущен, трафик идёт через `wl0`. После handshake скорость линии поднимается лестницей точных делителей (1,5 → 2,625 → 4,2 → 4,67 Мбод): ступень принимается только после нового handshake и зонда целостности (серия PING/PONG с крупной нагрузкой), а CRC-ошибки или потеря линка в 15-секундном окне стабилизации снимают её до следующей вниз; подъём повторяется после каждой перезагрузки C3.
* **`KernelCrypto`** — mbedTLS 3.6.8 (пул 20 КБ в CCMRAM), аппаратный RNG, SHA-256, HMAC, AES-128-CCM, `tls_wrap()` для **DTLS 1.2 PSK** и **TLS 1.2 PSK**.
* **`ModuleLoader`** — загрузка `.app` с флеша, CRC-32, релокация `R_ARM_ABS32`, разрешение зависимостей, подсчёт ссылок, `get_function()`, список автозапуска `apps/autostart.txt`. Выгрузка при ненулевом счётчике ссылок отклоняется. После смены состояния апплета шина событий получает `KERNEL_EVT_APP_CHG` с его именем.
* **`boot_guard`** — счётчик неудачных загрузок и безопасный режим (см. ниже).
* **Консоль** — ядро отдаёт байты USART2 и SWD-моста через `KernelConsoleApi`. Протокол разбирает `uart.app`.

### Контракт `KernelApi` (ABI 4, `targets/stm32/src/kernel/kernel_api.h`)

| Таблица | Что предоставляет апплетам |
| --- | --- |
| `sys` | `now_ms`, `uptime_s`, `reboot`, `alloc`/`free`, `metrics` (CPU, RAM, Flash), `ccm_metrics` (CCMRAM, пул mbedTLS) |
| `loop` | `timer_add`, `timer_cancel`, `post`, `on_event`, `off_event` |
| `log` | `write`, `level`, `set_level`, `set_sink` (перехват логов в облако) |
| `hw` | `led_get`, `led_set`, `board_info` |
| `config` | `wifi_ssid/pass`, `upload_token`, `iot_host/product/device/token`, `iot_dtls`. Слоты `iot_port` и `iot_transport` зарезервированы и равны `NULL` (см. [Транспорт IoT](#транспорт-iot-выбор-во-время-работы)) |
| `fs` | LittleFS на `/flash` и `/fs`: `stat`, `list_dir`, `remove`, потоковые `read`/`write`, `format`, `usage` |
| `net` | `is_up`, `ip`, `listen`, `connect`, `send`, `close`, `close_listener` |
| `crypto` | `random`, `sha256`, `hmac_sha256`, `aes_ccm_*`, `tls_wrap/send/close` |
| `applet` | `load`, `unload`, `state`, `get_function`, `count`, `info` |
| `console` | `write`, `read` (USART2, затем SWD-мост), `set_mute` (глушит логи на консоли), `boot_command` (`!BOOT`) |

Новые таблицы и поля добавляются только в конец структур, поэтому уже собранные апплеты остаются совместимыми. Апплет, собранный под ABI 4 с таблицей `console`, нельзя загружать на ядро, где её нет: `console` в старой таблице лежит за пределами структуры.

---

## Консоль оператора: `uart.app`

Протокол строк (`!PING`, `!LS`, `!PUT`, …) вынесен из ядра в апплет **`uart`**. Он опрашивает буферы приёма каждые 10 мс и передаёт байты в `UartLoader`. Оба канала (USART2 и SWD-мост) обслуживает один и тот же разбор.

```mermaid
sequenceDiagram
    participant PC as tools/uart_upload.py
    participant Bridge as USART2 / SWD-мост
    participant Kernel as KernelConsoleApi
    participant Uart as uart.app (10 мс)
    participant Loader as UartLoader

    PC->>Bridge: !PING\n
    Uart->>Kernel: read(buf, 64)
    Kernel-->>Uart: байты (USART2, затем SWD)
    Uart->>Loader: feed(buf)
    Loader->>Kernel: write("!OK PONG\n")
    Kernel-->>PC: ответ
```

| Команда | Действие |
| --- | --- |
| `!PING` | Проверка связи (`!OK PONG`) |
| `!LS <flash\|sd> [dir]` | Список файлов |
| `!PUT <flash\|sd> <path> <size> <crc32>` | Начать запись файла (ответ `!OK READY`) |
| `!D <seq> <crc32> <base64>` | Кусок файла с проверкой CRC-32 и порядковым номером |
| `!END` | Завершить запись: проверка размера и CRC файла (`!OK STORED <n>`) |
| `!ABORT` | Прервать запись и закрыть файл |
| `!RM <flash\|sd> <path>` | Удаление файла |
| `!APPS`, `!START <name>`, `!STOP <name>` | Состояние, запуск и остановка апплетов |
| `!BOOT [normal\|safe]` | Статус загрузчика или выбор режима на следующий сброс |
| `!WIFI [status\|connect\|disconnect]` | Состояние netlink и Wi-Fi (`ready`, `ssid`, `rssi`, `ip`, `baud`, счётчики) или управление подключением C3 |
| `!REBOOT` | Перезагрузка через 100 мс |

Ограничения:
* `!STOP uart` отклоняется: апплет не выгружает себя из собственного таймера. Для перезапуска — `!REBOOT`.
* Если `uart.app` выгружается во время передачи файла, он сам обрабатывает `!ABORT`, чтобы не оставить открытый недописанный файл.
* **USART2 RX на текущей плате не отвечает** (проверить разводку PA3, см. ниже). Рабочий канал — SWD-мост.

## Консоль по RPC: `rpc.app`

Та же команда, что у `uart.app`, но вход — RPC-метод **`cmd`** с параметром `line`. `iot.app` пересылает строку в экспорт `rpc.v1`, а ответ консоли приходит в поле `data.text`. Например, `cmd {"line": "APPS"}` возвращает `!OK http=running,…`.

* Разрешены команды, которые завершаются за один вызов: `PING`, `LS`, `APPS`, `START`, `STOP`, `BOOT`.
* Отклоняются с `!ERR command not allowed over RPC`: `PUT`, `D`, `END`, `ABORT`, `RM` (передача файлов) и `REBOOT`. Для перезагрузки есть RPC `reboot`.
* **Установка апплета по RPC.** Файлы `apps/<name>.app` и `apps/<name>.json` передаются через RPC `applet` с действиями `install-begin`, `install-chunk` (по 192 байта), `install-end`, `install-abort`. `iot` пересылает их в `rpc.v1` `transfer`, который принимает только `!PUT`, `!D`, `!END`, `!ABORT` в `apps/`. Цель не может быть `iot` и не может быть запущенным апплетом. Передача без чанков 30 с обрывается сама. Протокол и коды ошибок: [`docs/iot-platform-applets-spec.md`](docs/iot-platform-applets-spec.md), раздел 3.6.3.
* `applet` `info` отдаёт манифест и конфиг `/flash/cfg/<name>.json`, если тот не больше 512 байт.
* Нельзя остановить из консоли `rpc`, `iot`, `coap`, `mqtt`. Транспорт переключается RPC `applet` `transport.set` (ответ `scheduled`, hot-switch ~400 мс). `stop`/`start` для `mqtt`/`coap` → `409 use transport.set`.
* Текст ответа обрезается до 255 байт. Если `rpc.app` не запущен, `cmd` отвечает кодом `503`.
* **Память.** `rpc.app` занимает около 6.5 КБ кучи апплетов. При одновременно запущенных `coap`, `mqtt` и `rpc` `iot` не стартовал (`!ERR out of memory`). Остановите `coap`: `iot` работает по `mqtt`.
* **Фрагментация.** После серии загрузок и выгрузок (в том числе установок по RPC) свободной памяти может хватать, а непрерывного куска под образ уже нет: `start` отвечает `!ERR out of memory`. При проверке установки после нескольких перезапусков `rpc.app` и `iot.app` `iot` (18.4 КБ) не стартовал, хотя суммарно памяти хватало. После перезагрузки он поднялся сразу. Перезагрузка (`reboot`) возвращает чистую кучу.

---

## Загрузка и безопасный режим

Если плата уходит в перезагрузки (апплет падает при старте, зависает `app-loop`, срабатывает `IWDG`), она не должна застрять в цикле. Счётчик неудачных загрузок хранится в **backup SRAM** (`0x40024000`, 4 КБ). Он переживает программный сброс и сброс `IWDG`, но обнуляется при пропадании `VDD`.

| Событие | Результат |
| --- | --- |
| `app-loop` проработал **60 с** | Счётчик обнуляется |
| **3 нездоровые загрузки подряд** | Следующая загрузка — безопасный режим |
| Безопасный режим | Грузятся только `uart`, `http`, `store` (`store` тянет `http`). `iot`, `site`, `coap`, `mqtt` не стартуют. `apps/autostart.txt` **не перезаписывается** |
| Выход | `!BOOT normal` и перезагрузка. Режим липкий: сам он не выключается, чтобы сломанный апплет не давал цикл «3 падения → 1 удачная загрузка» |

Если `autostart.txt` отсутствует, ядро грузит список по умолчанию: `uart`, `http`, `store`, `site`, `iot`.

```mermaid
sequenceDiagram
    participant MCU as Сброс
    participant Guard as boot_guard (backup SRAM)
    participant Loader as ModuleLoader
    participant App as app-loop

    MCU->>Guard: begin(): unhealthy += 1
    alt unhealthy ≤ 3
        Guard->>Loader: autostart.txt (uart, http, store, site, iot, …)
    else 4-я нездоровая загрузка подряд
        Guard->>Loader: безопасный режим: uart, http, store
    end
    App->>Guard: 60 с аптайма → mark_healthy() (unhealthy = 0)
```

**Что ловится:** перезагрузки, зависания `app-loop` (сброс `IWDG`), падения, уходящие в бесконечный цикл (в том числе `HardFault`, обработчик которого зависает).
**Что не ловится:** плата работает, но не отвечает по сети. Такое состояние диагностируется по консоли: `!APPS`, `!BOOT`.

**Защита от падения `uart.app`:** перед загрузкой `uart.app` ядро выставляет флаг `uart_loading` в backup SRAM и снимает его сразу после возврата из `init`. Если `uart.app` падает при инициализации, на следующей загрузке ядро видит оставшийся флаг, сбрасывает его и пропускает `uart` на один запуск — `http` и `store` поднимаются, и исправленный `uart.app` можно залить по сети.

```bash
python tools/uart_upload.py COM3 boot            # статус: running, sticky, unhealthy
python tools/uart_upload.py COM3 boot normal     # выйти из безопасного режима при следующем сбросе
python tools/uart_upload.py COM3 reboot
```

---

## Апплеты

### Формат `.app` и метаданные

Апплет собирается `tools/build_applet.py` с базовым адресом `0` (`-mword-relocations`, `--emit-relocs`, `-nostdlib`, `-Os`). Рядом создаётся манифест `<name>.json` (описание, версия, зависимости, `properties` для UI). Манифест лежит на флеше и не занимает SRAM.

```text
+-----------------------+------------------------+----------------------------+---------+
| AppletHeader (48 Б)   | Тело образа (.text +   | Таблица релокаций          | CRC-32  |
| magic, abi=4, sizes,  | .rodata + .data)       | (смещения R_ARM_ABS32)     | (4 Б)   |
| entry_offset, crc     |                        |                            |         |
+-----------------------+------------------------+----------------------------+---------+
```

Исходники апплетов: `applets/<name>/<name>_applet.cpp`. Общий код из `targets/stm32/src` подключается через `EXTRA_SOURCES` в `tools/build_applet.py`.

### Жизненный цикл и связывание модулей

```mermaid
sequenceDiagram
    participant Loader as ModuleLoader
    participant Flash as /flash/apps/
    participant Heap as SRAM Heap (64 КБ)
    participant Http as http.app (http.v1)
    participant Site as site.app

    Loader->>Flash: открыть site.app, проверить header + CRC-32
    Loader->>Heap: malloc(mem_bytes) + копирование образа + .bss=0
    Loader->>Heap: применить R_ARM_ABS32 релокации (+base)
    Note over Loader: deps=["http"] → сначала загрузить http.app
    Loader->>Http: init(KernelApi*) → net.listen(80)
    Loader->>Site: init(KernelApi*)
    Site->>Loader: applet.get_function("http", "http.v1")
    Loader-->>Site: const HttpApiV1*
    Site->>Http: register_route("/", handler)
    Note over Http,Site: http.refcount = 1 (защита от выгрузки)
    Loader->>Site: stop() → unregister_route("/") → free()
    Note over Http: http.refcount = 0
```

### Набор апплетов

| Апплет | `.app` | Экспорт | Зависимости | Назначение |
| --- | ---: | --- | --- | --- |
| `uart.app` | 5.0 КБ | — | — | Консоль оператора: протокол `!…` по USART2 и SWD-мосту, файлы, апплеты, `!BOOT`, `!WIFI`, `!REBOOT` |
| `http.app` | 7.7 КБ | `http.v1` | — | HTTP/1.1-сервер, маршрутизация, `/api/status`, `/api/led/*`, `/ip`, текстовый 404 |
| `store.app` | 2.7 КБ | — | `http` | Потоковая запись `PUT /flash/<path>`, `PUT /fs/<path>` (`X-Upload-Token`), форматирование |
| `site.app` | 4.3 КБ | — | `http` | Статика и `.gz` из `/flash/site/`, HTML 404 (`/flash/site/404.html` или встроенная) |
| `coap.app` | 10.8 КБ | `coap.v1` | — | RFC 7252 CoAP + Observe + Block1/Block2, UDP или DTLS 1.2 PSK |
| `mqtt.app` | 8.1 КБ | `mqtt.v1` | — | MQTT 5.0 (CONNECT/PUBLISH/SUBSCRIBE/PINGREQ), TCP или TLS |
| `rpc.app` | 6.2 КБ | `rpc.v1` | — | Консоль по RPC (метод `cmd`) и передача файлов для установки (`transfer`) |
| `iot.app` | 21.2 КБ | — | `coap` или `mqtt` (выбирается во время работы) | Клиент Cogitor IoT v1: телеметрия (10 с), NTP, логи, атрибуты, RPC |

---

## Транспорт IoT: выбор во время работы

`iot.app` не содержит собственного сетевого кода. Он работает через `coap.v1` или `mqtt.v1`, то есть через API того транспортного апплета, который **запущен прямо сейчас**. Транспорт не выбирается при сборке: ни переменная CMake, ни макрос не задают его.

**Правило выбора** (при старте `iot` и при каждом его перезапуске):

| Что запущено | Транспорт |
| --- | --- |
| Только `coap` | CoAP |
| Только `mqtt` | MQTT |
| Оба | CoAP (предпочтительный) |
| Ни одного | CoAP: `iot` сам загружает `coap.app` |

**Переключение во время работы:**

| Событие | Реакция `iot.app` |
| --- | --- |
| RPC `applet` `transport.set` | `scheduled` → через ~400 мс unload текущего + load выбранного (без reboot) |
| `applet` `stop`/`start`/`restart` для `mqtt`/`coap` | `409 use transport.set` |
| Внезапная остановка активного транспорта (консоль/crash) | Через 50 мс подключение через второй транспорт |
| Перезапуск `iot` | Транспорт выбирается заново по правилу выше |

`transport.set` отвечает до переключения: RPC идёт по текущему транспорту, его нельзя выгрузить из того же стека.

```mermaid
sequenceDiagram
    participant P as IoT Platform
    participant I as iot.app
    participant C as coap.app
    participant M as mqtt.app

    P->>I: RPC applet {action: transport.set, transport: mqtt}
    I-->>P: ответ «scheduled»
    Note over I: таймер 400 мс
    I->>C: unload()
    I->>M: load() + attach
    Note over I: таймер 50 мс
    I->>P: CONNECT (MQTT, TCP 1883)
```

**Порты.** MQTT всегда на `1883`. CoAP на `5684` (DTLS 1.2 PSK) или `5683` (plain UDP). Выбор между ними задаёт сборочный флаг `IOT_COAP_DTLS` (CMake, по умолчанию `1`). Он передаётся ядру как `config.iot_dtls` и не зависит от того, какой транспорт запущен.

**Интеграция с IoT Platform.** `iot.app` публикует `features: ["applets","rpc","uart"]`, объект `transport` (`active` / `available`) и RPC **`applet`** (`list | info | status | start | stop | restart | remove | transport.set | config-get | config-set | install-*`) плюс **`cmd`**. Все апплеты — `kind: external`. Контракт — в [`docs/iot-platform-applets-spec.md`](docs/iot-platform-applets-spec.md) (общий UI с embed-framework).

Телеметрия `/v1/t` идёт тремя пакетами до 256 байт (лимит CoAP NON без Block1): система и CPU, ёмкости CCMRAM/crypto/внешней flash/SD, а также состояние линии и радио — `wifiRssiDbm`, `wifiChannel`, `wifiSsid`, `linkBaud`, `linkReady`, `linkCrcErrors`, `linkOversize`, `linkRxFrames`, `linkTxFrames`.

![Управление апплетами устройства STM32F407 в Cogitor IoT](docs/iot-device-applets.png)

---

## Что где лежит на железе

### Карта памяти STM32F407VET6 (`ld/STM32F407VE.ld`)

| Область | Адрес | Размер | Содержимое |
| --- | --- | ---: | --- |
| **Flash (код ядра)** | `0x08000000` | 384 КБ | Ядро `hello_rtos`: драйверы, `kernel::rtos`, LittleFS, mbedTLS, `KernelRuntime`, `boot_guard`. Около **103 КБ** (`.text` + `.data`) |
| **Flash (сектор 7)** | `0x08060000` | 128 КБ | `DeviceSecrets` + `FlashConfig` (CRC-32): Wi-Fi, IoT-креды, настройки |
| **Main SRAM (DMA)** | `0x20000000` | 128 КБ | Куча апплетов (64 КБ), стеки `app-loop` (5 КБ) и `esp-driver` (2 КБ), DMA UART, буфер SWD-моста |
| **CCMRAM (non-DMA)** | `0x10000000` | 64 КБ | Пул mbedTLS (20 КБ), `g_esp_net`, LittleFS, `KernelTlsSession`, `ModuleLoader`/`EventLoop` |
| **Backup SRAM** | `0x40024000` | 4 КБ | Счётчик загрузок и флаги `boot_guard` (безопасный режим, `uart_loading`) |

### Файловые системы

```text
W25Q16 (2 МБ, SPI1, LittleFS → /flash/)
├── apps/
│   ├── autostart.txt      # список апплетов автозапуска
│   ├── <name>.app         # бинарники апплетов (uart, http, store, site, iot, coap, mqtt)
│   └── <name>.json        # манифесты метаданных и properties для iot-platform
├── cfg/
│   └── iot.json           # настройки апплета iot (logsEnabled, logLevel)
└── site/                  # статика для site.app

microSD (SDIO, LittleFS → /fs/)
└── boot.txt               # счётчик загрузок платы
```

### Подключение периферии

| Периферия | Пины STM32 | Назначение |
| --- | --- | --- |
| ESP32-C3 (USART3) | PB10 (TX), PB11 (RX) | Мост 802.3 в Wi-Fi (netlink, 460800 → 4.67 Мбод с OVER8, DMA) |
| Консоль (USART2) | PA2 (TX), PA3 (RX) | Логи и `uart.app`, 115200 бод. TX работает; RX на текущей плате не отвечает |
| W25Q16 (SPI1) | PA15 (CS), PB3 (SCK), PB4 (MISO), PB5 (MOSI) | Внешняя флеш 2 МБ (`/flash/`) |
| microSD (SDIO) | PC8–PC12, PD2 | Карта памяти (`/fs/`) |
| LED / heartbeat | PA1 / PD12 | Управляемый LED / системный пульс |
| SWD | PA13 (SWDIO), PA14 (SWCLK) | Прошивка, отладка и SWD-мост консоли. SWO не выведен: PB3 занят W25Q16 |

![STM32F4 → ESP32-C3: прозрачный мост 802.3 по UART (netlink)](docs/esp32c3-stm32f4-uart.svg)

![ST-Link → STM32F4: подключение по SWD](docs/stlink-stm32f4-swd.svg)

---

## Сборка, прошивка и тесты

Требуются `arm-none-eabi-gcc`/`g++`, `cmake`, `ninja`, Python 3 и OpenOCD.

### Корень репозитория: всё сразу

```bash
cmake --preset default
cmake --build --preset default      # firmware + апплеты + хост-тесты + мост ESP32-C3

cmake --build build --target firmware       # только STM32
cmake --build build --target host-tests     # только сборка хост-тестов
cmake --build build --target host-test-run  # сборка + ctest
cmake --build build --target esp32c3        # только мост ESP32-C3
cmake --build build --target esp32c3-flash  # прошивка моста (нужен -DIDF_PORT=COM6)
```

Прежде чем вызывать под-сборки, корень пересобирает их конфигурацию, поэтому изменения в `CMakeUserPresets.json` и `.env` подхватываются без чистки. Детали:

* ESP-IDF ищется по `IDF_PATH` (переменная окружения или `-DIDF_PATH=<esp-idf>`). Без него корень собирает firmware и тесты, а `esp32c3` пропускается с сообщением.
* Хост-пресет выбирается автоматически: `host-local` из `tests/CMakeUserPresets.json`, если он там объявлен, иначе `host`. Переопределяется через `-DHOST_TEST_PRESET=<preset>`.
* Пресет STM32 по умолчанию `stm32-debug`, переопределяется через `-DSTM32_PRESET=stm32-release`.
* Корень передаёт найденный `CMAKE_MAKE_PROGRAM` (ninja) в под-сборки; если ninja не в `PATH` при конфигурации корня, задайте его явно: `-DCMAKE_MAKE_PROGRAM=<path>`.

### STM32: команды из каталога таргета

```bash
cd targets/stm32

# 1. Микроядро + все апплеты и манифесты: build/debug/apps/*.{app,json}
cmake --preset stm32-debug
cmake --build --preset stm32-debug --target hello_rtos applets

# 2. Запись секретов в сектор 7 Flash (один раз)
cmake --build --preset stm32-debug --target provision_secrets

# 3. Прошивка микроядра по SWD
cmake --build --preset stm32-debug --target flash_hello_rtos

# 4. Из корня репозитория: заливка .app + .json и запуск апплетов по SWD
cd ../..
python tools/uart_upload.py swd put-apps targets/stm32/build/debug/apps
python tools/uart_upload.py swd start iot
python tools/uart_upload.py swd apps

# Обновление по сети через store.app (требует UPLOAD_TOKEN):
python tools/publish_apps.py <device-ip>
python tools/publish_site.py <device-ip>
```

### Прошивка моста ESP32-C3 (`targets/esp32c3/`)

Отдельный проект ESP-IDF 5.5.1: Wi-Fi STA, прозрачный мост 802.3 и OTA в два слота. Собирается независимо от ядра (из корня те же шаги выполняют `esp32c3` и `esp32c3-flash`):

```bash
cd targets/esp32c3
idf.py set-target esp32c3
idf.py build
idf.py -p <port> flash monitor
```

UART1 моста: TX GPIO4 → PB11, RX GPIO5 ← PB10, GND общий. NVS модуля хранит ssid/pass, если `WIFI_CONFIG` пришёл с флагом `SAVE`. Форматы `WIFI_STATUS`, `WIFI_SCAN`, `IF_INFO`, `STATS` и OTA зафиксированы в `common/netlink/net_link_proto.h`.

### Обновление с прошивки без `uart.app`

Ядро до ABI 4 с таблицей `console` не умеет запускать `uart.app`. Порядок обновления:

1. Залить файлы с работающей старой прошивкой по SWD, не меняя `autostart.txt`: `put targets/stm32/build/debug/apps/uart.app apps/uart.app` и `uart.json`.
2. Записать `autostart.txt`, где `uart` стоит первым. Старое ядро читает этот файл только при загрузке, поэтому до перепрошивки ничего не меняется.
3. Прошить новое ядро (`flash_hello_rtos`) и проверить `swd ping`, `swd apps`, `swd boot`.

Если записать `uart` в `autostart.txt` до прошивки, старое ядро при следующей перезагрузке запустит `uart.app` без таблицы `console` и может упасть.

### Хост-тесты (doctest + CTest)

Ядро (`EventLoop`, `NetMux`, netlink-кодек и политика default-netif, `ModuleLoader`, протокол `UartLoader`, политика безопасного режима `boot_policy`), кодеки и апплеты тестируются на хосте. Тесты `iot.app` покрывают оба транспорта и переключение между ними:

```bash
cmake -S tests -B build/host-tests
cmake --build build/host-tests
ctest --test-dir build/host-tests --output-on-failure
```
