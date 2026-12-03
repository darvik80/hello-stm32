# hello_rtos — IoT-шлюз на STM32F407VET6 под scmRTOS

Прошивка `hello_rtos` работает на STM32F407VET6 (Cortex-M4F, 168 МГц) под
**scmRTOS v5.2.0**. Связь с сетью обеспечивает ESP32-C3 с прошивкой **ESP-AT**,
подключённый по USART3. Через этот канал одновременно работают:

* **HTTP-сервер** на порту 80 (соединения 0..3): статус-страница, JSON API и
  управление светодиодом D2;
* **IoT-клиент** к платформе Cogitor IoT (протокол v1, соединение 4):
  телеметрия, атрибуты, RPC, NTP, логи. На этапе сборки выбирается транспорт:
  **MQTT 5.0** или **CoAP** (plain UDP или **DTLS 1.2 PSK**).

Прошивка не использует динамическую память, исключения и RTTI. Все буферы
статические; для контейнеров и строк используется ETL (header-only, `third_party/etl`).

Консоль: USART2 (PA2/PA3), 115200 8N1. Отладка: ST-Link по SWD.

## Аппаратная часть

### Выводы

| Линия | Пин STM32 | Режим | Назначение |
| --- | --- | --- | --- |
| `USART3_TX` | PB10 | AF7, VeryHigh | команды и данные к ESP32-C3 |
| `USART3_RX` | PB11 | AF7, VeryHigh, pull-up | ответы, `+IPD`, `CONNECT` |
| `USART2_TX` | PA2 | AF7 | консоль, 115200 8N1 |
| `USART2_RX` | PA3 | AF7, pull-up | консоль (вход) |
| D2 (web) | PA1 | выход, sink | светодиод веб-сервера, активный низкий |
| PD12 | PD12 | выход | heartbeat (мигает раз в 500 мс) |
| W25Q16 CS | PA15 | выход | выбор кристалла внешней флеш-памяти 2 МБ (U3); на плате подтверждено измерением (JEDEC EF 40 15), на схеме в PDF указан PB0 |
| W25Q16 SCK / MISO / MOSI | PB3 / PB4 / PB5 | AF5 (SPI1), MISO pull-up | SPI1 с ремапом, см. `src-rtos/storage/w25q16.*` |

Плата — DevEBox STM32F4XX M (STM32F407VET6). Пользовательский светодиод один —
D2 на PA1.

### STM32 ↔ ESP32-C3

![STM32F4 → ESP32-C3: интернет-шлюз по UART (ESP-AT)](docs/esp32c3-stm32f4-uart.svg)

* Перекрёстное подключение: PB10 (TX) → GPIO20 (RX модуля), PB11 (RX) ← GPIO21 (TX модуля).
  На плате эти линии выведены на разъём J2 (контакты 44 и 45 по схеме; проверяйте по маркировке).
  PC10/PC11 не используются: на них висит microSD (SDIO D2/D3).
* Общий GND обязателен. Питание модуля должно выдерживать всплески WiFi до ~500 мА.
* Прошивка не управляет линиями RST и BOOT модуля: связь только по UART.
* Поддерживается только WiFi 2.4 ГГц.

### ST-Link ↔ STM32: SWD

![ST-Link → STM32F4: подключение по SWD](docs/stlink-stm32f4-swd.svg)

Минимум — GND, SWDIO (PA13), SWCLK (PA14). NRST нужен для «connect under reset».
SWO (PB3) не используется: линия занята SPI1 для W25Q16.

## Программная архитектура

### Слои

Каждый слой знает только нижележащий. Приложение работает с абстракциями
(`WebTransport`, `ByteStream`), адаптеры — с ESP-AT, и только драйвер UART
трогает регистры USART3.

| Слой | Ключевые файлы | Отвечает за |
| --- | --- | --- |
| Процессы | `src-rtos/main.cpp` | пять процессов scmRTOS, объекты синхронизации, подключение модулей, метрики CPU и RAM |
| Апплеты | `src-rtos/applet/`, `src-applet/` | загрузчик переносимых `.app` (ABI 3), релокация, экспорт/импорт, встроенные `http` и `store`, `site` |
| HTTP | `src-applet/http/`, `src-rtos/web/web_router.*`, `web/assets/` | цикл «принять → маршрут/апплеты → ответ» в апплете `http`, маршруты API/LED/IP, страница 404 |
| Шов транспорта | `src-rtos/web_transport.h`, `src-rtos/byte_stream.h` | интерфейсы `WebTransport` (HTTP) и `ByteStream` (MQTT / CoAP / DTLS) |
| Адаптеры ESP-AT | `src-rtos/esp-at/esp_at_stream.*` | `EspAtHttpTransport` (HTTP), `EspAtMqttStream` (TCP/TLS) и `EspAtUdpStream` (UDP-датаграммы) |
| Драйвер ESP-AT | `src-rtos/esp-at/esp_at_driver.*` | единственный владелец USART3: разбор потока, последовательность AT, очереди запросов |
| Кодек AT | `src-rtos/esp-at/esp_at.*`, `esp_at_ipd.*` | сборка строк, классификация ответов, разбор `+IPD` (потоковый и датаграммный режимы) |
| UART | `src-rtos/esp-at/esp_uart.*`, `src-rtos/utils/` | USART3, стратегия приёма (прерывание на байт или DMA), кольца 1 КБ и 2 КБ |
| MQTT 5.0 | `src-rtos/mqtt/` | кодек пакетов, фрейм-ридер, клиент (`MqttClient`) поверх `ByteStream` |
| CoAP | `src-rtos/coap/` | кодек RFC 7252, клиент (`CoapClient`) с Observe RFC 7641 поверх `ByteStream` |
| DTLS 1.2 PSK | `src-rtos/tls/` | `DtlsPskStream` (mbedTLS 3.6.8, `TLS_PSK_WITH_AES_128_CCM_8`), аппаратный RNG и статический пул 20 КБ |
| IoT Cogitor | `src-rtos/iot/` | протокол v1 (`IotMqttClient`, `IotCoapClient`): топики/ресурсы, JSON, RPC, NTP, метрики, логи |
| Логи | `src-rtos/log.*`, `src-rtos/iot/iot_log_sink.*` | уровни, модули, цвет, отправка в IoT |
| Сервисы | `src-rtos/service/` | `LedService` (PD12, PA1), `BlinkService` |
| Драйверы | `src-rtos/driver/` (`pin.h`, `uart.*`) | GPIO-линии и регистры USART |
| BSP | `src-rtos/board/` | векторы, `Reset_Handler`, PLL 8 → 168 МГц, консоль USART2, `printf` → `_write` |
| CMSIS | `cmsis/` | регистры, NVIC, `__WFI`, типы Cortex-M4F |

