# hello_rtos — WiFi-шлюз на STM32F407VET6 под scmRTOS

Прошивка `hello_rtos`: STM32F407VET6 (Cortex-M4F, 168 МГц) работает под
**scmRTOS v5.2.0**, держит три процесса и превращает ESP32-C3 (прошивка
**ESP-AT**) в WiFi-шлюз. На плате поднимается мини-HTTP-сервер на порту 80:
веб-страница показывает SSID, IP и **текущую скорость линии STM32 ↔ ESP32-C3**,
а кнопки на ней зажигают и гасят светодиод **D2** (PA1). Тот же процесс
обслуживает JSON API, статику (картинки, favicon) и HTML-страницу 404.

Всё в прошивке статическое: без `new`/`delete`, без контейнеров, без RTTI и
исключений. Консоль — USART2 (PA2/PA3, 115200 8N1), отладка — ST-Link по SWD.

## Что делает прошивка

* **pr0 `tick-500ms`** — раз в 500 мс будит процесс heartbeat через event flag.
* **pr1 `heartbeat`** — по этому событию переключает PD12.
* **pr2 `esp-at`** — поднимает AT-линию с ESP32-C3, входит в WiFi, открывает
  TCP-сервер (`AT+CIPSERVER`) и обслуживает HTTP-запросы, управляя **D2** (PA1).

Плата — DevEBox STM32F4XX M (STM32F407VET6): пользовательский светодиод на ней
один, **D2 на PA1**. PD12 (heartbeat) и PD15 (состояние AT-линии) — обычные
контакты гребёнок, их мигания видны внешним светодиодом или логическим
анализатором.

Подключение модуля и отладчика показано ниже, дальше — слои ПО, сборка,
прошивка и тесты.

## Архитектура подключений

### STM32 ↔ ESP32-C3: USART3, четыре провода

![STM32F4 → ESP32-C3: интернет-шлюз по UART (ESP-AT)](docs/esp32c3-stm32f4-uart.svg)

* Сигналы перекрёстные: PC10 (TX контроллера) → GPIO20 (RX модуля),
  PC11 (RX контроллера) ← GPIO21 (TX модуля). AF7, без flow control.
* Общий GND обязателен; питание модуля — с запасом (всплески WiFi до ~500 мА).
* STM32 не управляет RST/BOOT модуля: связь только по UART, прошивка модуля —
  заводская ESP-AT.

| Линия | Пин STM32 | Режим | Назначение |
| --- | --- | --- | --- |
| `USART3_TX` | PC10 | AF7, VeryHigh | команды и данные к ESP32-C3 |
| `USART3_RX` | PC11 | AF7, VeryHigh, pull-up | ответы, `+IPD`, `CONNECT` |
| `USART2_TX` | PA2 | AF7 | консоль, 115200 8N1 |
| `USART2_RX` | PA3 | AF7, pull-up | консоль (вход) |
| D2 (web) | PA1 | выход, **sink** | управляется со страницы, активный низкий |

**Скорость линии.** Стартует на **115200**, после входа в WiFi поднимается
через `AT+UART_CUR` до **460800**, затем до **921600** — с проверкой `AT` на
каждом шаге. `AT+UART_CUR` не сохраняется в модуле: сброс питания возвращает
115200, поэтому «застрять» на несовместимой скорости нельзя. На 921600 при
APB1 = 42 МГц `BRR = 46` (погрешность ≈ −0.9 %, в пределах допуска USART).
Текущее значение доступно как `EspUart::baud()` и уходит на страницу.

### ST-Link ↔ STM32: SWD

![ST-Link → STM32F4: подключение по SWD](docs/stlink-stm32f4-swd.svg)

Минимум — GND, SWDIO (PA13), SWCLK (PA14); NRST помогает при «connect under
reset», SWO (PB3) нужен только для trace. Прошивка и отладка работают без
дополнительного питания от ST-Link, если плата уже запитана.

## Архитектура ПО

Каждый слой знает только нижележащий. Приложение работает с `WebTransport`,
адаптер ESP-AT — с `EspUart`, транспорт — с фасадом `Uart`, и только фасад
трогает регистры.

![hello_rtos: слоистая архитектура](docs/rtos-layers.svg)

