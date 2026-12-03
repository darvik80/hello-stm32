# hello_rtos — IoT-шлюз на STM32F407VET6 под scmRTOS

Прошивка `hello_rtos` для платы **DevEBox STM32F4XX M** (STM32F407VET6, Cortex-M4F, 168 МГц, 512 КБ Flash, 128 КБ SRAM) на базе **scmRTOS v5.2.0**.

* **Сеть** — ESP32-C3 с прошивкой ESP-AT по USART3 (DMA, 460800 бод).
* **Хранилище** — внешняя SPI-флеш W25Q16 (2 МБ, LittleFS, `/flash/`) и microSD (SDIO, LittleFS).
* **Апплеты (ABI 3)** — переносимые `.app`-образы с релокацией и таблицей экспорта/импорта, загружаемые в кучу по требованию. HTTP-сервер (`http`), загрузка файлов (`store`) и сайт (`site`) работают как апплеты.
* **IoT-телеметрия и управление** — [IoT Platform · Cogitor](https://cogitor.dev/iot-platform) по **CoAP + DTLS 1.2 PSK** (mbedTLS 3.6.8, порт `5684`, по умолчанию), plain CoAP (`5683`) или **MQTT 5.0** (`1883`).

## Живой мониторинг

Телеметрию, логи, события и состояние апплетов работающей платы можно посмотреть вживую на [iot.cogitor.dev](https://iot.cogitor.dev) (логин `cogitor`, пароль `demodemo`, подробнее о платформе — [IoT Platform · Cogitor](https://cogitor.dev/iot-platform)).

![Дашборд мониторинга STM32F407 · CPU & Memory](docs/iot-monitoring-dashboard.png)

## Железо и распиновка

| Периферия | Пины STM32 | Назначение |
| --- | --- | --- |
| ESP32-C3 (USART3) | PB10 (TX), PB11 (RX) | AT-команды и сетевые потоки (DMA, burst-end) |
| Консоль (USART2) | PA2 (TX), PA3 (RX) | Логи и `printf` (115200 бод, ST-Link VCP) |
| W25Q16 (SPI1) | PA15 (CS), PB3 (SCK), PB4 (MISO), PB5 (MOSI) | Внешняя флеш 2 МБ (`/flash/`) |
| microSD (SDIO) | PC8–PC12, PD2 | Карта памяти (LittleFS) |
| LED D2 | PA1 (active-low) | Индикатор, управляется по HTTP и RPC |
| LED heartbeat | PD12 | Системный пульс |
| SWD | PA13 (SWDIO), PA14 (SWCLK) | Прошивка и отладка (ST-Link) |

![STM32F4 → ESP32-C3: интернет-шлюз по UART (ESP-AT)](docs/esp32c3-stm32f4-uart.svg)

![ST-Link → STM32F4: подключение по SWD](docs/stlink-stm32f4-swd.svg)

## Архитектура

### Процессы scmRTOS

| Приоритет | Процесс | Задача |
| --- | --- | --- |
| `pr0` | `TProcTick` | Системный тикер и подсчёт загрузки CPU |
| `pr1` | `TProcBlink` | Heartbeat-светодиод PD12 |
| `pr2` | `TProcEsp` | Единственный владелец USART3: драйвер ESP-AT, разбор `+IPD`, очереди |
| `pr3` | `TProcHttp` | Автозапуск апплетов, поднятие Wi-Fi/TCP-сервера, цикл `Loader::serve()` |
| `pr4` | `TProcIot` | Подключение к Cogitor IoT, телеметрия, логи, desired-атрибуты, RPC |

### Апплеты (ABI 3)

Апплеты компилируются без libc (`-mword-relocations`, `--emit-relocs`) с базой `0` и упаковываются в `.app`: заголовок `AppletHeader` (48 Б), тело образа, таблица `R_ARM_ABS32`-релокаций и CRC-32. При запуске загрузчик (`src-rtos/applet/applet_loader.*`) выделяет память в ограниченной куче (`__heap_end`, 32 КБ), применяет релокации и связывает импорты/экспорты между апплетами.

* **`http`** — HTTP-сервер (встроен в прошивку, не останавливается). Вызывает `WebRouter` для встроенных API-маршрутов и передаёт остальные запросы активным апплетам через `host->dispatch()`.
* **`store`** — загрузка файлов по `PUT /flash/...` с проверкой `UPLOAD_TOKEN` и форматирование тома (встроен в прошивку как резервная копия).
* **`site`** — раздача статики и `.gz` из `/flash/site/` (хранится на флеше `/flash/apps/site.app`).
* **`demolib` / `demouse`** — минимальный пример экспорта и импорта функций между двумя апплетами.

### Маршруты HTTP

| Запрос | Кто отвечает | Назначение |
| --- | --- | --- |
| `GET /` | `site` | Главная страница (`/flash/site/index.html.gz`) |
| `GET /cat.jpg`, `/cat-broken.jpg`, `/favicon.ico` | `site` | Статика из `/flash/site/` |
| `GET /api/status` | `http` (`WebRouter`) | JSON: `{"ssid":"…","ip":"…","uart":460800,"led":0}` |
| `GET /api/led/on`, `/off`, `/toggle` | `http` (`WebRouter`) | Переключение LED D2, ответ JSON |
| `GET /led/on`, `/off`, `/toggle` | `http` (`WebRouter`) | Переключение LED D2 с редиректом на `/` |
| `GET /ip` | `http` (`WebRouter`) | IP станции текстом |
| `PUT /flash/<path>` | `store` | Запись файла во флеш (требует `X-Upload-Token`) |
| Любой другой путь | `http` (`WebRouter`) | Вшитая страница 404 (gzip) |

### IoT (Cogitor IoT v1)

* **Транспорты:** `IOT_TRANSPORT=COAP` с `IOT_COAP_DTLS=1` (DTLS 1.2 PSK, `TLS_PSK_WITH_AES_128_CCM_8`, аппаратный RNG STM32F407, по умолчанию), `IOT_COAP_DTLS=0` (plain UDP) или `IOT_TRANSPORT=MQTT` (MQTT 5.0).
* **JSON:** [cJSON](third_party/cjson/) (`src-rtos/iot/iot_json.*`).
* **CoAP:** RFC 7252, Observe (RFC 7641), Block-Wise Transfer (RFC 7959).
* **Телеметрия (раз в 10 с):** `cpuUsagePercent`, `uptimeSeconds`, `wifiConnected`, `wifiIp`, `freeHeap`, `minFreeHeap`, `totalDram`, `storageTotalBytes`, `storageUsedBytes`.
* **RPC и desired-атрибуты:** `reboot`, `rpc-list`, управление апплетами (`desired.apps`), уровень и пересылка логов (`logLevel`, `logsEnabled`).

## Структура репозитория

```text
hello-stm32f4/
├── CMakeLists.txt              # сборка hello_rtos, апплетов, прошивка и провизионинг
├── CMakePresets.json           # пресеты stm32-debug / stm32-release
├── ld/STM32F407VE.ld           # 512 КБ Flash (384 КБ код + сектор секретов), 128 КБ SRAM (32 КБ куча)
├── cmsis/                      # CMSIS Core + stm32f4xx.h
├── third_party/
│   ├── scmrtos/                # scmRTOS 5.2.0 (Cortex-M4F GCC)
│   ├── mbedtls/                # mbedTLS 3.6.8 (DTLS 1.2 PSK)
│   ├── littlefs/               # LittleFS (LFS_NO_MALLOC)
│   ├── cjson/                  # cJSON
│   ├── etl/                    # Embedded Template Library
│   └── doctest/doctest.h       # doctest для хост-тестов
├── src-applet/                 # переносимые апплеты (.app, ABI 3)
│   ├── applet.ld               # линкер-скрипт апплетов (база 0)
│   ├── runtime/                # минимальный runtime без libc
│   ├── http/                   # апплет http (сервер)
│   ├── store/                  # апплет store (PUT/форматирование)
│   ├── site/                   # апплет site (статика с /flash/site/)
│   ├── demolib/, demouse/      # пример экспорта/импорта
├── src-rtos/                   # прошивка hello_rtos
│   ├── main.cpp                # процессы, метрики RAM/CPU, запуск http и iot
│   ├── applet/                 # ABI, загрузчик, релокация, хост-API, builtin_apps.S
│   ├── board/                  # startup.c, board.*, retarget.c (ограниченный _sbrk)
│   ├── driver/                 # GPIO, USART, SPI, SDIO
│   ├── esp-at/                 # драйвер ESP-AT, адаптеры потоков, кодек, DMA UART
│   ├── coap/                   # CoAP + Observe + Block-Wise
│   ├── mqtt/                   # MQTT 5.0
│   ├── tls/                    # DtlsPskStream + порт mbedTLS
│   ├── iot/                    # клиент Cogitor IoT, JSON, RPC, метрики, логи
│   ├── storage/                # W25Q16, microSD, LittleFS, сектор секретов
│   ├── web/                    # WebRouter, static_files.h, вшитая страница 404
│   └── utils/                  # кольцевые буферы
├── site/                       # исходники статики для /flash/site/
├── tools/                      # build_applet.py, publish_apps.py, publish_site.py,
│                               # upload.py, gen_web_assets.py, provision_secrets.ps1
├── tests/                      # хост-тесты (отдельный CMake-проект, doctest + CTest)
└── docs/                       # схемы подключения и скриншоты дашборда
```

## Сборка и прошивка

Требуются `arm-none-eabi-gcc`/`g++`, `cmake`, `ninja`, Python 3 и OpenOCD (или STM32CubeProgrammer).

### 1. Сборка прошивки и апплетов

```bash
cmake --preset stm32-debug
cmake --build --preset stm32-debug --target hello_rtos
```

Цель `hello_rtos` автоматически собирает апплеты (`tools/build_applet.py` → `build/debug/apps/*.app`) и встраивает `http.app` и `store.app` в образ прошивки.

### 2. Секреты (Wi-Fi, IoT, `UPLOAD_TOKEN`)

Креды в бинарник прошивки не попадают — они хранятся отдельно в секторе 7 Flash (`0x08060000`, 4 КБ, структура `FlashConfig` с CRC-32). Задайте переменные в `CMakeUserPresets.json` (в `.gitignore`) или через `-D` и прошейте сектор:

```bash
cmake --build --preset stm32-debug --target provision_secrets
```

### 3. Прошивка и публикация на плату

```bash
# Прошивка STM32 через OpenOCD
cmake --build --preset stm32-debug --target flash_hello_rtos

# Загрузка .app-образов в /flash/apps/ (требует UPLOAD_TOKEN)
python tools/publish_apps.py <device-ip>

# Загрузка статики сайта в /flash/site/
python tools/publish_site.py <device-ip>
```

## Хост-тесты

Платформенно-независимые модули (апплеты `http`/`site`/`store`, формат и релокация `.app`, `WebRouter`, `EspAt`, `CoapCodec`/`CoapClient`, `MqttCodec`/`MqttClient`, `IotClient`, cJSON, кольца) тестируются на хосте через doctest и CTest:

```bash
cmake -S tests -B build/host-tests
cmake --build build/host-tests
ctest --test-dir build/host-tests --output-on-failure
```
