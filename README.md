# hello-stm32f4

Минимальный «Hello, world!» для **STM32F4xx** (STM32F407VG):
часы 168 МГц от кварца 8 МГц, `printf()` через USART2 (PA2/PA3, 115200 8N1),
раз в секунду переключаются светодиоды PD12–PD15.

Проект собран на знаниях из соседних репозиториев `scmrtos`,
`scmrtos-sample-projects` и `doc-ru`: взяты их подход к startup-коду,
таблица векторов STM32F40_41xxx, CMSIS-заголовки и схема инициализации
тактирования.

В проекте **две цели** (обе собираются по умолчанию):

* **`hello_stm32f4`** — чистый bare-metal «Hello, world!» без ОС.
* **`hello_rtos`** — тот же startup/CMSIS/board-код, но поверх RTOS
  **scmRTOS v5.2.0**: три совместно работающих процесса, event flags,
  mutex, системный таймер и idle-hook. Ядро scmRTOS лежит (vendored) в
  `third_party/scmrtos/`. Подробности — в разделе
  [Demo scmRTOS](#demo-scmrtos-цель-hello_rtos) ниже.

## Что внутри

| Путь | Назначение |
| --- | --- |
| `src/startup.c` | Reset_Handler, таблица векторов, копирование `.data`, обнуление `.bss`, вызов конструкторов |
| `src/board.cpp` | PLL 8 МГц → 168 МГц, GPIO, USART2, SysTick-задержка |
| `src/main.cpp` | bare-metal hello world (цель `hello_stm32f4`) |
| `src/retarget.c` | `_write()` → USART2, чтобы работал `printf()` |
| `src-rtos/main.cpp` | demo scmRTOS: 4 процесса + WiFi-шлюз на ESP32-C3 с мини HTTP-сервером (цель `hello_rtos`) |
| `src-rtos/scmRTOS_CONFIG.h`, `scmRTOS_TARGET_CFG.h`, `scmRTOS_extensions.h` | конфигурация ОС под проект |
| `third_party/scmrtos/` | vendored ядро scmRTOS v5.2.0 (`core/`) + порт Cortex-M4F GCC (`port/cortex/mx-gcc/`) |
| `cmsis/` | CMSIS Core V4.30 + `stm32f4xx.h` (взяты из `scmrtos-sample-projects`) |
| `ld/STM32F407VG.ld` | 1 МБ flash, 128 КБ RAM, 64 КБ CCM |
| `cmake/arm-none-eabi.cmake` | toolchain-файл для CMake/CLion |
| `CMakePresets.json` | пресеты `stm32-debug` и `stm32-release` |

## Требования

* CLion 2024.2+ (поддерживает CMake Presets) либо CMake ≥ 3.21;
* Arm GNU Toolchain (`arm-none-eabi-gcc`) — любая сборка; путь к ней задаётся
  ниже (в проект не зашивается).

Toolchain ищется в таком порядке: `-DARM_GNU_TOOLCHAIN_PATH=...`,
переменная окружения `ARM_GNU_TOOLCHAIN_PATH`, затем `PATH`.
Переменная указывает на каталог, **внутри которого есть `bin/`**.

Рекомендуемый способ — project-local, без правки окружения пользователя:
*Settings → Build, Execution, Deployment → CMake → (профиль) → CMake options*:

```text
-DARM_GNU_TOOLCHAIN_PATH=<каталог тулчейна>
```

То же добавить в профиль Release. Хранится в `.idea`, систему не трогает.
Страницу *Settings → Toolchains* для кросс-сборки трогать не нужно:
компиляторы задаёт `cmake/arm-none-eabi.cmake`, а подсказки кода берутся
из `compile_commands.json`.

Если хочется, чтобы переменная была в любой консоли (опционально):

```bat
setx ARM_GNU_TOOLCHAIN_PATH "<каталог тулчейна>"
```

затем перезапустить CLion.

## Сборка в CLion

1. *File → Open* → каталог `hello-stm32f4`.
2. CLion подхватит `CMakePresets.json`; выбери пресет **STM32F407 · Debug**
   (или **Release**).
3. *Build → Build Project*. Собираются **обе цели**; результат в `build/debug/`:
   `hello_stm32f4.elf` и `hello_rtos.elf` (рядом `.hex`, `.bin`, `.map`).
   В конфигурации запуска/отладки выбирай нужную цель (`hello_stm32f4` или
   `hello_rtos`).

Если CLion не использует пресеты, задай в профиле CMake:
*CMake options*: `-DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake`,
*Build directory*: `build/debug`.

## Сборка из консоли

```bash
export ARM_GNU_TOOLCHAIN_PATH="<каталог тулчейна>"
cmake --preset stm32-debug
cmake --build --preset stm32-debug                 # обе цели
cmake --build --preset stm32-debug --target hello_rtos   # только RTOS-demo
```

Для Ninja вне CLion нужен `ninja` в `PATH` (в CLion он встроенный).

> Пресет берёт `ARM_GNU_TOOLCHAIN_PATH` из окружения, поэтому в консоли нужен
> `export` выше. Альтернатива без переменной окружения — передать путь
> cache-аргументом при ручной конфигурации (toolchain-файл пробрасывает его
> и во внутренние `try_compile`-проверки CMake):
>
> ```bash
> cmake -S . -B build/debug -G Ninja -DCMAKE_BUILD_TYPE=Debug \
>       -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake \
>       -DARM_GNU_TOOLCHAIN_PATH="<каталог тулчейна>"
> cmake --build build/debug
> ```

## Прошивка и проверка

Плата на STM32F4xx, ST-Link подключён по SWD:

![ST-Link → STM32F4: подключение по SWD](docs/stlink-stm32f4-swd.png)

Любой из вариантов:

```bat
REM STM32CubeProgrammer CLI
STM32_Programmer_CLI -c port=SWD -w build\debug\hello_stm32f4.hex -v -rst

REM OpenOCD
openocd -f interface/stlink.cfg -f target/stm32f4x.cfg ^
        -c "program build/debug/hello_stm32f4.elf verify reset exit"
```

Терминал: COM-порт USB-UART на PA2/PA3, **115200 8N1**, без flow control. Должно
появиться:

```text
Hello, world!
STM32F407VG @ 168 MHz, USART2 @ 115200 8N1
Hello from STM32F4! tick = 0
Hello from STM32F4! tick = 1
...
```

Одновременно раз в секунду переключаются LEDs LD3–LD6 (PD12–PD15).

### Build & flash в один клик (цели `flash_*`)

Чтобы собрать и прошить плату одной кнопкой (без подключения отладчика),
в проекте есть CMake-цели **`flash_hello_stm32f4`** и **`flash_hello_rtos`**.
Каждая сначала пересобирает свою прошивку, затем пишет её по SWD через OpenOCD
и делает сброс (`program … verify reset exit`).

Путь к OpenOCD не зашит в проект. `OPENOCD_PATH` может указывать **либо на сам
`openocd(.exe)`, либо на каталог** (тогда бинарник ищется в `bin/`). Задать его
можно любым способом:

* в CLion — строкой в проектном `.env` (это единственный вариант, который работает
  с **CMake Presets**, где поле *CMake options* игнорируется):

  ```dotenv
  OPENOCD_PATH=<путь к openocd.exe>
  ```

* `-DOPENOCD_PATH=...` в *CMake options* профиля (если пресеты не используются);
* обычной переменной окружения `OPENOCD_PATH`;
* либо просто добавив `openocd` в `PATH`.

Если OpenOCD не найден, цели `flash_*` не создаются (CMake печатает строку
статуса). Точно так же через `.env` задаётся и `ARM_GNU_TOOLCHAIN_PATH`.

**В CLion:**

1. Добавь `OPENOCD_PATH=...` в `.env` проекта (рядом с `ARM_GNU_TOOLCHAIN_PATH`).
2. *Tools → CMake → Reset Cache and Reload Project* — в логе появится
   `OpenOCD: …/openocd.exe (flash_* targets enabled)`.
3. В выпадающем списке таргетов (на верхней панели) выбери **`flash_hello_rtos`**
   (или `flash_hello_stm32f4`) и нажми **Build** (молоток / `Ctrl+F9`).
   Прошивка соберётся, зальётся в плату и запустится; лог OpenOCD — в окне сборки.

**Из консоли** (после конфигурации, подхватившей `OPENOCD_PATH`):

```bash
cmake --build build/debug --target flash_hello_rtos
cmake --build build/debug --target flash_hello_stm32f4
```

Это именно «build + flash + run». Для пошаговой отладки (останов на точках)
используй *Embedded GDB Server* ниже.

### Отладка в CLion (F5)

Нужен OpenOCD с поддержкой ST-Link; путь к нему задаётся переменной
`OPENOCD_PATH` (см. выше) и в проект не зашивается.

1. *Settings → Build, Execution, Deployment → Embedded Development*:
   укажи путь к `openocd.exe` (чтобы CLion сам его находил).
2. *Run → Edit Configurations → «+» → Embedded GDB Server*:
   * **Executable / target** — цель `hello_stm32f4` (или `build/debug/hello_stm32f4.elf`);
   * **GDB** — `<каталог тулчейна>\bin\arm-none-eabi-gdb.exe`;
   * **GDB server** — `<путь к openocd.exe>`;
   * **аргументы сервера** — `-f interface/stlink.cfg -f target/stm32f4x.cfg`);
   * **Download executable** — включено (flash + reset).