| Слой | Ключевые файлы | Отвечает за |
| --- | --- | --- |
| Приложение | `src-rtos/web/web_server.*` | bring-up и цикл «принять → ответить», единственный эффект — `Led` |
| Маршрутизация | `src-rtos/web/web_router.*`, `web/assets/` | путь + состояние LED → HTML, JSON, `/ip`, картинки, 404 |
| Шов транспорта | `src-rtos/web_transport.h` | `open()` / `receive()` / `respond()` / `link_speed()` |
| Адаптер ESP-AT | `src-rtos/esp-at/esp_at_bridge.*` | `AT+CWJAP`, `+IPD`, `AT+CIPSEND`, `AT+UART_CUR`, очередь запросов, индикатор линии |
| Кодек AT | `src-rtos/esp-at/esp_at.*` | сборка строк AT, классификация ответов, HTTP-заголовки, GET-путь |
| ByteStream поверх ESP-AT | `src-rtos/esp-at/esp_at_stream.*`, `esp_at_ipd.*` | бинарно-безопасный `+IPD`, `CIPSTART` TCP/SSL, `CIPSEND` с gather-записью для MQTT |
| Транспорт | `src-rtos/esp-at/esp_uart.*`, `src-rtos/utils/` (`rx_ring.h`, `dma_rx_ring.h`) | USART3; на выбор прерывание на байт или DMA на пачку, SPSC-кольца 1024 / 2048 Б |
| Драйверы | `src-rtos/driver/` (`uart.*`, `pin.h`) | фасад регистров USART, типизированные GPIO-линии |
| BSP | `src-rtos/board/` (`startup.c`, `board.*`, `retarget.c`) | векторы и `Reset_Handler`, PLL 8 → 168 МГц, консоль USART2, `printf` → `_write` |
| CMSIS | `cmsis/` | регистры, NVIC, `__WFI`, базовые типы Cortex-M4F |

`WebServer`, `WebRouter`, `EspAt`, `RxRing` и `DmaRxRing` не знают ни ОС, ни
регистров — поэтому тот же код собирается и тестируется на хосте. `EspAtBridge`,
`EspUart`, `Uart` и `Pin` работают с USART3, NVIC, DMA и BSRR и проверяются
на плате.

### Процессы и синхронизация

![Процессы, прерывания и синхронизация](docs/rtos-processes.svg)

| Процесс | Приоритет | Стек | Что делает |
| --- | --- | --- | --- |
| `TProcTick` (`pr0`) | высший | 256 Б | `OS::sleep(500)`, затем `tick_event.signal()` |
| `TProcBlink` (`pr1`) | | 1024 Б | ждёт `tick_event`, `BlinkService` на PD12 |
| `TProcEsp` (`pr2`) | низший | 4096 Б | `WebServer::run()`: ESP-AT, WiFi, HTTP на :80, LED D2 |

Механизмы ОС, которые задействованы:

* **приоритеты и вытеснение** — три процесса, idle-процесс последний;
* **`OS::sleep()`** — вместо busy-wait: паузы и таймауты AT;
* **event flags** — `tick_event` (процесс → процесс, `signal()`),
  `esp_rx_event` (ISR → процесс, `signal_isr()`);
* **idle hook** — `OS::idle_process_user_hook()` уводит ядро в `__WFI()`;
* **mutex** — `Log::printf()` сериализует консольный вывод между процессами.

SysTick принадлежит ОС, поэтому в `src-rtos/board/board.cpp` нет `delay_ms()`:
все ожидания — `OS::sleep()` и event flags. USART3 RX работает на приоритете
NVIC 14 (выше SysTick и PendSV): в режиме прерываний каждый байт сразу
попадает в кольцо, в режиме DMA кольцо наполняет контроллер, а прерывание
по `IDLE` отмечает конец пачки. В обоих случаях `esp_rx_event.wait(1)` будит
процесс на следующем тике.

Стратегию приёма выбирает одна константа `kEspRxStrategy` в
`src-rtos/main.cpp`; обе реализации собраны в образ, и в консоли при старте
печатается, какая из них активна. Байтовый путь даёт минимальную задержку
на коротких ответах AT, DMA — одно прерывание на пачку вместо одного на
байт; на 115200 разница не видна, на 460800 и выше DMA экономит заметную
долю CPU.

DMA касается только USART3 и процесса `esp-at`: такт `DMA1EN` включается
внутри `EspUart::init()` лишь в DMA-ветке, а консоль USART2 в `board_init()`
остаётся на `RxMode::Polled` — без приёмного прерывания и без потока.

![Приём USART3 по DMA: поток, кольцо и флаг IDLE](docs/uart-rx-dma.svg)

### Путь HTTP-запроса

