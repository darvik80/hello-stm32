# hello_rtos — микроядро и динамические апплеты на STM32F407VET6

Прошивка для платы **DevEBox STM32F4XX M** (STM32F407VET6, Cortex-M4F, 168 МГц, 512 КБ Flash, 128 КБ SRAM + 64 КБ CCMRAM) со встроенным вытесняющим планировщиком `kernel::rtos`.

Главная идея проекта — **разделение на компактное микроядро и загружаемые DLL-апплеты (ABI 4)**. В самой прошивке нет ни HTTP, ни CoAP, ни MQTT, ни логики IoT-платформы, ни встроенных приложений: всё это живёт на внешней SPI-флеш в виде `.app`-модулей и подгружается в RAM по требованию. Апплеты можно обновлять, запускать и останавливать на лету без перепрошивки и перезагрузки микроконтроллера.

> Живой мониторинг работающей платы (телеметрия, логи, атрибуты, управление апплетами): [iot.cogitor.dev](https://iot.cogitor.dev) (логин `cogitor`, пароль `demodemo`).

![Дашборд мониторинга STM32F407 · CPU & Memory](docs/iot-monitoring-dashboard.png)

---

## Общая архитектура

![Архитектура микроядра hello_rtos и апплетов ABI 4](docs/architecture.svg)

Система разделена на два уровня с жёсткой границей **`KernelApi` (ABI 4)**:

1. **Микроядро (`src-rtos/`)** владеет железом, файловыми системами, криптографией (mbedTLS), сетевым мультиплексором и загрузчиком модулей.
2. **Апплеты (`src-applet/`)** — переносимые бинарные модули без libc (`-nostdlib`, ETL вместо STL), которые взаимодействуют с миром только через `KernelApi` и экспортируемые интерфейсы других апплетов.

---

## Микроядро (`src-rtos/kernel/`)

Ядро работает на собственном компактном вытесняющем планировщике **`kernel::rtos`** (`src-rtos/kernel/rtos.{h,cpp}` + `rtos_port_cm4f.S`, Cortex-M4F PendSV с lazy FPU, O(1) приоритетный битмап до 8 потоков, `Event`, `Mutex`, `sleep_ms`, `stack_slack`, CPU-метрика). Все апплеты исполняются кооперативно в одном потоке `TProcApp`, поэтому им не нужны мьютексы для общения друг с другом.

| Приоритет | Процесс | Стек | Роль |
| --- | --- | ---: | --- |
| `pr0` | `TProcEsp` | 2048 Б | Единственный владелец USART3 (DMA RX): `EspAtNetDriver`, разбор `+IPD`, склейка UDP |
| `pr1` | `TProcApp` | 5120 Б | Кооперативный `EventLoop`, `NetMux`, `ModuleLoader`, `UartLoader` (USART2 + SWD), все апплеты, heartbeat PD12 и IWDG (8 с) |

### Подсистемы ядра

* **`EventLoop`** — одноразовые/периодические таймеры, `post()`-колбэки и шина событий (`KERNEL_EVT_NET_UP`, `KERNEL_EVT_NET_DOWN`). Спит на `OS::TEventFlag` до следующего таймера или события.
* **`NetMux` + `EspAtNetDriver`** — мультиплексор до 5 TCP/UDP-сокетов поверх ESP32-C3 (ESP-AT, 460800 бод, DMA). Поддерживает TCP-серверы, исходящие TCP/UDP-клиенты и сборку UDP-датаграмм >256 Б.
* **`KernelCrypto`** — mbedTLS 3.6.8 (буферы в CCMRAM): аппаратный RNG STM32F407, SHA-256, HMAC, AES-128-CCM и обёртка `tls_wrap()` поверх `KernelSocket` для **DTLS 1.2 PSK** и **TLS 1.2 PSK**.
* **`ModuleLoader`** — загрузка `.app` с флеша, проверка CRC-32, релокация `R_ARM_ABS32`, авторазрешение зависимостей, подсчёт ссылок (`refcount`), `get_function()` и персистентный `autostart.txt`.
* **`UartLoader`** — загрузка файлов и управление апплетами (`!PING`, `!LS`, `!PUT`, `!RM`, `!START`, `!STOP`, `!APPS`, `!REBOOT`) по **USART2** и по **SWD RTT-мосту** через OpenOCD без остановки CPU.

### Контракт `KernelApi` (ABI 4, `src-rtos/kernel/kernel_api.h`)

| Подсистема | Что предоставляет апплетам |
| --- | --- |
| `sys` | `now_ms`, `uptime_s`, `reboot`, `alloc`/`free`, `metrics` (CPU, RAM, Flash) |
| `loop` | `timer_add`, `timer_cancel`, `post`, `on_event`, `off_event` |
| `log` | `write`, `level`, `set_level`, `set_sink` (перехват логов в облако) |
| `hw` | `led_get`, `led_set`, `board_info` |
| `config` | `wifi_ssid/pass`, `upload_token`, `iot_host/port/product/device/token/transport/dtls` |
| `fs` | LittleFS на `/flash` и `/fs`: `stat`, `list_dir`, `remove`, потоковые `read`/`write`, `format` |
| `net` | `is_up`, `ip`, `listen`, `connect`, `send`, `close`, `close_listener` |
| `crypto` | `random`, `sha256`, `hmac_sha256`, `aes_ccm_*`, `tls_wrap/send/close` |
| `applet` | `load`, `unload`, `state`, `get_function`, `count`, `info` |

---

## Как устроены и работают апплеты

### Формат `.app`

Апплет собирается `tools/build_applet.py` с базовым адресом `0` (`-mword-relocations`, `--emit-relocs`, `-nostdlib`, `-Os`) и упаковывается в бинарный контейнер:

```text
+-----------------------+------------------------+----------------------------+---------+
| AppletHeader (48 Б)   | Тело образа (.text +   | Таблица релокаций          | CRC-32  |
| magic, abi=4, sizes,  | .rodata + .data)       | (массив смещений R_ARM_    | (4 Б)   |
| entry_offset, crc     |                        |  ABS32 для правки адресов) |         |
+-----------------------+------------------------+----------------------------+---------+
```

Каждый апплет экспортирует структуру `AppletModule` с полями `name`, `deps[]` (список зависимостей), `init(const KernelApi*)`, `stop()` и `get_function(const char* name)` (аналог `GetProcAddress` в DLL).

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
    Note over Http,Site: http.refcount = 1 (нельзя выгрузить, пока жив site)
    Loader->>Site: stop() → unregister_route("/") → free()
    Note over Http: http.refcount = 0
```

### Набор апплетов

| Апплет | Размер `.app` | Экспорт | Зависимости | Назначение |
| --- | ---: | --- | --- | --- |
| `http.app` | 7.1 КБ | `http.v1` | — | HTTP/1.1-сервер, маршрутизация, `/api/status`, `/api/led/*`, `/ip`, plain 404 |
| `site.app` | 4.3 КБ | — | `http` | Статика и `.gz` из `/flash/site/`, HTML-страница 404 (`/flash/site/404.html` или встроенная) |
| `store.app` | 2.7 КБ | — | `http` | Потоковая запись `PUT /flash/<path>`, `PUT /fs/<path>` (`X-Upload-Token`), форматирование |
| `coap.app` | 10.8 КБ | `coap.v1` | — | RFC 7252 CoAP + Observe + Block1/Block2, UDP или DTLS 1.2 PSK |
| `mqtt.app` | 7.4 КБ | `mqtt.v1` | — | MQTT 5.0 (CONNECT/PUBLISH/SUBSCRIBE/PINGREQ), TCP или TLS |
| `iot.app` | 13.6 КБ | — | `coap` / `mqtt` | Клиент Cogitor IoT v1: телеметрия (10 с), NTP, логи, атрибуты, RPC |

### Контракт управления апплетами в IoT Platform

`iot.app` публикует read-only атрибут **`features: ["applets"]`** и регистрирует RPC-методы:
* **`applet`** (`action`: `list | start | stop | restart | remove`, `name`) — список установленных/запущенных апплетов с `state`, `ram`, `refs` и управление их жизненным циклом;
* **`applet-config`** (`name`, `autostart`) — чтение и настройка автозапуска;
* **`led`**, **`reboot`**, **`rpc-list`** — управление LED D2, перезагрузка и каталог методов.

---

## Что где лежит на железе

### Карта памяти STM32F407VET6 (`ld/STM32F407VE.ld`)

| Область | Адрес | Размер | Занято | Содержимое |
| --- | --- | ---: | ---: | --- |
| **Flash (код ядра)** | `0x08000000` | 384 КБ | **105.9 КБ (26.9%)** | Микроядро `hello_rtos`: драйверы, scmRTOS, LittleFS, mbedTLS, `KernelRuntime` |
| **Flash (сектор 7)** | `0x08060000` | 128 КБ | 4 КБ | `DeviceSecrets` + `FlashConfig` (CRC-32): Wi-Fi, IoT-креды, настройки |
| **Main SRAM (DMA)** | `0x20000000` | 128 КБ | **~15 КБ статика + 64 КБ куча** | DMA-буферы, стеки 4 процессов, куча (`__heap_end`) для `.app`, стек ISR. При 5 запущенных апплетах свободно **~61–85 КБ** |
| **CCMRAM (non-DMA)** | `0x10000000` | 64 КБ | **40.9 КБ (62.4%)** | `EventLoop`, `NetMux`, `ModuleLoader`, `UartLoader`, `EspAtNetDriver`, буферы mbedTLS |

### Файловые системы

```text
W25Q16 (2 МБ, SPI1, LittleFS → /flash/)
├── apps/
│   ├── autostart.txt      # список апплетов автозапуска
│   ├── http.app           # HTTP/1.1-сервер
│   ├── site.app           # статика сайта
│   ├── store.app          # PUT-загрузчик файлов
│   ├── coap.app           # CoAP + DTLS клиент
│   ├── mqtt.app           # MQTT 5.0 + TLS клиент
│   └── iot.app            # клиент Cogitor IoT v1
└── site/
    ├── index.html.gz
    ├── cat-broken.jpg
    └── favicon.ico

microSD (SDIO, LittleFS → /fs/)
└── boot.txt               # счётчик загрузок платы
```

### Подключение периферии

| Периферия | Пины STM32 | Назначение |
| --- | --- | --- |
| ESP32-C3 (USART3) | PB10 (TX), PB11 (RX) | Wi-Fi / TCP / UDP (ESP-AT, 460800 бод, DMA) |
| Консоль / загрузчик (USART2) | PA2 (TX), PA3 (RX) | Логи и `UartLoader` (115200 бод) |
| W25Q16 (SPI1) | PA15, PB3, PB4, PB5 | Внешняя флеш 2 МБ (`/flash/`) |
| microSD (SDIO) | PC8–PC12, PD2 | Карта памяти (`/fs/`) |
| LED D2 / heartbeat | PA1 / PD12 | Управляемый LED / системный пульс |
| SWD | PA13, PA14 | Прошивка, отладка и SWD-мост `UartLoader` |

![STM32F4 → ESP32-C3: интернет-шлюз по UART (ESP-AT)](docs/esp32c3-stm32f4-uart.svg)

![ST-Link → STM32F4: подключение по SWD](docs/stlink-stm32f4-swd.svg)

---

## Сборка, прошивка и тесты

Требуются `arm-none-eabi-gcc`/`g++`, `cmake`, `ninja`, Python 3 и OpenOCD.

```bash
# 1. Сборка микроядра и всех 6 апплетов (build/debug/apps/*.app)
cmake --preset stm32-debug
cmake --build --preset stm32-debug --target hello_rtos applets

# 2. Запись секретов в сектор 7 Flash (один раз)
cmake --build --preset stm32-debug --target provision_secrets

# 3. Прошивка микроядра по SWD
cmake --build --preset stm32-debug --target flash_hello_rtos

# 4. Заливка и запуск апплетов по SWD (или COM3)
python tools/uart_upload.py swd put-apps build/debug/apps
python tools/uart_upload.py swd start iot
python tools/uart_upload.py swd apps

# Или обновление по сети через store.app (требует UPLOAD_TOKEN):
python tools/publish_apps.py <device-ip>
python tools/publish_site.py <device-ip>
```

### Хост-тесты (doctest + CTest)

Ядро (`EventLoop`, `NetMux`, `NetIpd`, `ModuleLoader`, `UartLoader`), кодеки и все 6 апплетов тестируются на хосте:

```bash
cmake -S tests -B build/host-tests
cmake --build build/host-tests
ctest --test-dir build/host-tests --output-on-failure
```