Апплеты (`http`, `site`, `store`), `WebRouter`, `EspAt` (кодек), `MqttCodec`, `MqttClient`,
`CoapCodec`, `CoapClient`, `IotClient`, кольца и JSON не зависят от ОС и регистров. Поэтому
они собираются и тестируются на хосте.

### Процессы

| Процесс | Приоритет | Стек | Что делает |
| --- | --- | --- | --- |
| `TProcTick` `tick-500ms` | pr0 (высший) | 256 Б | `sleep(500)`, затем `tick_event.signal()` |
| `TProcBlink` `heartbeat` | pr1 | 384 Б | ждёт `tick_event`, переключает PD12 |
| `TProcEsp` `esp-driver` | pr2 | 2048 Б | `EspAtDriver::run()`: единственный владелец USART3 |
| `TProcHttp` `http` | pr3 | 3072 Б | `WebServer::run()`: bring-up HTTP и цикл запросов, соединения 0..3 |
| `TProcIot` `iot` | pr4 | 4096 Б | ожидание линка, IoT-подключение (MQTT или CoAP/DTLS), `poll()`, метрики, логи |

Все процессы событийные: ни один не ждёт занятым циклом. Ожидания делаются через
`OS::sleep()`, `OS::TEventFlag::wait(timeout)` и `TMutex`.

Объекты синхронизации:

* `tick_event` — процесс `tick-500ms` → `heartbeat`;
* `esp_rx_event` — ISR USART3 (`signal_isr()`) и клиенты драйвера → драйвер;
* драйвер сигнализирует HTTP и MQTT через собственные event flags
  (`http_ev_`, `mqtt_ev_`) и флаги готовности запросов;
* `g_log_sink_mutex` — защищает ring-буфер отправки логов в IoT;
* `Log` использует собственный `TMutex`, поэтому строки логов из разных процессов не смешиваются.

Idle-процесс переводит ядро в `__WFI()` через `OS::idle_process_user_hook()`.
Прерывание USART3 настроено с приоритетом NVIC 14. SysTick принадлежит ОС; в проекте
нет `delay_ms()`, все паузы идут через `OS::sleep()`.

### Драйвер ESP-AT

`EspAtDriver` выполняет всю работу с USART3 в процессе `esp-driver`:

* **Запросы.** Клиенты (HTTP, MQTT, IoT) создают `Request` (`Bringup`, `MqttOpen`,
  `Command`, `Send`) и ставят его в очередь (4 слота). Клиент ждёт на собственном
  event flag и опрашивает `finished` с шагом 20 мс.
* **Разбор потока.** Драйвер читает байты из `EspUart`, отдаёт их парсеру
  `EspAtIpdParser` и выделяет строки, приглашение `>`, `CLOSED` и `+IPD`.
  Входящие HTTP-запросы кладутся в очередь на 4 слота (`conn_id` и путь `GET`).
  Данные MQTT буферизуются для процесса `iot`.
* **Bring-up.** Шаги: `AT` (до 5 попыток) → `ATE0` → `AT+CWMODE` → `AT+CWJAP` →
  `AT+CIFSR` (до 10 попыток, повтор раз в 1 с) → смена скорости → `AT+CIPMUX=1` →
  `AT+CIPSERVER` на порту 80.
* **Скорость линии.** Стартует на 115200. После WiFi драйвер переключает
  скорость через `AT+UART_CUR` на 460800, затем на 921600, проверяя `AT` на каждом
  шаге; при неудаче возвращает предыдущую скорость. `AT+UART_CUR` не сохраняется
  в модуле, сброс питания возвращает 115200. Текущая скорость — `EspUart::baud()`.
* **Передача данных.** `AT+CIPSEND=<id>,<len>` → приглашение `>` (таймаут 2 с) →
  данные → `SEND OK` (таймаут 5 с). HTTP-ответ отправляется кусками по 1024 Б,
  после него `AT+CIPCLOSE`.