```mermaid
sequenceDiagram
    autonumber
    participant B as Браузер
    participant E as ESP32-C3 · ESP-AT
    participant A as EspAtBridge
    participant S as WebServer
    participant R as WebRouter
    participant L as LedService

    B->>E: GET /api/led/toggle HTTP/1.1
    E-->>A: +IPD,id,len: GET /api/led/toggle HTTP/1.1
    Note over A: EspAt::parse_ipd()<br/>EspAt::http_get_path()
    A-->>S: receive() → conn_id, path
    S->>R: dispatch(path, led, ssid, ip, link_speed())
    R-->>S: Response{LedToggle, 200 OK, JSON}
    S->>L: set(apply(action, now))
    S->>A: respond(conn_id, "200 OK", body)
    A->>E: AT+CIPSEND=id,len + данные (куски ≤ 1024 Б)
    E-->>B: HTTP/1.1 200 OK + JSON

    Note over E,A: +IPD, пришедший во время CIPSEND,<br/>кладётся в очередь (6 записей)
```

Браузер открывает несколько соединений сразу (страница, `/cat`, `/api/status`,
favicon), и запрос может прийти в момент, когда адаптер ждёт ответа на
`AT+CIPSEND`. Такие `+IPD` не выбрасываются: адаптер складывает их в очередь, а
сервер забирает после текущего ответа. Маршруты перечислены ниже.

Маршруты:

| Путь | Ответ |
| --- | --- |
| `GET /` | статус-страница (шаблон в FLASH, данные подтягивает JS) |
| `GET /api/status` | JSON: `{"ssid":"…","ip":"…","uart":921600,"led":0}` |
| `GET /api/led/on`, `/off`, `/toggle` | меняет D2 и возвращает новый статус |
| `GET /led/on`, `/off`, `/toggle` | то же, но отдаёт страницу |
| `GET /ip` | IP станции текстом |
| `GET /cat`, `/cat.jpg`, `/cat-broken`, `/favicon.ico`, `/favicon.png` | статика из FLASH |
| любой другой | HTML-страница 404 |

Скорость линии на странице (`UART · ESP32-C3`, от `115.2 kbit/s` до
`921.6 kbit/s`) проходит путь `EspUart::baud()` → `WebTransport::link_speed()`
→ поле `uart` в JSON → JS-форматтер `kbit/s`.

## Структура проекта

```text
hello-stm32f4/
├── CMakeLists.txt              # цели hello_rtos и hello_stm32f4
├── CMakePresets.json           # stm32-debug / stm32-release (в git)
├── CMakeUserPresets.json       # локальные пути и WiFi-креды (в .gitignore)
├── cmake/arm-none-eabi.cmake   # toolchain-файл CMake
├── ld/STM32F407VE.ld           # 512 КБ FLASH, 128 КБ RAM, 64 КБ CCM
├── cmsis/                      # CMSIS Core + stm32f4xx.h
├── third_party/
│   ├── scmrtos/                # vendored scmRTOS 5.2.0 + порт Cortex-M4F GCC
│   └── doctest/doctest.h       # vendored doctest 2.4.11
├── src-rtos/                   # исходники прошивки hello_rtos
│   ├── board/                  # BSP: startup.c, board.*, retarget.c
│   ├── driver/                 # pin.h, uart.h/.cpp — GPIO-линии и регистры USART
│   ├── service/                # LedService, BlinkService
│   ├── utils/                  # rx_ring.h, dma_rx_ring.h — SPSC-кольца приёма
│   ├── web/                    # web_server.*, web_router.*
│   │   └── assets/             # страницы и картинки как байтовые массивы во FLASH
│   ├── esp-at/                 # всё, что говорит с ESP32-C3 по AT
│   │   ├── esp_at.h/.cpp       # аппаратно-независимый кодек ESP-AT
│   │   ├── esp_at_bridge.h/.cpp# WebTransport поверх ESP-AT
│   │   ├── esp_at_ipd.h/.cpp   # бинарно-безопасный разбор +IPD
│   │   ├── esp_at_stream.h/.cpp# ByteStream поверх ESP-AT (MQTT/TLS)
│   │   └── esp_uart.h/.cpp     # USART3, выбор RX-стратегии
│   ├── web_transport.h         # шов «канал связи»
│   ├── service.h, led.h        # интерфейсы слоёв (заголовки в корне)
│   ├── log.h/.cpp              # printf под общим мьютексом
│   ├── main.cpp                # процессы и объекты синхронизации
│   └── scmRTOS_*.h             # конфигурация ОС под проект
├── src-bare/                   # отдельное дерево голой металлы: startup.c,
│                               # board.*, retarget.c, pin.h, main.cpp
├── tests/                      # отдельный CMake-проект хост-тестов
│   └── os_shim/scmRTOS.h       # заглушка ядра для сборки нативным компилятором
└── docs/                       # SVG-схемы, используемые в этом README
```

