# hello_rtos — микроядро и динамические апплеты (ABI 4) на STM32F407VET6

Прошивка для платы **DevEBox STM32F4XX M** (STM32F407VET6, Cortex-M4F, 168 МГц, 512 КБ Flash, 128 КБ SRAM + 64 КБ CCMRAM) со встроенным вытесняющим планировщиком **`kernel::rtos`**.

Главная идея проекта — **чистое микроядро + загружаемые DLL-апплеты (ABI 4)**. В прошивке нет ни HTTP, ни CoAP, ни MQTT, ни логики IoT-платформы, ни встроенных приложений: всё это хранится на внешней SPI-флеш в `/flash/apps/*.app` и подгружается в RAM по требованию. Апплеты можно обновлять, запускать и останавливать на лету без перепрошивки и перезагрузки MCU.

> Живой мониторинг работающей платы: [iot.cogitor.dev](https://iot.cogitor.dev) (логин `cogitor`, пароль `demodemo`).

![Дашборд мониторинга STM32F407 · CPU & Memory](docs/iot-monitoring-dashboard.png)

---

## Общая архитектура

![Архитектура микроядра hello_rtos и апплетов ABI 4](docs/architecture.svg)

Система разделена на два уровня с версионированной границей **`KernelApi` (ABI 4)**:

1. **Микроядро (`src-rtos/`)** владеет железом, вытесняющим планировщиком `kernel::rtos`, LittleFS, mbedTLS, сетевым мультиплексором и загрузчиком модулей.
2. **Апплеты (`src-applet/`)** — переносимые бинарные модули без libc (`-nostdlib`, ETL вместо STL), общающиеся с ядром через `KernelApi`, а друг с другом — через экспортируемые C-интерфейсы (`get_function`).

---

## Микроядро (`src-rtos/kernel/`)

Ядро работает на собственном компактном планировщике **`kernel::rtos`** (`rtos.{h,cpp}` + `rtos_port_cm4f.S`: Cortex-M4F `PendSV` с lazy FPU, O(1) приоритетный битмап до 8 потоков, `Event`, `Mutex`, `sleep_ms`, `stack_unused_bytes`, `cpu_permille`).

| Приоритет | Поток | Стек | Роль |
| --- | --- | ---: | --- |
| `0` | `esp-driver` | 2048 Б | Единственный владелец USART3 (DMA RX): `EspAtNetDriver`, разбор `+IPD`, склейка UDP |
| `1` | `app-loop` | 5120 Б | Кооперативный `EventLoop`, `NetMux`, `ModuleLoader`, `UartLoader` (USART2 + SWD), все апплеты, heartbeat PD12 (500 мс) и аппаратный `IWDG` (8 с) |

### Подсистемы ядра

* **`EventLoop`** — одноразовые/периодические таймеры, `post()`-колбэки и шина событий (`KERNEL_EVT_NET_UP`, `KERNEL_EVT_NET_DOWN`).
* **`NetMux` + `EspAtNetDriver`** — мультиплексор до 5 TCP/UDP-сокетов поверх ESP32-C3 (ESP-AT, 460800 бод, DMA), сборка UDP-датаграмм >256 Б и эфемерные локальные UDP-порты.
* **`KernelCrypto`** — mbedTLS 3.6.8 (пул 20 КБ и сессия в CCMRAM): аппаратный RNG STM32F407, SHA-256, HMAC, AES-128-CCM и `tls_wrap()` поверх `KernelSocket` для **DTLS 1.2 PSK** и **TLS 1.2 PSK**.
* **`ModuleLoader`** — загрузка `.app` с флеша, проверка CRC-32, релокация `R_ARM_ABS32`, авторазрешение зависимостей, подсчёт ссылок (`refcount`), `get_function()` и `apps/autostart.txt`.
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

### Формат `.app` и метаданные

Апплет собирается `tools/build_applet.py` с базовым адресом `0` (`-mword-relocations`, `--emit-relocs`, `-nostdlib`, `-Os`). Рядом с бинарником генерируется минифицированный манифест `<name>.json` (описание, версия, зависимости, `properties` для UI — хранится на флеше и занимает **0 Б в SRAM**).

```text
+-----------------------+------------------------+----------------------------+---------+
| AppletHeader (48 Б)   | Тело образа (.text +   | Таблица релокаций          | CRC-32  |
| magic, abi=4, sizes,  | .rodata + .data)       | (смещения R_ARM_ABS32)     | (4 Б)   |
| entry_offset, crc     |                        |                            |         |
+-----------------------+------------------------+----------------------------+---------+
```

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
| `http.app` | 7.1 КБ | `http.v1` | — | HTTP/1.1-сервер, маршрутизация, `/api/status`, `/api/led/*`, `/ip`, plain 404 |
| `site.app` | 4.3 КБ | — | `http` | Статика и `.gz` из `/flash/site/`, HTML 404 (`/flash/site/404.html` или встроенная) |
| `store.app` | 2.7 КБ | — | `http` | Потоковая запись `PUT /flash/<path>`, `PUT /fs/<path>` (`X-Upload-Token`), форматирование |
| `coap.app` | 10.8 КБ | `coap.v1` | — | RFC 7252 CoAP + Observe + Block1/Block2, UDP или DTLS 1.2 PSK |
| `mqtt.app` | 7.4 КБ | `mqtt.v1` | — | MQTT 5.0 (CONNECT/PUBLISH/SUBSCRIBE/PINGREQ), TCP или TLS |
| `iot.app` | 14.8 КБ | — | `coap` / `mqtt` | Клиент Cogitor IoT v1: телеметрия (10 с), NTP, логи, атрибуты, RPC |

### Интеграция с IoT Platform

`iot.app` публикует read-only атрибут **`features: ["applets"]`** и поддерживает RPC **`applet`** (`list | info | start | stop | restart | remove`) и **`applet-config`**. Подробная спецификация для фронтенда и бэкенда платформы — в [`docs/iot-platform-applets-spec.md`](docs/iot-platform-applets-spec.md).

---

## Что где лежит на железе

### Карта памяти STM32F407VET6 (`ld/STM32F407VE.ld`)

| Область | Адрес | Размер | Занято | Содержимое |
| --- | --- | ---: | ---: | --- |
| **Flash (код ядра)** | `0x08000000` | 384 КБ | **105.5 КБ (26.8%)** | Микроядро `hello_rtos`: драйверы, `kernel::rtos`, LittleFS, mbedTLS, `KernelRuntime` |
| **Flash (сектор 7)** | `0x08060000` | 128 КБ | 4 КБ | `DeviceSecrets` + `FlashConfig` (CRC-32): Wi-Fi, IoT-креды, настройки |
| **Main SRAM (DMA)** | `0x20000000` | 128 КБ | **78 КБ (60.9%)** | Куча апплетов (64 КБ), стеки `app` (5 КБ) + `esp` (2 КБ), DMA UART (2 КБ), SWD-мост (1 КБ) |
| **CCMRAM (non-DMA)** | `0x10000000` | 64 КБ | **40.9 КБ (62.4%)** | Пул mbedTLS (20 КБ), `g_esp_net` (8 КБ), LittleFS (2 × 3.1 КБ), `KernelTlsSession` (3 КБ), `ModuleLoader`/`EventLoop` |

### Файловые системы

```text
W25Q16 (2 МБ, SPI1, LittleFS → /flash/)
├── apps/
│   ├── autostart.txt      # список апплетов автозапуска
│   ├── <name>.app         # бинарники апплетов (http, site, store, coap, mqtt, iot)
│   └── <name>.json        # манифесты метаданных и properties для iot-platform
├── cfg/
│   └── iot.json           # сохранённые настройки апплета iot (logsEnabled, logLevel)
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
# 1. Сборка микроядра и всех 6 апплетов + манифестов (build/debug/apps/*.{app,json})
cmake --preset stm32-debug
cmake --build --preset stm32-debug --target hello_rtos applets

# 2. Запись секретов в сектор 7 Flash (один раз)
cmake --build --preset stm32-debug --target provision_secrets

# 3. Прошивка микроядра по SWD
cmake --build --preset stm32-debug --target flash_hello_rtos

# 4. Заливка .app + .json и запуск апплетов по SWD (или COM3)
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