3. F5: CLion соберёт, прошьёт и остановится на точках останова.

Прошивка без CLion:

```bat
<путь к openocd.exe> -f interface/stlink.cfg -f target/stm32f4x.cfg ^
        -c "program build/debug/hello_stm32f4.elf verify reset exit"
```

## Demo scmRTOS (цель `hello_rtos`)

Вторая цель показывает «магию ОС» поверх того же startup/CMSIS/board-кода:
несколько независимо работающих процессов, синхронизацию и планирование, а
заодно и прикладную задачу — **ESP32-C3 работает интернет-шлюзом**. Четвёртый
процесс поднимает модуль по AT-командам, входит в точку доступа и держит мини
HTTP-сервер; страница сервера управляет светодиодом D2. Используется
**scmRTOS v5.2.0** (ядро + порт Cortex-M4F GCC vendored в `third_party/scmrtos/`,
конфигурация — в `src-rtos/`).

Подключение ESP32-C3 к STM32 — четыре провода по USART3 (115200 8N1, без flow control):

![STM32F4 → ESP32-C3: интернет-шлюз по UART (ESP-AT)](docs/esp32c3-stm32f4-uart.png)

Четыре процесса (в порядке убывания приоритета; `pr0` — наивысший):

| Процесс | Приоритет | Что делает |
| --- | --- | --- |
| `TProcLed` | `pr0` | ждёт событие `timer_event` (1 Гц из ISR SysTick) и переключает индикатор таймера на PD14 |
| `TProcTick` | `pr1` | `OS::sleep(500)`, затем выставляет event flag `tick_event` (процесс → процесс) |
| `TProcConsole` | `pr2` | ждёт `tick_event` и переключает heartbeat-светодиод **D1** на PD12 |
| `TProcEsp` | `pr3` | ведёт AT-линию с ESP32-C3 по USART3, входит в WiFi и обслуживает HTTP-запросы, управляя светодиодом **D2** на PA1 |