Правило раскладки: интерфейсные заголовки лежат в корне модуля
(`web_transport.h`, `service.h`, `led.h`), реализации — в подпапках
(`board/`, `driver/`, `web/`, `service/`, `utils/`), подключаются с префиксом папки
(`board/board.h`, `driver/uart.h`, `utils/rx_ring.h`, `web/web_server.h`).

## Сборка

### Требования

* CLion 2024.2+ (понимает CMake Presets) или CMake ≥ 3.21;
* Arm GNU Toolchain (`arm-none-eabi-gcc`), **Ninja** для консольной сборки;
* для прошивки — OpenOCD (или STM32CubeProgrammer);
* для хост-тестов — нативный C++17-компилятор (g++/clang++) и Ninja.

Пути к тулчейну, OpenOCD и WiFi-кредам в проект **не зашиты** — они задаются
локально через пресет-пользователя, `.env` или `-D`-аргументы.

### Пресеты

| Пресет | Build directory | Назначение |
| --- | --- | --- |
| `stm32-debug` | `build/debug` | Debug, `-Og -g3`, цель `hello_rtos` |
| `stm32-release` | `build/release` | Release, `-O2 -g` |

`CMakeUserPresets.json` (в `.gitignore`) наследует базовый пресет и подставляет
окружение, ничего не коммитя:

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
        "WIFI_PASS": "<пароль>"
      }
    }
  ]
}
```

### В CLion

1. *File → Open* → каталог проекта; CLion подхватит `CMakePresets.json`.
2. Выбери пресет **STM32F407 · Debug** (свой вариант из
   `CMakeUserPresets.json` с путями).
3. *Build → Build Project*. Артефакты — в `build/debug/`: `hello_rtos.elf`,
   `.hex`, `.bin`, `.map`.
4. В конфигурации запуска/отладки выбери цель **`hello_rtos`**.

Базовый `CMakePresets.json` собирает обе цели; `hello_stm32f4` — старый
bare-metal пример из `src-bare/`, он остаётся в репозитории, но к этой
прошивке отношения не имеет.

### Из консоли

```bash
export ARM_GNU_TOOLCHAIN_PATH="<каталог тулчейна>"
export OPENOCD_PATH="<openocd или его каталог>"
export WIFI_SSID="<ssid>"
export WIFI_PASS="<пароль>"

cmake --preset stm32-debug
cmake --build --preset stm32-debug                 # обе цели
cmake --build build/debug --target hello_rtos       # только шлюз
```

Без переменной окружения путь можно передать cache-аргументом:

```bash
cmake -S . -B build/debug -G Ninja -DCMAKE_BUILD_TYPE=Debug \
      -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake \
      -DARM_GNU_TOOLCHAIN_PATH="<каталог тулчейна>"
cmake --build build/debug --target hello_rtos
```

### WiFi-креды

SSID и пароль попадают в прошивку только как строковые литералы
`WIFI_SSID_STRING` / `WIFI_PASS_STRING`. Источники — `environment` в
`CMakeUserPresets.json`, `.env` (читает CLion) или `-DWIFI_SSID=… -DWIFI_PASS=…`.
Все три файла/способа лежат вне git; в репозитории остаются только плейсхолдеры
`YOUR_WIFI_SSID` / `YOUR_WIFI_PASSWORD`, и с ними шлюз просто не подключится.
Поддерживается только **2.4 ГГц**.

### Артефакты и размер

```
FLASH  ≈ 76.7 КБ (15.0 % от 512 КБ)
RAM    ≈ 12.5 КБ (9.8 % от 128 КБ)
```

Это Debug-сборка; линкер сообщает FLASH 78 528 Б, RAM 12 776 Б. В RAM входят
стеки процессов (256 + 1024 + 4096 Б), оба приёмных кольца (1024 и 2048 Б),
объекты ядра и статические буферы. Обе HTML-страницы и обе картинки лежат
во FLASH.

## Прошивка и отладка

### Сборка + прошивка одной целью

Если OpenOCD найден (через `OPENOCD_PATH` или `PATH`), CMake создаёт цель
`flash_hello_rtos`: она пересобирает ELF, прошивает по SWD и сбрасывает плату.

```bash
cmake --build build/debug --target flash_hello_rtos
```

В CLion — выбрать `flash_hello_rtos` в списке целей и нажать Build.
Параметры интерфейса/чипа по умолчанию:
`-f interface/stlink.cfg -f target/stm32f4x.cfg`; при другом пробнике их
переопределяет `-DOPENOCD_BOARD_ARGS=...`.

### Вручную

```bat
REM OpenOCD
openocd -f interface/stlink.cfg -f target/stm32f4x.cfg ^
        -c "program build/debug/hello_rtos.elf verify reset exit"