* **Соединения.** `0..3` — HTTP; `4` (`kMqttConnId`) — MQTT. Открытие MQTT:
  `AT+CIPSTART` (с `AT+CIPSSLCCONF` и `AT+CIPSSLCSNI` при TLS). Ответ `ALREADY CONNECTED`
  считается успешным.
* **Ошибки.** Неуспешные команды логируются модулем `esp`. `CIPCLOSE` на уже
  закрытом соединении — уровень DEBUG.

Стратегия приёма выбирается константой `kEspRxStrategy` в `main.cpp` (сейчас `Dma`).
В режиме DMA поток DMA1 Stream1 / Channel 4 пишет в `DmaRxRing` (2 КБ), а прерывание
IDLE отмечает конец пачки. В режиме `Interrupt` каждый байт попадает в `RxRing` (1 КБ).
Передача по USART3 опрашиваемая (polled), TX DMA не используется.

### Веб-страницы

HTML-страницы (`/` и 404) хранятся исходниками в `src-rtos/web/assets/html/*.html`.
Файлы `src-rtos/web/assets/*_page.cpp` генерирует `tools/gen_web_assets.py`: это
gzip-массив байтов, который отдаётся с `Content-Encoding: gzip`, поэтому на
устройстве ничего не распаковывается. После правки HTML запустите
`python tools/gen_web_assets.py` и закоммитьте оба файла.

### Путь HTTP-запроса

```mermaid
sequenceDiagram
    autonumber
    participant B as Браузер
    participant E as ESP32-C3 · ESP-AT
    participant D as EspAtDriver (pr2)
    participant S as WebServer (pr3)
    participant R as WebRouter
    participant L as LedService (PA1)

    B->>E: GET /api/led/toggle HTTP/1.1
    E-->>D: +IPD,id,len: GET /api/led/toggle HTTP/1.1
    D-->>S: http_pop() → conn_id, path, X-Forwarded-Host / X-Real-IP
    S->>R: dispatch(path, led, ssid, ip, link_speed())
    R-->>S: Response{200 OK, JSON}
    S->>L: set(apply(action))
    S->>D: respond(conn_id, ...)
    D->>E: AT+CIPSEND=id,len + данные (куски ≤ 1024 Б)
    E-->>B: HTTP/1.1 200 OK + JSON
```

Браузер открывает несколько соединений одновременно. Если `+IPD` приходит во
время `AT+CIPSEND`, он не теряется: драйвер ставит его в очередь и выдаёт сервером
после текущего ответа.

Маршруты HTTP:

| Путь | Ответ |
| --- | --- |
| `GET /` | статус-страница (HTML во FLASH в gzip, данные подтягивает JS) |
| `GET /api/status` | JSON: `{"ssid":"…","ip":"…","uart":921600,"led":0}` |
| `GET /api/led/on`, `/off`, `/toggle` | меняет D2 и возвращает новое состояние |
| `GET /led/on`, `/off`, `/toggle` | то же, но отдаёт страницу |
| `GET /ip` | IP станции текстом |
| `GET /cat.jpg`, `/cat-broken.jpg`, `/favicon.ico` | статика с флеша `/flash/site/` (апплет `site`) |
| любой другой путь | HTML-страница 404 |

### Путь IoT (MQTT / CoAP)

Процесс `iot` ждёт, пока драйвер сообщит о готовности WiFi (`ready()`), затем:

1. регистрирует RPC-методы, атрибуты и обработчики;
2. подключается к брокеру (таймаут 15 с, повтор каждые 5 с при ошибке);
3. публикует атрибуты устройства и запрашивает desired-атрибуты;
4. в цикле вызывает `poll(200)`, отправляет накопленные логи и, раз в 10 с,
   телеметрию.

Параметры подключения (протокол v1):

* `client_id` и логин — `{product_id}.{device_id}`, пароль — access token;
* LWT: retained QoS 1 статус `v1/me/s` (offline);
* подписка на `v1/me/#` (QoS 1) при `IOT_TOPIC_SHORT=1`; при `0` используется полный стиль
  `iot/v1/{product}/{device}/up|down/...`;
* keep-alive 60 с; TLS выключен по умолчанию (`IOT_TLS=0`).

Клиент `MqttClient` работает с QoS 0 и QoS 1. QoS 2 закрывает соединение.
Допускается одна неподтверждённая PUBLISH QoS 1 одновременно. Поддерживаются
topic alias, keep-alive и повторная отправка PUBLISH с DUP. Драйвер MQTT не
создаёт фоновых потоков: `poll()` вызывается из процесса `iot`.

Что публикуется и принимается:

| Направление | Топик (короткий стиль) | Содержимое |
| --- | --- | --- |
| uplink | `v1/me/a` | атрибуты устройства: version, model, app_name, vendor, protocol, chip |
| uplink | `v1/me/a/req` | запрос reported/desired атрибутов при подключении |
| uplink | `v1/me/t` | телеметрия метрик (см. таблицу ниже), раз в 10 с |
| uplink | `v1/me/l` | пакет логов (JSON-массив), только при `IOT_LOG_UPLOAD=1` |
| uplink | `v1/me/r/res` | ответ на RPC |
| downlink | `v1/me/r/req` | RPC-запрос |
| downlink | `v1/me/a/upd` | изменение desired-атрибутов (сейчас только логируется) |
| downlink | `v1/me/a/res` | ответ на запрос атрибутов (сейчас только логируется) |

