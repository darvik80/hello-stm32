# hello-stm32f4

Минимальный «Hello, world!» для **STM32F407VG** (плата STM32F4-Discovery):
часы 168 МГц от кварца 8 МГц, `printf()` через USART2 (PA2/PA3, 115200 8N1),
раз в секунду переключаются светодиоды PD12–PD15.

> У встроенного ST-Link/V2 на Discovery **нет виртуального COM-порта**, а второй
> mini-USB (CN5) — это USB OTG FS самого МК. Поэтому для вывода нужен внешний
> USB-UART адаптер: RX адаптера → PA2, TX → PA3, GND → GND.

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
| `src-rtos/main.cpp` | demo scmRTOS: 3 процесса (цель `hello_rtos`) |
| `src-rtos/scmRTOS_CONFIG.h`, `scmRTOS_TARGET_CFG.h`, `scmRTOS_extensions.h` | конфигурация ОС под проект |
| `third_party/scmrtos/` | vendored ядро scmRTOS v5.2.0 (`core/`) + порт Cortex-M4F GCC (`port/cortex/mx-gcc/`) |
| `cmsis/` | CMSIS Core V4.30 + `stm32f4xx.h` (взяты из `scmrtos-sample-projects`) |
| `ld/STM32F407VG.ld` | 1 МБ flash, 128 КБ RAM, 64 КБ CCM |
| `cmake/arm-none-eabi.cmake` | toolchain-файл для CMake/CLion |
| `CMakePresets.json` | пресеты `stm32-debug` и `stm32-release` |

## Требования

* CLion 2024.2+ (поддерживает CMake Presets) либо CMake ≥ 3.21;
* Arm GNU Toolchain (`arm-none-eabi-gcc`). Portable-сборка уже лежит в
  `D:\tools\arm-gnu-toolchain\xpack-arm-none-eabi-gcc-15.2.1-1.1`.

Toolchain ищется в таком порядке: `-DARM_GNU_TOOLCHAIN_PATH=...`,
переменная окружения `ARM_GNU_TOOLCHAIN_PATH`, затем `PATH`.
Переменная указывает на каталог, **внутри которого есть `bin/`**.

Рекомендуемый способ — project-local, без правки окружения пользователя:
*Settings → Build, Execution, Deployment → CMake → (профиль) → CMake options*:

```text
-DARM_GNU_TOOLCHAIN_PATH=D:\tools\arm-gnu-toolchain\xpack-arm-none-eabi-gcc-15.2.1-1.1
```

То же добавить в профиль Release. Хранится в `.idea`, систему не трогает.
Страницу *Settings → Toolchains* для кросс-сборки трогать не нужно:
компиляторы задаёт `cmake/arm-none-eabi.cmake`, а подсказки кода берутся
из `compile_commands.json`.

Если хочется, чтобы переменная была в любой консоли (опционально):

```bat
setx ARM_GNU_TOOLCHAIN_PATH "D:\tools\arm-gnu-toolchain\xpack-arm-none-eabi-gcc-15.2.1-1.1"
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
export ARM_GNU_TOOLCHAIN_PATH="D:/tools/arm-gnu-toolchain/xpack-arm-none-eabi-gcc-15.2.1-1.1"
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
>       -DARM_GNU_TOOLCHAIN_PATH="D:/tools/arm-gnu-toolchain/xpack-arm-none-eabi-gcc-15.2.1-1.1"
> cmake --build build/debug
> ```

## Прошивка и проверка

Плата STM32F4-Discovery, ST-Link подключён по SWD. Любой из вариантов:

```bat
REM STM32CubeProgrammer CLI
STM32_Programmer_CLI -c port=SWD -w build\debug\hello_stm32f4.hex -v -rst

REM OpenOCD
openocd -f board/stm32f4discovery.cfg ^
        -c "program build/debug/hello_stm32f4.elf verify reset exit"
```

Терминал: COM-порт внешнего USB-UART адаптера (на Discovery у ST-Link VCP нет),
**115200 8N1**, без flow control. Должно появиться:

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
  OPENOCD_PATH=D:\tools\xpack-openocd-0.12.0-7\bin\openocd.exe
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

Portable OpenOCD уже лежит в `D:\tools\xpack-openocd-0.12.0-7\bin\openocd.exe`
(ставить ничего не нужно). Проверено: прошивка и отладочная сессия работают.