REM STM32CubeProgrammer CLI
STM32_Programmer_CLI -c port=SWD -w build\debug\hello_rtos.hex -v -rst
```

### Отладка в CLion (F5)

*Settings → Build, Execution, Deployment → Embedded Development*: укажи
`openocd.exe`. Затем *Run → Edit Configurations → «+» → Embedded GDB Server*:

* **Executable / target** — `hello_rtos` (или `build/debug/hello_rtos.elf`);
* **GDB** — `<тулчейн>\bin\arm-none-eabi-gdb.exe`;
* **GDB server** — `openocd.exe`, аргументы
  `-f interface/stlink.cfg -f target/stm32f4x.cfg`;
* **Download executable** — включено (flash + reset).

Сборка Debug содержит `-g3` и `scmRTOS_DEBUG_ENABLE = 1`, поэтому в отладчике
доступны стеки и объекты ожидания по процессам.

### Консоль

USART2 на PA2/PA3, **115200 8N1**, без flow control. Ожидаемый вывод:

```text
scmRTOS demo on STM32F407VET6 @ 168 MHz
pr0=ticker, pr1=PD12 blink, pr2=esp-at
USART3 rx: DMA (burst-end interrupt)
[esp ] AT -> OK (link up, UART 115200)
[esp ] WIFI joined "MyNetwork"  IP=192.168.1.42
[esp ] UART 460800 (4x, volatile)
[esp ] UART 921600 (8x, volatile)
[esp ] HTTP server on http://192.168.1.42/ (port 80)
[esp ] GET / -> served
[esp ] GET /api/status -> served
[esp ] GET /api/led/toggle -> served
```

Если точка доступа не поднялась, процесс `pr2` повторяет bring-up раз в 3 с и
пишет причину (`AT -> NO OK`, `WIFI join failed`). Heartbeat на PD12 мигает
каждые 500 мс; **D2** (PA1) меняет состояние со страницы.

## Хост-тесты (doctest + CTest)

`tests/` — отдельный CMake-проект, который собирается **нативным**
компилятором и ничего не прошивает. В него попадает ровно тот же код, что
уходит в `hello_rtos`: `esp-at/esp_at.cpp`, `web/web_router.cpp`, `web/web_server.cpp`,
`utils/rx_ring.h` и `utils/dma_rx_ring.h`. Подменяются только две вещи,
невозможные на хосте:

* `tests/os_shim/scmRTOS.h` — заглушка `OS::sleep()` без планировщика;
* `tests/log_stub.cpp` — `Log::printf()` запоминает последнюю строку.

Швы `WebTransport` и `Led` в тестах реализуются фиктивными объектами со
скриптом запросов и записью ответов. Всего — **60 тестовых кейсов**.

| Файл | Предмет |
| --- | --- |
| `tests/esp_at_test.cpp` | сборка строк AT, CRLF, переполнение и ресинхронизация, классификация `OK`/`ERROR`/`FAIL`/`> `/`+IPD`/`+CWJAP:n`, `AT+CIPSEND=<id>,<len>`, HTTP-заголовки, разбор `GET <path> HTTP/…` |
| `tests/rx_ring_test.cpp` | FIFO-порядок, точная ёмкость, отказ при переполнении, перенос индексов, `reset()` |
| `tests/dma_rx_ring_test.cpp` | индексы от NDTR, перенос через границу буфера, ровный полный круг, перезапись непрочитанного и счётчик потерь, `reset()` |
| `tests/web_router_test.cpp` | каждый маршрут, состояние LED «до/после», скорость линии в JSON, экранирование SSID, 404, отказ вместо обрезанного JSON |
| `tests/web_server_test.cpp` | цикл «приём → маршрут → ответ» на фиктивном транспорте, эффект на LED, строка лога, неудачная отправка |

Запуск (хостовые `g++`/`ninja` задаются в `tests/CMakeUserPresets.json`,
он в `.gitignore`):

```bash
cd tests
cmake --preset host-local
cmake --build --preset host-local
ctest --preset host-local
```

Без пресетов — одной командой из корня:

```bat
g++ -std=c++17 -Wall -Wextra -Wshadow -Isrc-rtos -Itests -Itests/os_shim -Ithird_party/doctest ^
    tests/test_main.cpp tests/log_stub.cpp tests/esp_at_test.cpp tests/rx_ring_test.cpp ^
    tests/dma_rx_ring_test.cpp tests/web_router_test.cpp tests/web_server_test.cpp ^
    src-rtos/esp-at/esp_at.cpp src-rtos/web/web_router.cpp src-rtos/web/web_server.cpp ^
    src-rtos/web/assets/index_page.cpp src-rtos/web/assets/not_found_page.cpp ^
    src-rtos/web/assets/cat_image.cpp src-rtos/web/assets/cat_broken_image.cpp ^
    src-rtos/web/assets/favicon_image.cpp -o build/host_tests.exe && build/host_tests.exe