#### CoAP (RFC 7252 + Observe RFC 7641)

Выбирается на этапе сборки через `IOT_TRANSPORT=COAP` (или `#define IOT_TRANSPORT IOT_TRANSPORT_COAP`).
Поверх `EspAtUdpStream` работает `CoapClient` и адаптер `IotCoapClient` (тот же интерфейс `IotClient`,
что у `IotMqttClient`):

* **Plain UDP (`IOT_COAP_DTLS=0`, порт `5683`)** — открытый UDP-канал, авторизация через query `?token=<access_token>`.
* **DTLS 1.2 PSK (`IOT_COAP_DTLS=1`, порт `5684`, по умолчанию)** — шифрование на стороне STM32 через
  `DtlsPskStream` (mbedTLS 3.6.8, шифронабор `TLS_PSK_WITH_AES_128_CCM_8`, аппаратный RNG STM32F407,
  статический пул 20 КБ без кучи). `identity = <product_id>.<device_id>`, `PSK = hex(SHA-256(access_token))`
  (вычисляется в прошивке из токена).
* **Ресурсы** (JSON, `Content-Format: 50`): `/v1/s` (online/offline), `/v1/t` (телеметрия), `/v1/a` (атрибуты),
  `/v1/e` (события), `/v1/l` (логи), `/v1/ntp` (синхронизация времени), `/v1/r/res` (ответ на RPC).
* **Downlink**: подписки Observe (RFC 7641) на `/v1/a/upd` (desired-атрибуты) и `/v1/r/cmd` (RPC-команды).

#### RPC

Методы, которые отдаёт прошивка (`rpc-list` возвращает их описания):

| Метод | Параметры | Действие |
| --- | --- | --- |
| `rpc-list` | — | список методов с параметрами (встроенный) |
| `reboot` | `delayMs` | перезапуск через `NVIC_SystemReset()` после задержки |
| `led` | `action`: `on` \| `off` \| `toggle` \| `status` | управляет тем же светодиодом D2, что и веб-сервер; ответ `{"led":true|false}` |

Неизвестный `action` возвращает код 400. Неизвестный метод — код 404.

Продукт `Main` в платформе содержит метод `reboot` и метрики из таблицы ниже.
Метод `led` существует только в прошивке устройства; в схеме продукта `Main` его нет.

#### Телеметрия

Публикуется раз в 10 с, когда IoT-клиент подключён.

| Ключ | Значение |
| --- | --- |
| `uptimeSeconds` | время с момента старта, с |
| `cpuUsagePercent` | загрузка CPU за последнюю секунду, с разрешением 0.1 % (например, `33.2`) |
| `freeHeap` | неиспользованная SRAM сейчас: область между статическими данными и стеком ISR (MSP) плюс неиспользованные слова стеков процессов (high-water), байт |
| `minFreeHeap` | минимум неиспользованной SRAM с момента старта: глубина стека ISR, реально достигнутая с момента старта, плюс high-water стеков процессов, байт |
| `totalDram` | общий объём SRAM (128 КБ), байт |
| `storageTotalBytes` | объём флеша: 512 КиБ, константа по `ld/STM32F407VE.ld` |
| `storageUsedBytes` | размер образа прошивки (`.text` + `.data`), байт |
| `wifiConnected` | всегда `true`: телеметрия уходит только при подключённом MQTT |
| `wifiIp` | IP станции |

Загрузка CPU считается по busy-времени процессов: тик SysTick (1 мс) относится к
busy, если текущий процесс не `prIDLE`. Время обработчиков прерываний в этом
расчёте не учитывается.

Память. Процессы работают на PSP внутри собственных стеков, которые лежат в `.bss`.
Стек ISR (MSP) растёт вниз от `_estack`. Перед стартом планировщика свободная
область ниже кадра `main()` заполняется узором стека scmRTOS (`0xABBA`) с
запрещёнными прерываниями. Самое низкое слово, которое уже не содержит узор, даёт
глубину ISR с момента старта. Стеки процессов учитываются по high-water (`stack_slack()`),
который требует `scmRTOS_DEBUG_ENABLE = 1` (сборка Debug).

![Дашборд мониторинга STM32F407 · CPU & Memory](docs/iot-monitoring-dashboard.png)

#### Логи

Логи уходят в IoT только когда `IOT_LOG_UPLOAD=1` и уровень не ниже `Info`.
`IotLogSink` хранит до 8 записей и формирует пакет до 440 Б: JSON-массив
`{"ts","level","module","message"}`, отправляется QoS 0 на `v1/me/l`.
Сообщения обрезаются до 96 символов, имя модуля — до 12.
Пакет отправляется в каждой итерации цикла `iot` после успешного `poll()`.

![События и логи устройства в платформе Cogitor IoT](docs/iot-events-logs.png)

### Логирование

Уровни: `Trace`, `Debug`, `Info`, `Warn`, `Crit`, `Off`. Макросы `LOG_TRACE`,
`LOG_DEBUG`, `LOG_INFO`, `LOG_WARN`, `LOG_CRIT` принимают модуль и printf-формат.
Минимальный уровень задаётся макросом `LOG_MIN_LEVEL` на этапе компиляции
(по умолчанию `Trace`); цвет ANSI — `LOG_USE_COLOR` (по умолчанию включён).

