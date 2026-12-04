# hello_rtos — микроядро и динамические апплеты (ABI 4) на STM32F407VET6

Прошивка `hello_rtos` для платы **DevEBox STM32F4XX M** (STM32F407VET6, Cortex-M4F, 168 МГц, 512 КБ Flash, 128 КБ SRAM + 64 КБ CCMRAM) на базе **scmRTOS v5.2.0**.

В основе лежит **микроядерная архитектура с DLL-апплетами (ABI 4)**: в самой прошивке нет ни HTTP, ни CoAP, ни MQTT, ни IoT-логики, ни встроенных апплетов. Микроядро предоставляет драйверы железа, криптографию, файловые системы, мультиплексор сокетов и загрузчик модулей; все прикладные сервисы живут на внешней SPI-флеш в `/flash/apps/*.app`, загружаются в RAM по требованию и могут обновляться на лету без перепрошивки и перезагрузки MCU.

## Живой мониторинг

Телеметрию, логи, события и состояние апплетов работающей платы можно посмотреть вживую на [iot.cogitor.dev](https://iot.cogitor.dev) (логин `cogitor`, пароль `demodemo`, подробнее о платформе — [IoT Platform · Cogitor](https://cogitor.dev/iot-platform)).

![Дашборд мониторинга STM32F407 · CPU & Memory](docs/iot-monitoring-dashboard.png)

---

## Общая архитектура

```mermaid
flowchart TB
    subgraph Apps["Динамические апплеты в SRAM (/flash/apps/*.app, ABI 4, -nostdlib + ETL)"]
        site["site.app<br/>(статика /flash/site)"]
        store["store.app<br/>(PUT /flash, /fs)"]
        http["http.app<br/>export: http.v1"]
        iot["iot.app<br/>(Cogitor IoT v1)"]
        coap["coap.app<br/>export: coap.v1"]
        mqtt["mqtt.app<br/>export: mqtt.v1"]
        site -->|get_function| http
        store -->|get_function| http
        iot -->|get_function| coap
        iot -.->|альтернатива| mqtt
    end

    subgraph Kernel["Микроядро hello_rtos (106 КБ Flash, 4 процесса scmRTOS)"]
        api["KernelApi v4<br/>sys · loop · log · hw · config · fs · net · crypto · applet"]
        loop["EventLoop + ModuleLoader + UartLoader (TProcApp)"]
        net["NetMux + EspAtNetDriver (TProcEsp, USART3 DMA)"]
        crypto["KernelCrypto (mbedTLS 3.6.8 TLS/DTLS 1.2 PSK + HW RNG)"]
        fs["LittleFS: /flash (W25Q16 SPI1) + /fs (microSD SDIO)"]
        api --> loop
        api --> net
        api --> crypto
        api --> fs
    end

    http --> api
    coap --> api
    mqtt --> api
    iot --> api
    site --> api
    store --> api
```

---

## Микроядро (`src-rtos/kernel/`)

Микроядро работает в **4 процессах scmRTOS** (все апплеты исполняются кооперативно в одном потоке `TProcApp` без мьютексов между собой):

| Приоритет | Процесс | Стек | Назначение |
| --- | --- | ---: | --- |
| `pr0` | `TProcTick` | 256 Б | Системный тикер (500 мс) и подсчёт загрузки CPU |
| `pr1` | `TProcBlink` | 384 Б | Heartbeat-светодиод PD12 |
| `pr2` | `TProcEsp` | 2048 Б | Единственный владелец USART3 (DMA RX): `EspAtNetDriver`, разбор `+IPD`, сборка UDP-датаграмм |
| `pr3` | `TProcApp` | 5120 Б | Кооперативный `EventLoop`, `NetMux`, `UartLoader` (USART2 + SWD), `ModuleLoader` и все апплеты |

### Подсистемы ядра

* **`EventLoop` (`event_loop.*`)** — кооперативный цикл событий: одноразовые и периодические таймеры, отложенные колбэки (`post`), шина событий (`KERNEL_EVT_NET_UP`, `KERNEL_EVT_NET_DOWN`). Спит на `OS::TEventFlag` с пробуждением из ISR и от `TProcEsp`.
* **`NetMux` + `EspAtNetDriver` (`net_mux.*`, `net_ipd.*`, `esp_at_net_driver.*`)** — неблокирующий мультиплексор до 5 TCP/UDP-сокетов поверх ESP32-C3 (ESP-AT, 460800 бод, DMA). Поддерживает TCP-серверы (`listen`), исходящие TCP/UDP-клиенты (`connect`), сборку фрагментированных UDP-пакетов (>256 Б) и эфемерные локальные UDP-порты.
* **`KernelCrypto` (`kernel_crypto.*`)** — обёртка над mbedTLS 3.6.8: аппаратный RNG STM32F407, SHA-256, HMAC-SHA256, AES-128-CCM и прозрачная обёртка `tls_wrap()` поверх любого `KernelSocket` (поддерживает и **DTLS 1.2 PSK** для CoAPS, и **TLS 1.2 PSK** для MQTTS). Рабочие буферы размещены в `CCMRAM_BSS`.
* **`ModuleLoader` (`module_loader.*`)** — загрузчик `.app`-образов из `/flash/apps/`: проверка заголовка `AppletHeader` и CRC-32, выделение памяти в куче, применение `R_ARM_ABS32`-релокаций, автоматическая подгрузка зависимостей, подсчёт ссылок (`refcount`), разрешение экспортируемых C-таблиц через `get_function(applet, "iface.v1")`, сохранение и восстановление `apps/autostart.txt`.
* **`UartLoader` (`uart_loader.*`)** — текстово-бинарный загрузчик файлов и управления апплетами (`!PING`, `!LS`, `!PUT`, `!RM`, `!START`, `!STOP`, `!APPS`, `!REBOOT`). Работает одновременно по **USART2** (`PA2/PA3`) и по **SWD RTT-мосту** (`g_swd_loader_bridge` в SRAM, через OpenOCD без остановки CPU).

### Контракт `KernelApi` (ABI 4, `src-rtos/kernel/kernel_api.h`)

Единственная точка входа в ядро, передаваемая в `init(const KernelApi*)` каждого апплета:

| Поле | Интерфейс | Что предоставляет |
| --- | --- | --- |
| `sys` | `KernelSysApi` | `now_ms`, `uptime_s`, `reboot`, `alloc`/`free`, `metrics` (CPU, RAM, Flash) |
| `loop` | `KernelLoopApi` | `timer_add`, `timer_cancel`, `post`, `on_event`, `off_event` |
| `log` | `KernelLogApi` | `write`, `level`, `set_level`, `set_sink` (перехват логов для отправки в облако) |
| `hw` | `KernelHwApi` | `led_get`, `led_set`, `board_info` (`app_name`, `version`, `vendor`, `model`, `chip`) |
| `config` | `KernelConfigApi` | `wifi_ssid`, `wifi_pass`, `upload_token`, `iot_host/port/product/device/token/transport/dtls` |
| `fs` | `KernelFsApi` | `mounted`, `usage`, `stat`, `list_dir`, `remove`, потоковые `open_read`/`read_at` и `write_begin`/`write_chunk`/`write_end`, `format` для `KERNEL_VOL_FLASH` и `KERNEL_VOL_CARD` |
| `net` | `KernelNetApi` | `is_up`, `ip`, `listen`, `connect`, `send`, `close`, `close_listener` |
| `crypto` | `KernelCryptoApi` | `random`, `sha256`, `hmac_sha256`, `aes_ccm_encrypt/decrypt`, `tls_wrap/send/close` |
| `applet` | `KernelAppletApi` | `load`, `unload`, `state`, `get_function`, `count`, `info` |

---

## Что где лежит на железе

### 1. Карта памяти STM32F407VET6 (`ld/STM32F407VE.ld`)

| Область | Адрес | Размер | Занято | Что внутри |
| --- | --- | ---: | ---: | --- |
| **Internal Flash (код)** | `0x08000000` | 384 КБ | **105.9 КБ (26.9%)** | Микроядро `hello_rtos`: таблица векторов, драйверы, scmRTOS, LittleFS, mbedTLS, `KernelRuntime` |
| **Internal Flash (сектор 7)** | `0x08060000` | 128 КБ | 4 КБ | `DeviceSecrets` + `FlashConfig` (CRC-32): Wi-Fi SSID/пароль, IoT host/product/device/token, настройки логов. Прошивается отдельно (`provision_secrets`) |
| **Main SRAM (DMA-доступная)** | `0x20000000` | 128 КБ | **~15 КБ статика + 64 КБ куча** | Статические данные ядра, DMA-буферы UART/SPI/SDIO, стеки 4 процессов, ограниченная куча (`__heap_end`, 64 КБ) для загруженных `.app`, стек ISR. С 5 активными апплетами свободно **~74–85 КБ** |
| **CCMRAM (non-DMA)** | `0x10000000` | 64 КБ | **40.9 КБ (62.4%)** | `EventLoop`, `NetMux`, `ModuleLoader`, `UartLoader`, `EspAtNetDriver`, рабочие буферы mbedTLS (`CCMRAM_BSS`, обнуляется в `startup.c`) |

### 2. Внешняя память и файловые системы

```text
W25Q16 (2 МБ, SPI1, LittleFS → /flash/)
├── apps/
│   ├── autostart.txt      # список апплетов, запускаемых при старте (сохраняется автоматически)
│   ├── http.app           # ~9.6 КБ  — HTTP/1.1-сервер (экспорт http.v1)
│   ├── site.app           # ~1.7 КБ  — статика сайта (зависит от http)
│   ├── store.app          # ~2.7 КБ  — PUT-загрузка и форматирование (зависит от http)
│   ├── coap.app           # ~10.8 КБ — CoAP + Observe + Block1/2 + DTLS (экспорт coap.v1)
│   ├── mqtt.app           # ~7.4 КБ  — MQTT 5.0 + TLS (экспорт mqtt.v1)
│   └── iot.app            # ~12.2 КБ — Cogitor IoT v1 клиент (подгружает coap или mqtt)
└── site/
    ├── index.html.gz      # главная страница веб-интерфейса
    ├── cat-broken.jpg     # статические ассеты
    └── favicon.ico

microSD (SDIO, LittleFS → /fs/)
└── boot.txt               # счётчик загрузок платы (инкрементируется при старте)
```

---

## Железо и распиновка

| Периферия | Пины STM32 | Назначение |
| --- | --- | --- |
| ESP32-C3 (USART3) | PB10 (TX), PB11 (RX) | AT-команды и сетевые потоки (DMA, burst-end) |
| Консоль / загрузчик (USART2) | PA2 (TX), PA3 (RX) | Логи, `printf` и `UartLoader` (115200 бод) |
| W25Q16 (SPI1) | PA15 (CS), PB3 (SCK), PB4 (MISO), PB5 (MOSI) | Внешняя флеш 2 МБ (`/flash/`) |
| microSD (SDIO) | PC8–PC12, PD2 | Карта памяти (`/fs/`, LittleFS) |
| LED D2 | PA1 (active-low) | Индикатор, управляется по HTTP и RPC |
| LED heartbeat | PD12 | Системный пульс |
| SWD | PA13 (SWDIO), PA14 (SWCLK) | Прошивка, отладка и SWD-мост `UartLoader` |

![STM32F4 → ESP32-C3: интернет-шлюз по UART (ESP-AT)](docs/esp32c3-stm32f4-uart.svg)

![ST-Link → STM32F4: подключение по SWD](docs/stlink-stm32f4-swd.svg)

---

## Апплеты (ABI 4)

Апплеты компилируются без libc (`-nostdlib`, `-Os`, `-mword-relocations`, `--emit-relocs`, ETL вместо STL) с базой `0` и упаковываются `tools/build_applet.py` в `.app`: заголовок `AppletHeader` (48 Б), тело образа, таблица `R_ARM_ABS32`-релокаций и CRC-32.

| Апплет | Размер `.app` | Экспорт | Зависимости | Назначение |
| --- | ---: | --- | --- | --- |
| `http.app` | 9.6 КБ | `http.v1` | — | HTTP/1.1-сервер, маршрутизация, `/api/status`, `/api/led/*`, `/ip`, страница 404 |
| `site.app` | 1.7 КБ | — | `http` | Раздача статики и `.gz` из `/flash/site/` |
| `store.app` | 2.7 КБ | — | `http` | Потоковая запись `PUT /flash/<path>`, `PUT /fs/<path>` (`X-Upload-Token`), форматирование |
| `coap.app` | 10.8 КБ | `coap.v1` | — | CoAP (RFC 7252) + Observe (RFC 7641) + Block1/Block2 (RFC 7959), UDP или DTLS 1.2 PSK |
| `mqtt.app` | 7.4 КБ | `mqtt.v1` | — | MQTT 5.0 (CONNECT/PUBLISH/SUBSCRIBE/PINGREQ), TCP или TLS |
| `iot.app` | 12.2 КБ | — | `coap` / `mqtt` | Клиент Cogitor IoT v1: телеметрия (10 с), атрибуты, NTP, логи, RPC (`reboot`, `led`, `app`, `rpc-list`) |

### Маршруты HTTP

| Запрос | Апплет | Назначение |
| --- | --- | --- |
| `GET /`, `/cat.jpg`, `/cat-broken.jpg`, `/favicon.ico` | `site` | Статика и `.gz` из `/flash/site/` |
| `GET /api/status` | `http` | JSON: `{"ssid":"…","ip":"…","uart":460800,"led":0}` |
| `GET /api/led/on`, `/off`, `/toggle` | `http` | Переключение LED D2, ответ JSON |
| `GET /led/on`, `/off`, `/toggle` | `http` | Переключение LED D2 с редиректом на `/` |
| `GET /ip` | `http` | IP станции текстом |
| `PUT /flash/<path>`, `PUT /fs/<path>` | `store` | Запись файла во флеш или microSD (требует `X-Upload-Token`) |
| `POST /flash/format?confirm=ERASE` | `store` | Форматирование тома (требует `X-Upload-Token`) |
| Любой другой путь | `http` | Встроенная страница 404 |

---

## Структура репозитория

```text
hello-stm32f4/
├── CMakeLists.txt              # сборка hello_rtos, апплетов (applets), прошивка и провизионинг
├── CMakePresets.json           # пресеты stm32-debug / stm32-release
├── ld/STM32F407VE.ld           # карта Flash / SRAM / CCMRAM
├── cmsis/                      # CMSIS Core + stm32f4xx.h
├── third_party/
│   ├── scmrtos/                # scmRTOS 5.2.0 (Cortex-M4F GCC)
│   ├── mbedtls/                # mbedTLS 3.6.8 (TLS/DTLS 1.2 PSK)
│   ├── littlefs/               # LittleFS (LFS_NO_MALLOC)
│   ├── etl/                    # Embedded Template Library (без STL)
│   └── doctest/doctest.h       # doctest для хост-тестов
├── src-applet/                 # переносимые апплеты (.app, ABI 4)
│   ├── applet.ld               # линкер-скрипт апплетов (база 0)
│   ├── runtime/                # минимальный runtime без libc
│   ├── http/                   # http.app (экспорт http.v1)
│   ├── store/                  # store.app (PUT/форматирование)
│   ├── site/                   # site.app (статика с /flash/site/)
│   ├── coap/                   # coap.app (экспорт coap.v1)
│   ├── mqtt/                   # mqtt.app (экспорт mqtt.v1)
│   └── iot/                    # iot.app (Cogitor IoT v1 поверх coap.v1 / mqtt.v1)
├── src-rtos/                   # микроядро hello_rtos
│   ├── main.cpp                # 4 процесса, метрики RAM/CPU, запуск EventLoop
│   ├── kernel/                 # KernelApi (ABI 4), EventLoop, NetMux, NetIpd, ModuleLoader, UartLoader, KernelCrypto
│   ├── applet/                 # формат .app, релокация (applet_format.h)
│   ├── board/                  # startup.c, board.*, flash_config.*, device_secrets.*, retarget.c
│   ├── driver/                 # GPIO, USART, SPI, SDIO
│   ├── esp-at/                 # EspAtNetDriver, EspUart (DMA), AT-кодек
│   ├── coap/, mqtt/            # платформенно-независимые кодеки (собираются в coap.app / mqtt.app и тесты)
│   ├── tls/                    # порт mbedTLS + аппаратный RNG
│   ├── storage/                # W25Q16, microSD, LittleFS
│   └── service/                # LED и BlinkService
├── site/                       # исходники статики для /flash/site/
├── tools/                      # build_applet.py, uart_upload.py (UART + SWD), publish_apps.py,
│                               # publish_site.py, gen_web_assets.py, provision_secrets.ps1
├── tests/                      # хост-тесты (отдельный CMake-проект, doctest + CTest)
└── docs/                       # схемы подключения и скриншоты дашборда
```

---

## Сборка, прошивка и загрузка апплетов

Требуются `arm-none-eabi-gcc`/`g++`, `cmake`, `ninja`, Python 3 и OpenOCD.

### 1. Сборка микроядра и всех апплетов

```bash
cmake --preset stm32-debug
cmake --build --preset stm32-debug --target hello_rtos applets
```

### 2. Секреты (Wi-Fi, IoT, `UPLOAD_TOKEN`)

Креды хранятся отдельно в секторе 7 Flash (`0x08060000`, `DeviceSecrets` + `FlashConfig` с CRC-32):

```bash
cmake --build --preset stm32-debug --target provision_secrets
```

### 3. Прошивка микроядра и заливка апплетов

```bash
# Прошивка микроядра STM32 через OpenOCD
cmake --build --preset stm32-debug --target flash_hello_rtos

# Заливка или горячее обновление .app по SWD (работает без провода PA3 RX) или UART (COM3):
python tools/uart_upload.py swd put-apps build/debug/apps
python tools/uart_upload.py swd start iot
python tools/uart_upload.py swd apps

# Загрузка по сети через store.app (требует UPLOAD_TOKEN):
python tools/publish_apps.py <device-ip>
python tools/publish_site.py <device-ip>
```

## Хост-тесты

Все модули ядра (`EventLoop`, `NetMux`, `NetIpd`, `ModuleLoader`, `UartLoader`), кодеки (`EspAt`, `CoapCodec`, `MqttCodec`) и все 6 апплетов (`http`, `site`, `store`, `coap`, `mqtt`, `iot`) тестируются на хосте через doctest и CTest:

```bash
cmake -S tests -B build/host-tests
cmake --build build/host-tests
ctest --test-dir build/host-tests --output-on-failure
```