```

Полезные ключи doctest: `-ts=web_router` (набор), `-tc="*404*"` (кейс),
`-s` (показать проверки), `--list-test-cases`.

## Драйверы: `Pin` и `Uart`

Регистровые операции собраны в двух небольших классах, чтобы прикладной код
читался как описание железа. Инициализация USART3 целиком выглядит так:

```cpp
constexpr Pin kPinTx{Pin::Port::C, 10};                 // USART3_TX
constexpr Pin kPinRx{Pin::Port::C, 11};                 // USART3_RX
constexpr Uart kUart{Uart::Instance::Usart3, 42'000'000u};  // APB1

kPinTx.configure_af(7, Pin::Speed::VeryHigh);
kPinRx.configure_af(7, Pin::Speed::VeryHigh, Pin::Pull::Up);
kUart.begin(115'200u, Uart::RxMode::Interrupt);         // 8N1, RXNEIE
```

`Uart::begin()` сам сбрасывает `CR1/CR2/CR3` (8 бит данных, 1 стоп-бит, без
flow control), считает `BRR` из `PCLK` и включает `TE | RE | UE` плюс
названный RX-триггер: `RXNEIE` в режиме `Interrupt`, `IDLEIE` и `CR3.DMAR`
в режиме `Dma`. Второй режим включается той же строкой с
`Uart::RxMode::Dma`; поток DMA1 Stream1 / Channel 4 настраивает `EspUart`,
и контроллер пишет прямо в буфер `DmaRxRing`, без промежуточной копии.
Приложение больше не пишет в регистры USART — ни в `init()`, ни в ISR:

* `Pin` — порт + номер и именованные `Mode`/`Speed`/`Pull`, AF-настройка,
  запись одним битом через `BSRRL`/`BSRRH`;
* `Uart` — `begin()`, `set_baud()`, `write()`, `write_byte()`, `read()`;
  ожидание `TXE`/`TC` и обработка `RXNE`/`ORE` спрятаны внутри.

Проект использует C++17 по полной: `enum class`, `constexpr`-объекты,
`[[nodiscard]]`, `noexcept`, разделители разрядов (`42'000'000u`),
шаблонные процессы `OS::process<prN, stack_bytes>`. Сборка идёт с
`-fno-exceptions -fno-rtti`; динамической памяти нет ни в прошивке, ни в тестах.

## Под другую плату или чип

* Скрипт линкера: `ld/STM32F407VE.ld` (адреса и размеры областей).
* Тактирование, пины, консоль: `src-rtos/board/board.cpp`; частота кварца задаётся
  `HSE_VALUE` в `CMakeLists.txt`.
* Таблица векторов и startup: `src-rtos/board/startup.c`.
* Пробник/чип для OpenOCD: `-DOPENOCD_BOARD_ARGS=…`.
* Для 5 ГГц или другого модуля меняется только реализация `WebTransport` —
  сервер и маршрутизация останутся прежними.

## Вендоринг и лицензии

* scmRTOS v5.2.0 — MIT, `third_party/scmrtos/` (ядро + порт Cortex-M4F GCC).
* doctest 2.4.11 — MIT, один заголовок `third_party/doctest/doctest.h`.
* CMSIS Core и `stm32f4xx.h` взяты из `scmrtos-sample-projects`.