Формат строки:

```text
[  12.345] INFO  [iot  ] connected
```

Модули, которые используются в прошивке:

| Модуль | Источник |
| --- | --- |
| `app` | старт системы, описание процессов, режим приёма USART3 |
| `flash` | проверка JEDEC ID внешней W25Q16 на старте |
| `esp` | драйвер ESP-AT: bring-up, WiFi, скорость линии, ошибки команд |
| `http` | веб-сервер: обслуженные запросы, ошибки отправки |
| `iot` | MQTT/IoT: подключение, RPC, атрибуты, перезапуск |

Для отладки логи идут в USART2 и (при `IOT_LOG_UPLOAD=1`) в платформу.

## Структура проекта

```text
hello-stm32f4/
├── CMakeLists.txt              # цели hello_rtos и hello_stm32f4, креды, flash_*-цели
├── CMakePresets.json           # stm32-debug / stm32-release (в git)
├── CMakeUserPresets.json       # локальные пути, WiFi и IoT-креды (в .gitignore)
├── cmake/arm-none-eabi.cmake   # toolchain-файл
├── ld/STM32F407VE.ld           # 512 КБ FLASH, 128 КБ RAM, 64 КБ CCM
├── cmsis/                      # CMSIS Core + stm32f4xx.h
├── docs/                       # SVG-схемы (PNG — экспорт тех же схем)
├── third_party/
│   ├── scmrtos/                # scmRTOS 5.2.0 + порт Cortex-M4F GCC
│   ├── etl/                    # Embedded Template Library (header-only)
│   ├── cjson/                  # cJSON для разбора и сборки JSON в IoT
│   └── doctest/doctest.h       # doctest для хост-тестов
├── src-applet/                 # переносимые апплеты (.app, ABI 3): http, site, store, demolib, demouse
├── src-rtos/                   # прошивка hello_rtos
│   ├── main.cpp                # процессы, объекты синхронизации, метрики, RPC
│   ├── applet/                 # загрузчик, ABI, релокация, хост-API, встроенные http и store
│   ├── board/                  # startup.c, board.*, retarget.c
│   ├── driver/                 # pin.h, uart.* — GPIO и регистры USART
│   ├── esp-at/                 # ESP-AT: драйвер, адаптеры, кодек, UART
│   │   ├── esp_at_driver.*     # владелец USART3, очереди, последовательность AT
│   │   ├── esp_at_stream.*     # EspAtHttpTransport, EspAtMqttStream, EspAtUdpStream
│   │   ├── esp_at.*            # кодек строк AT и классификация ответов
│   │   ├── esp_at_ipd.*        # разбор +IPD
│   │   └── esp_uart.*          # USART3, стратегия приёма
│   ├── mqtt/                   # MQTT 5.0: кодек, фрейм-ридер, клиент, типы
│   ├── coap/                   # CoAP RFC 7252 + Observe RFC 7641: кодек, клиент, типы
│   ├── tls/                    # DTLS 1.2 PSK (DtlsPskStream, mbedtls_config.h, RNG/пул порт)
│   ├── iot/                    # Cogitor IoT: IotMqttClient, IotCoapClient, JSON, RPC, NTP, метрики, логи
│   ├── storage/                # w25q16.* — внешняя SPI-флеш W25Q16 (SPI1): идентификация
│   ├── service/                # LedService, BlinkService
│   ├── utils/                  # rx_ring.h, dma_rx_ring.h
│   ├── web/                    # web_router.*, static_files.h, assets/ (страница 404 в gzip)
│   ├── log.*                   # логгер с уровнями и sink
│   ├── web_transport.h, byte_stream.h, led.h, service.h   # интерфейсы слоёв
│   ├── etl_profile.h           # профиль ETL для прошивки
│   └── scmRTOS_*.h             # конфигурация ОС под проект
├── src-bare/                   # отдельный bare-metal пример hello_stm32f4
├── tools/                      # provision_secrets.ps1 (кредики), gen_web_assets.py (gzip страниц)
├── tests/                      # хост-тесты (отдельный CMake-проект)
│   └── os_shim/scmRTOS.h       # заглушка ядра для сборки на хосте
```

Правило раскладки: интерфейсные заголовки лежат в корне модуля, реализации — в
подпапках. Подключение идёт с префиксом папки, например `esp-at/esp_at_driver.h`,
`iot/iot_client.h`, `utils/rx_ring.h`.

## Конфигурация сборки

Wi-Fi и IoT-креды в образ не входят. Прошивка содержит только код и константы;
сами значения записываются в блок секретов в Flash (сектор 7, `0x08060000`,
первые 4 КБ) отдельной целью `provision_secrets`. Опубликованный `.bin` поэтому
не содержит реальных кредов.

Значения задаются через `environment` в `CMakeUserPresets.json` (файл в
`.gitignore`), через `.env` (читает CLion) или через `-D`. При конфигурации они
попадают в локальный файл `build/<каталог>/provision_secrets.env`, который
читает скрипт провизионинга. В командную строку сборки значения не попадают.