1. *Settings → Build, Execution, Deployment → Embedded Development*:
   укажи путь к `openocd.exe` выше (чтобы CLion сам его находил).
2. *Run → Edit Configurations → «+» → Embedded GDB Server*:
   * **Executable / target** — цель `hello_stm32f4` (или `build/debug/hello_stm32f4.elf`);
   * **GDB** — `D:\tools\arm-gnu-toolchain\xpack-arm-none-eabi-gcc-15.2.1-1.1\bin\arm-none-eabi-gdb.exe`;
   * **GDB server** — `D:\tools\xpack-openocd-0.12.0-7\bin\openocd.exe`;
   * **аргументы сервера** — `-f board/stm32f4discovery.cfg`
     (эквивалент: `-f interface/stlink.cfg -f target/stm32f4x.cfg`);
   * **Download executable** — включено (flash + reset).
3. F5: CLion соберёт, прошьёт и остановится на точках останова.

Прошивка без CLion:

```bat
D:\tools\xpack-openocd-0.12.0-7\bin\openocd.exe -f interface/stlink.cfg -f target/stm32f4x.cfg ^
        -c "program build/debug/hello_stm32f4.elf verify reset exit"
```

## Demo scmRTOS (цель `hello_rtos`)

Вторая цель показывает «магию ОС» поверх того же startup/CMSIS/board-кода:
несколько независимо работающих процессов, синхронизацию и планирование.
Используется **scmRTOS v5.2.0** (ядро + порт Cortex-M4F GCC vendored в
`third_party/scmrtos/`, конфигурация — в `src-rtos/`).

Три процесса (в порядке убывания приоритета; `pr0` — наивысший):

| Процесс | Приоритет | Что делает |
| --- | --- | --- |
| `led-1hz`  | `pr0` | ждёт событие `timer_event` (1 Гц из ISR SysTick), мигает PD13 и печатает `[1hz ]` |
| `tick-500ms` | `pr1` | `OS::sleep(500)`, затем выставляет event flag `tick_event` (процесс → процесс) |
| `console`  | `pr2` | ждёт `tick_event`, мигает PD12 и печатает `[hb  ]` |

Продемонстрированные механизмы ОС:

* **приоритеты и вытеснение** — три процесса с разными приоритетами;
* **`OS::sleep()`** — кооперативные паузы вместо busy-wait;
* **event flags** — `tick_event` (процесс→процесс) и `timer_event`
  (ISR→процесс, через `signal_isr()`);
* **mutex** — `uart_mutex` сериализует `printf()` из двух процессов,
  чтобы строки не перемешивались;
* **system timer hook** — `OS::system_timer_user_hook()` делит 1 кГц SysTick
  до 1 Гц;
* **idle hook** — `OS::idle_process_user_hook()` уводит ядро в `__WFI()`,
  когда все процессы спят.

> Важно: в этой цели SysTick принадлежит ОС (1 кГц, 1 мс тик). Поэтому
> `delay_ms()` из `board.cpp` здесь **не используется** — все паузы через
> `OS::sleep()` / event flags. `board_init()` по-прежнему настраивает часы,
> GPIO и USART2.

Ожидаемый вывод в терминал (115200 8N1), строки двух «печатающих» процессов
чередуются под защитой mutex:

```text
scmRTOS demo on STM32F407VG @ 168 MHz
pr0=1Hz timer LED, pr1=500ms ticker, pr2=console
[hb  ] beat = 1, tick = 500
[1hz ] second = 1
[hb  ] beat = 2, tick = 1000
[hb  ] beat = 3, tick = 1500
[1hz ] second = 2
...
```

Светодиоды: **PD13** (LD4, оранжевый) мигает 1 Гц — его ведёт событие из ISR
таймера; **PD12** (LD3, зелёный) переключается ~2 Гц — от 500 мс «heartbeat».
Разные частоты наглядно подтверждают, что работают оба источника событий.

Размер (Debug, проверено): FLASH ≈ 7.3 КБ (0.70 %), RAM ≈ 5.9 КБ (4.47 %) —
примерно +1.7 КБ flash и +2.9 КБ RAM к bare-metal (стеки трёх процессов
1024+256+1024 Б, стек idle и данные ядра).

### Прошивка `hello_rtos`

```bat
REM OpenOCD
D:\tools\xpack-openocd-0.12.0-7\bin\openocd.exe -f interface/stlink.cfg -f target/stm32f4x.cfg ^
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