Продемонстрированные механизмы ОС:

* **приоритеты и вытеснение** — четыре процесса с разными приоритетами;
* **`OS::sleep()`** — кооперативные паузы вместо busy-wait;
* **event flags** — `tick_event` (процесс→процесс) и `timer_event`
  (ISR→процесс, через `signal_isr()`);
* **mutex** — `uart_mutex` сериализует `printf()`, чтобы строки из разных
  мест не перемешивались;
* **system timer hook** — `OS::system_timer_user_hook()` делит 1 кГц SysTick
  до 1 Гц;
* **idle hook** — `OS::idle_process_user_hook()` уводит ядро в `__WFI()`,
  когда все процессы спят.

> Важно: в этой цели SysTick принадлежит ОС (1 кГц, 1 мс тик). Поэтому
> `delay_ms()` из `board.cpp` здесь **не используется** — все паузы через
> `OS::sleep()` / event flags. `board_init()` по-прежнему настраивает часы,
> GPIO и USART2.

Ожидаемый вывод в терминал (115200 8N1): приветственный баннер, затем
служебные строки процесса `TProcEsp` — статус AT-линии, вход в WiFi, адрес
сервера и приём HTTP-запросов:

```text
scmRTOS demo on STM32F407VG @ 168 MHz
pr0=timer LED, pr1=ticker, pr2=heartbeat LED, pr3=esp-at
[esp ] AT -> OK (link up, 1 tries)
[esp ] WIFI joined "MyNetwork"  IP=192.168.1.42
[esp ] HTTP server on http://192.168.1.42/ (port 80)
[esp ] GET / -> served
[esp ] GET /api/led/toggle -> served
...
```

Светодиоды на этой плате: **D1** (PD12) мигает ~2 Гц от 500 мс «heartbeat» —
его видно; **D2** (PA1, схема sink — активный низкий уровень) зажигается и
гаснет со страницы HTTP-сервера. Индикаторы таймера (PD14) и состояния
AT-линии (PD15) разведены на порты GPIOD, но физически светодиодов на них нет.

Размер (Debug, проверено): FLASH ≈ 46 КБ (4.4 %), RAM ≈ 11 КБ (8.4 %).
Стеки процессов — 1024+256+1024+4096 Б (`TProcLed`/`TProcTick`/`TProcConsole`/
`TProcEsp`), плюс embedded-страница и картинка-маскот в FLASH.

### Прошивка `hello_rtos`

```bat
REM OpenOCD
<путь к openocd.exe> -f interface/stlink.cfg -f target/stm32f4x.cfg ^
        -c "program build/debug/hello_rtos.elf verify reset exit"

REM STM32CubeProgrammer CLI
STM32_Programmer_CLI -c port=SWD -w build\debug\hello_rtos.hex -v -rst
```

Отладка F5 настраивается так же, как для `hello_stm32f4` (см. выше), — только
в *Executable / target* выбери цель **`hello_rtos`**.

## Под другую плату/чип

* Скрипт линкера: `ld/STM32F407VG.ld` (размеры Flash/RAM, адреса).
* Тактирование и пины: `src/board.cpp` (`HSE_VALUE` передаётся из
  `CMakeLists.txt`, вывод — USART2 PA2/PA3).
* Таблица векторов: `src/startup.c` (для F401/F411 нужен свой набор
  прерываний и другой линкер-скрипт).