| Переменная | По умолчанию | Назначение |
| --- | --- | --- |
| `WIFI_SSID`, `WIFI_PASS` | пусто | точка доступа 2.4 ГГц; записываются в Flash через `provision_secrets` |
| `IOT_HOST` | пусто | адрес брокера; пусто — IoT-процесс не подключается (записывается в Flash) |
| `IOT_TRANSPORT` | `MQTT` | транспорт: `MQTT` (`1`) или `COAP` (`2`) |
| `IOT_PORT` | 1883 | порт MQTT |
| `IOT_COAP_DTLS` | 1 | для `COAP`: `1` — DTLS 1.2 PSK (`coaps`), `0` — plain UDP (`coap`) |
| `IOT_COAP_PORT` | 5684 / 5683 | порт CoAP (по умолчанию `5684` при DTLS, `5683` без DTLS) |
| `IOT_PRODUCT`, `IOT_DEVICE` | пусто | идентификаторы продукта и устройства (записываются в Flash) |
| `IOT_TOKEN` | пусто | access token устройства (записывается в Flash) |
| `IOT_TLS` | 0 | `1` — TLS (ключи и CA в проект не входят) |
| `IOT_TOPIC_SHORT` | 1 | `1` — короткий стиль топиков `v1/me/*`, `0` — полный |
| `IOT_LOG_UPLOAD` | 0 | `1` — отправка логов в платформу |
| `ARM_GNU_TOOLCHAIN_PATH` | — | каталог тулчейна с `bin/` |
| `OPENOCD_PATH` | — | `openocd` или каталог с `bin/`; без него `flash_*` и `provision_secrets` не создаются |

Пример `CMakeUserPresets.json`:

```json
{
  "version": 3,
  "configurePresets": [
    {
      "name": "stm32-debug local",
      "inherits": "stm32-debug",
      "environment": {
        "ARM_GNU_TOOLCHAIN_PATH": "<каталог тулчейна с bin/>",
        "OPENOCD_PATH": "<openocd.exe или его каталог>",
        "WIFI_SSID": "<ssid>",
        "WIFI_PASS": "<пароль>",
        "IOT_HOST": "<брокер>",
        "IOT_PORT": "1883",
        "IOT_TLS": "0",
        "IOT_PRODUCT": "<product_id>",
        "IOT_DEVICE": "<device_id>",
        "IOT_TOKEN": "<token>",
        "IOT_TOPIC_SHORT": "1",
        "IOT_LOG_UPLOAD": "0"
      }
    }
  ]
}
```

### Прошивка и провизионинг кредов

Порядок: сначала образ, затем креды. Значения попадают в блок при конфигурации,
поэтому после смены `WIFI_*` или `IOT_*` сначала перенастройте пресет
(`cmake --preset "stm32-debug local"`), потом запускайте провизионинг:

```
cmake --build build/debug --target flash_hello_rtos
cmake --build build/debug --target provision_secrets
```

`provision_secrets` запускает `tools/provision_secrets.ps1`: собирает блок
(402 байта, CRC-32), прошивает его через OpenOCD с проверкой и перезагружает
MCU. Скрипт не печатает значения. Сектор 7 стирается целиком, поэтому журнал
FlashConfig тоже очищается. Лимиты длин: SSID 32 байта, пароль Wi-Fi 64, хост,
product и device по 64, token 96; только печатные ASCII-символы. Если обязательное
значение пустое, Flash не трогается.

Файл `build/<каталог>/provision_secrets.env` содержит значения в открытом виде.
Удалите его после провизионинга; при следующей конфигурации он создаётся заново.
Скрипт сам удаляет промежуточный `build/<каталог>/secrets.bin` после успешной прошивки.

## Сборка

### Требования

* CLion 2024.2+ (понимает CMake Presets) или CMake ≥ 3.21;
* Arm GNU Toolchain (`arm-none-eabi-gcc`), Ninja;
* OpenOCD или STM32CubeProgrammer для прошивки;
* для хост-тестов — нативный C++17-компилятор (g++ или clang++) и Ninja.

### Пресеты

| Пресет | Каталог сборки | Конфигурация |
| --- | --- | --- |
| `stm32-debug` | `build/debug` | Debug, `-Og -g3`, `scmRTOS_DEBUG_ENABLE` |
| `stm32-release` | `build/release` | Release, `-O2 -g` |

### Команды

```bash
cmake --preset stm32-debug
cmake --build --preset stm32-debug                       # обе цели
cmake --build build/debug --target hello_rtos            # только шлюз
cmake --build build/debug --target flash_hello_rtos      # сборка и прошивка по SWD
```

Артефакты: `build/debug/hello_rtos.elf`, `.hex`, `.bin`, `.map`.

### CLion

1. *File → Open* → каталог проекта; CLion подхватит `CMakePresets.json`.
2. Выбрать пресет `stm32-debug local` (из `CMakeUserPresets.json`).
3. *Build → Build Project*.
4. Для прошивки выбрать цель `flash_hello_rtos`.

## Прошивка и отладка

Цель `flash_hello_rtos` пересобирает ELF, прошивает его через OpenOCD по SWD и
сбрасывает плату. Интерфейс и чип по умолчанию: `-f interface/stlink.cfg -f target/stm32f4x.cfg`.
Другие значения задаются через `-DOPENOCD_BOARD_ARGS=...`.

Ручная прошивка:

```bat
REM OpenOCD
openocd -f interface/stlink.cfg -f target/stm32f4x.cfg ^
        -c "program build/debug/hello_rtos.elf verify reset exit"

REM STM32CubeProgrammer CLI
STM32_Programmer_CLI -c port=SWD -w build\debug\hello_rtos.hex -v -rst
```

Отладка в CLion (F5): *Run → Edit Configurations → Embedded GDB Server*, цель
`hello_rtos` (или `build/debug/hello_rtos.elf`), GDB сервер `openocd` с теми же
аргументами интерфейса и чипа. Сборка Debug содержит `-g3` и
`scmRTOS_DEBUG_ENABLE = 1`, поэтому в отладчике доступны стеки и объекты ожидания.

### Вывод в консоли при старте

USART2, 115200 8N1. Пример (адреса и SSID — заглушки):

```text
[  0.001] INFO  [app  ] scmRTOS demo on STM32F407VET6 @ 168 MHz
[  0.001] INFO  [app  ] pr0=ticker, pr1=PD12 blink, pr2=esp-driver, pr3=http, pr4=iot
[  0.002] INFO  [app  ] USART3 rx: DMA (burst-end interrupt) (iot_log_upload=off)
[  0.410] INFO  [esp  ] AT link up (115200 baud)
[  2.913] INFO  [esp  ] WiFi joined, IP=192.168.1.42
[  3.120] INFO  [esp  ] UART switched to 460800 baud
[  3.340] INFO  [esp  ] UART switched to 921600 baud
[  3.345] INFO  [http ] HTTP server on http://192.168.1.42/ (port 80)
[  3.902] INFO  [iot  ] link ready, ip=192.168.1.42
[  3.903] INFO  [iot  ] connecting...
[  4.311] INFO  [iot  ] connected
[ 14.410] INFO  [http ] GET / -> served (fwd-host=-, real-ip=-)
```

В строке журнала HTTP-запроса указываются заголовки `X-Forwarded-Host` и `X-Real-IP`
(пустые значения выводятся как `-`). Заголовки читаются из того же `+IPD`-кадра, что и
строка запроса; значения обрезаются до 64 символов.

Если точка доступа недоступна, драйвер повторяет bring-up и пишет причину уровнем
`WARN` (`command failed` с шагом и командой). Процесс `iot` не подключается,
пока драйвер не сообщит о готовности.

## Хост-тесты (doctest + CTest)

`tests/` — отдельный CMake-проект. Он собирается нативным компилятором и ничего
не прошивает. В него входит тот же код, что и в `hello_rtos`:

* ESP-AT: `esp-at/esp_at.cpp`, `esp-at/esp_at_ipd.cpp`;
* HTTP и апплеты: `web/web_router.cpp`, `src-applet/http/http_applet.cpp`, `site`, `store`,
  `applet/applet_format.h`, `applet/applet_arena.h`, `applet/applet_link.h`, ассеты;
* MQTT и CoAP: `mqtt/`, `coap/` (включая Block-Wise RFC 7959);
* IoT: `iot/iot_json.cpp`, `iot/iot_rpc.cpp`, `iot/iot_client.cpp`,
  `iot/iot_device_info.cpp`, `iot/iot_log_sink.cpp`, `iot/iot_metrics.cpp`;
* кольца: `utils/rx_ring.h`, `utils/dma_rx_ring.h`.

Подменяются только две вещи, невозможные на хосте:

* `tests/os_shim/scmRTOS.h` — заглушка ядра (`OS::sleep()` и event flags без планировщика);
* `tests/log_stub.cpp` — `Log` запоминает последнюю строку и вызовы sink.

Транспорт и светодиод в тестах HTTP-сервера реализуются фиктивными объектами.
MQTT-клиент тестируется на сценарии обмена пакетами с подменённым `ByteStream`.

| Файл | Что проверяется |
| --- | --- |
| `tests/esp_at_test.cpp` | сборка строк AT, классификация ответов, `AT+CIPSEND`, HTTP-заголовки, разбор `GET` |
| `tests/rx_ring_test.cpp` | FIFO, ёмкость, переполнение, перенос индексов, `reset()` |
| `tests/dma_rx_ring_test.cpp` | индексы от NDTR, перенос через границу, полный круг, потери, `reset()` |
| `tests/web_router_test.cpp` | маршруты, состояние LED, скорость линии в JSON, экранирование SSID, 404 |
| `tests/applet_http_test.cpp` | апплет `http`: приём → маршруты/диспетчер → ответ, LED, лог, ошибка отправки |
| `tests/applet_site_test.cpp` | апплет `site`: отдача статики и `.gz` с флеша |
| `tests/applet_store_test.cpp` | апплет `store`: загрузка файлов (PUT), токен, форматирование |
| `tests/applet_format_test.cpp` | заголовок `.app`, CRC-32, проверка ABI |
| `tests/applet_arena_test.cpp` | размещение образов апплетов |
| `tests/applet_link_test.cpp` | релокация, таблицы экспорта/импорта |
| `tests/coap_test.cpp` | кодек CoAP, Observe, Block-Wise |
| `tests/mqtt_codec_test.cpp` | переменные целые, UTF-8, топики и фильтры, кодирование и декодирование пакетов |
| `tests/mqtt_client_test.cpp` | CONNECT/CONNACK, QoS 0 и QoS 1, PUBACK и DUP, alias, keep-alive, SUBSCRIBE, DISCONNECT |
| `tests/iot_client_test.cpp` | топики, JSON, RPC, атрибуты, `+IPD` с мультиплексированием, метрики, логи |

Запуск:

```bash
cd tests
cmake --preset host-local
cmake --build --preset host-local
ctest --preset host-local
```

Пресет `host-local` требует `tests/CMakeUserPresets.json` (в `.gitignore`) с путями
к хостовому компилятору и Ninja.

Полезные ключи doctest: `-ts=mqtt_client_publish` (набор), `-tc="*PUBACK*"` (кейс),
`-s` (показать проверки), `--list-test-cases`.

## Драйверы: `Pin` и `Uart`

Регистровые операции собраны в двух классах, чтобы прикладной код читался как
описание железа:

```cpp
constexpr Pin kPinTx{Pin::Port::B, 10};                 // USART3_TX
constexpr Pin kPinRx{Pin::Port::B, 11};                 // USART3_RX
constexpr Uart kUart{Uart::Instance::Usart3, 42'000'000u};  // APB1

kPinTx.configure_af(7, Pin::Speed::VeryHigh);
kPinRx.configure_af(7, Pin::Speed::VeryHigh, Pin::Pull::Up);
kUart.begin(115'200u, Uart::RxMode::Interrupt);
```

`Uart::begin()` сбрасывает `CR1/CR2/CR3` (8 бит, 1 стоп-бит, без flow control),
считает `BRR` из PCLK и включает `TE | RE | UE` и выбранный триггер приёма:
`RXNEIE` в режиме `Interrupt`, `IDLEIE` и `CR3.DMAR` в режиме `Dma`.
`EspUart` включает DMA1 Stream1 / Channel 4 только в DMA-режиме.

Настройки ESP-AT: `kKnownBauds = {115200, 460800, 921600}`; скорость USART3
меняется через `EspUart::set_baud()` с пересчётом `BRR` от APB1 = 42 МГц.

## Размер образа

Размеры FLASH и RAM печатает линкер при сборке (`-Wl,--print-memory-usage`).
Во время работы образ занимает `storageUsedBytes` (см. телеметрию), SRAM — 128 КБ.
При выключении неиспользуемого транспорта `--gc-sections` полностью исключает его код и буферы (включая mbedTLS и 20 КБ пул DTLS).

Сравнение сборок `hello_rtos` (Debug `-Og`, ARM GCC 15.2.1, регион FLASH 384 КБ кода / 512 КБ всего, RAM 128 КБ):

| Вариант сборки | Флаги CMake / `#define` | FLASH | % FLASH (384 КБ) | RAM (`.data` + `.bss`) | % RAM (128 КБ) |
| --- | --- | ---: | ---: | ---: | ---: |
| **CoAP plain UDP** (`:5683`) | `IOT_TRANSPORT=COAP`, `IOT_COAP_DTLS=0` | 93 572 Б | 23.8 % | 24 232 Б | 18.5 % |
| **MQTT 5.0** (`:1883`) | `IOT_TRANSPORT=MQTT` | 100 532 Б | 25.6 % | 24 488 Б | 18.7 % |
| **CoAP + DTLS 1.2 PSK** (`:5684`) | `IOT_TRANSPORT=COAP`, `IOT_COAP_DTLS=1` | 132 328 Б | 33.7 % | 46 768 Б | 35.7 % |

## Под другую плату или чип

* Скрипт линкера: `ld/STM32F407VE.ld`. Размер флеша для телеметрии задан константой
  `kFlashTotalBytes` в `src-rtos/main.cpp` и должен совпадать с `LENGTH` в скрипте.
* Тактирование, пины и консоль: `src-rtos/board/board.cpp`; частота кварца — `HSE_VALUE`
  в `CMakeLists.txt`.
* Таблица векторов: `src-rtos/board/startup.c`.
* Для другого модуля (например, 5 ГГц или другого AT-прошивки) меняется реализация
  `WebTransport` и драйвер `EspAtDriver`; `WebServer`, маршрутизация и IoT-слой от этого не меняются.

## Ограничения

* Передача по USART3 опрашиваемая: процесс драйвера занят всё время передачи, и
  эта работа попадает в метрику CPU. Тела HTTP-ответов длиной в несколько килобайт
  заметно загружают процессор.
* ESP-AT выполняет команды последовательно: одновременно идёт только один AT-запрос.
* `storageUsedBytes` показывает размер образа прошивки, а не файловой системы.
* Desired-атрибуты платформы логируются, но на устройстве не применяются.
* Загрузка CPU не учитывает время обработчиков прерываний.

## Вендоринг и лицензии

* scmRTOS 5.2.0 — MIT, `third_party/scmrtos/` (ядро и порт Cortex-M4F GCC).
* ETL — MIT, `third_party/etl/` (header-only).
* mbedTLS 3.6.8 — Apache-2.0 OR GPL-2.0-or-later, `third_party/mbedtls/` (урезанный набор под DTLS 1.2 PSK).
* doctest — MIT, `third_party/doctest/doctest.h`.
* CMSIS Core и `stm32f4xx.h` взяты из `scmrtos-sample-projects`.
