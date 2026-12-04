# ТЗ: Интеграция управления апплетами в Cogitor IoT Platform

## 1. Цель

Добавить в **Cogitor IoT Platform** вкладку **Applets** на странице устройства, которая автоматически отображается для устройств с поддержкой динамических апплетов и позволяет:
* просматривать установленные/запущенные апплеты, их статус, потребление RAM и граф зависимостей;
* запускать, останавливать, перезапускать и удалять апплеты;
* устанавливать и обновлять апплеты (`.app` + `.json`) с платформы (OTA, см. раздел 3.6);
* просматривать метаданные апплета (описание, версия, экспорты, зависимости) и редактировать его `properties` через автогенерируемую форму;
* выполнять команды консоли оператора (`cmd`, см. раздел 3.5).

Статус реализации помечен у каждого метода: **✅ в прошивке**, **🟡 частично**, **⏳ не реализовано**.

---

## 2. Обнаружение поддержки (Feature Detection)

Устройство публикует read-only reported-атрибут `features` и отчёт о состоянии апплетов `apps`. Состояние апплетов локальное: desired-атрибут `apps` устройство не применяет, поэтому старое значение на платформе не запускает апплет после перезагрузки. Запуск и остановка выполняются только через RPC `applet` или консоль.

В безопасном режиме (`!BOOT`, sticky после 3 нездоровых загрузок подряд) грузятся `uart`, `http`, `store`, `iot`; `autostart.txt` при этом не используется.

Пример отчёта:

```json
{
  "features": ["applets"],
  "apps": {
    "http": "running",
    "store": "running",
    "site": "running",
    "iot": "running",
    "coap": "running"
  }
}
```

**Правило UI:** вкладка **Applets** отображается на странице устройства, если `device.reported.features` — массив строк, содержащий `"applets"`.

---

## 3. Протокол взаимодействия (RPC-методы)

Все операции выполняются через стандартный механизм RPC (`POST /v1/r/cmd` / `invoke_rpc`). Ответ RPC имеет поля `code` (0 = ок, иначе HTTP-подобный код), `message` и опционально `data`.

| Метод | Статус | Назначение |
| --- | --- | --- |
| `applet` `list` | ✅ | Список апплетов, состояние, RAM, refs |
| `applet` `info` | ✅ | Манифест и конфиг апплета |
| `applet` `status` | ✅ | Состояние всех апплетов (`apps`) |
| `applet` `start` / `stop` / `restart` / `remove` | ✅ | Жизненный цикл |
| `applet` `install-begin` / `install-chunk` / `install-end` / `install-abort` | ✅ | Установка или обновление с платформы, чанками (раздел 3.6) |
| `applet-config` `get` / `set` | 🟡 / ⏳ | Конфиг апплета (раздел 3.4) |
| `cmd` | ✅ | Консоль оператора (раздел 3.5) |
| `rpc-list` | ✅ | Каталог методов устройства |
| `reboot` | ✅ | Перезагрузка с задержкой `delayMs` |

### 3.1. Список апплетов — `applet` (`action: "list"`) ✅

**Запрос:**
```json
{ "method": "applet", "params": { "action": "list" } }
```

**Ответ (`data`):**
```json
{
  "applets": [
    { "name": "http",  "state": "running", "ram": 8328,  "refs": 2 },
    { "name": "store", "state": "running", "ram": 2292,  "refs": 0 },
    { "name": "site",  "state": "running", "ram": 4032,  "refs": 0 },
    { "name": "iot",   "state": "running", "ram": 15260, "refs": 0 },
    { "name": "coap",  "state": "running", "ram": 10468, "refs": 0 }
  ]
}
```

| Поле | Тип | Описание |
| --- | --- | --- |
| `name` | `string` | Имя апплета (`[a-z0-9_-]{1,15}`) |
| `state` | `enum` | `"running" \| "stopped" \| "failed" \| "missing"` |
| `ram` | `number` | Выделенная память апплета в байтах (`0`, если остановлен) |
| `refs` | `number` | Количество других запущенных апплетов, зависящих от данного (`refs > 0` → кнопка **Stop** заблокирована с подсказкой) |

### 3.2. Метаданные и конфиг апплета — `applet` (`action: "info"`) ✅

Устройство читает манифест `/flash/apps/<name>.json` и конфиг `/flash/cfg/<name>.json` с флеш-памяти. Конфиг читается, только если файл не больше 512 байт (буфер на устройстве). Больший файл не отдаётся, поле `config` тогда отсутствует. Манифест в RAM не хранится.

**Запрос:**
```json
{ "method": "applet", "params": { "action": "info", "name": "iot" } }
```

**Ответ (`data`):**
```json
{
  "name": "iot",
  "state": "running",
  "ram": 15260,
  "refs": 0,
  "manifest": {
    "name": "iot",
    "title": "Cogitor IoT Client",
    "version": "1.0.0",
    "description": "Telemetry, NTP, logs, attributes and RPC over whichever transport applet runs (coap or mqtt)",
    "exports": [],
    "deps": [],
    "properties": [
      { "key": "logsEnabled", "type": "boolean", "label": "Upload logs", "default": true },
      { "key": "logLevel", "type": "enum", "label": "Log level", "values": ["debug", "info", "warn", "error"], "default": "info" }
    ]
  },
  "config": {
    "logsEnabled": true,
    "logLevel": "info"
  }
}
```

Если `/flash/cfg/<name>.json` отсутствует, поле `config` не возвращается, и UI использует `default` из манифеста.

#### Схема `manifest.properties[]`

| Поле | Тип | Обязательно | Описание |
| --- | --- | --- | --- |
| `key` | `string` | да | Ключ свойства в JSON-конфиге |
| `type` | `enum` | да | `"boolean" \| "number" \| "string" \| "enum"` |
| `label` | `string` | да | Подпись поля в UI |
| `default` | `any` | нет | Значение по умолчанию |
| `values` | `string[]` | для `enum` | Список допустимых значений |
| `min` / `max` | `number` | нет | Границы для `number` |

### 3.3. Управление жизненным циклом — `applet` (`start` / `stop` / `restart` / `remove`) ✅

**Запрос:**
```json
{ "method": "applet", "params": { "action": "start|stop|restart|remove", "name": "site" } }
```

* `start` — загружает апплет и его зависимости из `/flash/apps/`, обновляет `autostart.txt`. Ошибка загрузки → `code: 409`, `message` содержит причину (например, `out of memory`).
* `stop` — выгружает апплет из RAM. `code: 409`, если `refs > 0` (причина в `message`) или если это `iot`.
* `restart` — `stop` + `start`. `code: 409` для `iot`.
* `remove` — удаляет `/flash/apps/<name>.app`. `code: 409` (`stop applet before remove`), если апплет запущен; `code: 404`, если файл не найден.
* `stop` / `restart` для `coap` и `mqtt` — транспорт, по которому идёт сам RPC, поэтому ответ приходит сразу с `message: "scheduled"`, а выгрузка выполняется через ~400 мс. Если остановлен активный транспорт, `iot` переключается на второй (`coap` ↔ `mqtt`) и переподключается. Устройство на время переключения может показываться `offline`. Подробности: [README, «Транспорт IoT»](../README.md#транспорт-iot-выбор-во-время-работы).
* Память: апплеты делят кучу ~64 КБ. Загрузка может не пройти из-за фрагментации, даже если суммарно памяти хватает. Ошибка приходит как `409` с текстом `out of memory`.

### 3.4. Конфигурация апплета — `applet-config` 🟡 / ⏳

**Текущее состояние (🟡):** метод `applet-config` с любыми параметрами возвращает только карту автозапуска:

```json
{ "method": "applet-config", "params": {} }
→ { "autostart": { "uart": true, "http": true, "store": true, "site": true, "iot": true, "coap": true, "mqtt": true } }
```

Параметры `name`, `action`, `config` пока игнорируются. Список в `rpc-list` объявляет `name` и `autostart`, но чтение конкретного апплета и запись пока не работают.

**Целевой контракт (⏳):**

Чтение конфига апплета (`config` из `/flash/cfg/<name>.json`, значения по умолчанию из манифеста):
```json
{ "method": "applet-config", "params": { "name": "iot", "action": "get" } }
→ { "name": "iot", "autostart": true, "config": { "logsEnabled": true, "logLevel": "info" } }
```

Запись конфига (устройство проверяет значения по `manifest.properties`, пишет `/flash/cfg/<name>.json` атомарно):
```json
{ "method": "applet-config", "params": { "name": "iot", "action": "set", "autostart": true, "config": { "logLevel": "warn" } } }
```

Правила записи:
* Ключи, которых нет в `manifest.properties`, отклоняются с `code: 400`.
* Тип и диапазон проверяются по `type`, `values`, `min`, `max`.
* Размер файла конфига ограничен 127 байтами, пока не расширен буфер чтения на устройстве. Это правило нужно согласовать до реализации `set`.
* Изменения применяются при следующем `start`/`restart` апплета.

---

### 3.5. Консоль оператора — `cmd` ✅

Строка команд из `uart` (тот же разбор), выполняется апплетом `rpc`. Ответ — текст консоли.

```json
{ "method": "cmd", "params": { "line": "APPS" } }
```

Ответ (`data.text` содержит текст, который вернула бы консоль):

```json
{ "id": "42", "code": 0, "message": "ok", "data": { "text": "!OK http=running,store=running,...\n" } }
```

* Разрешены: `PING`, `LS <flash|sd> [dir]`, `APPS`, `START <name>`, `STOP <name>`, `BOOT [normal|safe]`. Префикс `!` необязателен. Регистр важен: `ping` даёт `!ERR unknown command`.
* Отклоняются с текстом `!ERR command not allowed over RPC`: `PUT`, `D`, `END`, `ABORT`, `RM`, `REBOOT` (перезагрузка — метод `reboot`).
* `STOP rpc|iot|coap|mqtt` отклоняется с текстом `... is stopped with the applet RPC, not from the console`. Для `coap`/`mqtt` используйте `applet` `stop`.
* Текст ответа обрезается до 255 байт.
* Ошибки RPC: `400 missing line` (нет или пустой `line`, длиннее 300 байт), `503 rpc applet is not running` (апплет `rpc` не запущен).

---

### 3.6. Установка и обновление апплетов (OTA) 🟡

#### 3.6.1. Что уже работает

Апплет — это файл `apps/<name>.app` (образ) и `apps/<name>.json` (манифест) во внешней флеш-памяти `/flash/`. Обновить апплет можно тремя способами:

| Способ | Транспорт | Аутентификация | Статус |
| --- | --- | --- | --- |
| HTTP `PUT /flash/apps/<name>.app` | `store.app` (HTTP на `:80`, сеть) | заголовок `X-Upload-Token` (токен из `config.upload_token`) | ✅ |
| `!PUT flash apps/<name>.app <size> <crc32>` + `!D` + `!END` | USART2 или SWD-мост | нет (физический доступ) | ✅ |
| RPC `applet` `install-*` (чанки) | платформа → устройство | токен устройства (MQTT/CoAP) | ✅ |

Правила, которые уже соблюдаются:
* Запись атомарная: файл появляется под итоговым именем только после успешного окончания загрузки.
* Запись файлов (PUT и `!PUT`) не меняет `autostart.txt`. Команды `start` и `stop` записывают его при каждом вызове (`save_autostart`), как и сейчас.
* Для нового образа нужен `applet` `restart` (или `stop` + `start`): образ читается с флеша при загрузке апплета, а не при каждом вызове.
* Запись не проверяет состояние апплета. Файл запущенного апплета можно перезаписать, но новый образ вступит в силу только после `stop` и `start`. Установка по RPC (раздел 3.6.3) требует остановленный апплет.

#### 3.6.2. Что не реализовано

* Установка по URL (вариант A из черновика ниже): устройство не тянет файлы само. Выбран вариант B.
* Проверка заголовка образа (`abi`, имя) при установке. Установка проверяет размер и CRC-32, но не содержимое образа.
* Обработка OTA-топиков `v1/me/o/ver`, `v1/me/o/q`, `v1/me/o/upd`, `v1/me/o/can`, `v1/me/o/p`. Константы объявлены в `src-rtos/iot/iot_topics.h`, но обработчика нет. Устройство не подписано на них.
* Обновление прошивки (`fw_version`) через платформу. Поле `auto_ota` в карточке устройства на устройстве не используется.

#### 3.6.3. Контракт установки (реализован: вариант B, чанки через RPC)

Цель: платформа ставит или обновляет апплет без доступа к USART2 и без HTTP-сервера на устройстве.

Установка работает через `rpc.app` (раздел 3.5): `iot` принимает RPC `applet` `install-*` и передаёт строки в файловый протокол консоли (`!PUT`, `!D`, `!END`, `!ABORT`). Поэтому CRC-проверки, порядок чанков и атомарная запись те же, что у `!PUT` из консоли. Нужен запущенный `rpc.app`, иначе `503`.

Общие правила:
* Цель — `apps/<name>.app` или `apps/<name>.json` на `/flash/`. Другие пути устройство не принимает.
* Запрос выполняется только если апплет не запущен. Иначе `409 stop applet before install`. Для `iot` установка всегда отклоняется (`409 cannot install iot over RPC`).
* Запись идёт во временный файл LittleFS. Файл появляется под итоговым именем только после `install-end` с верными размером и CRC-32 (`lfs_rename`). При ошибке или `install-abort` старый файл не тронут и новый под итоговым именем не появляется.
* Если платформа молчит дольше 30 секунд во время установки, устройство само прерывает её (как `!ABORT`).
* Сама установка не меняет `autostart.txt`. Автозапуск задаётся командами `start` и `stop` или `applet-config` `set` с `autostart` (⏳).
* Память: установка пишет поток чанков по 192 байта, образ в RAM не держится. Но после `install-end` апплет нужно запускать через `start`, и для него нужен непрерывный кусок кучи апплетов. После многих загрузок куча фрагментируется и `start` может ответить `!ERR out of memory` (см. README, раздел про память). Лечится перезагрузкой.

**Вариант A (не выбран) — устройство тянет файл по HTTPS URL.** Черновик для сравнения, не реализован.

```json
{ "method": "applet", "params": {
    "action": "install", "name": "site",
    "url": "https://cdn.example.com/apps/site-1.0.1.app",
    "sha256": "9f2c…(64 hex)",
    "size": 4305,
    "manifestUrl": "https://cdn.example.com/apps/site-1.0.1.json",
    "manifestSha256": "…(64 hex)"
} }
```

Ответ: `code: 202`, `message: "accepted"`, `data: { "job": "install-site-1" }`. Статус: `applet` `install-status` с `job`.

Требует на устройстве клиент HTTP/HTTPS (TLS есть в `kernel.crypto`, клиента HTTP — нет) и DNS. Самый быстрый путь для больших файлов, но самый объёмный по коду.

**Вариант B (реализован) — платформа передаёт файл чанками через RPC.**

Протокол повторяет `!PUT` / `!D` / `!END` из консоли, только в виде RPC-вызовов. Запросы идут в `iot`, ответ — в виде `code` и `data.text` с ответом консоли (`!OK …`):

```json
{ "method": "applet", "params": { "action": "install-begin", "name": "coap", "file": "json", "size": 192, "crc32": "77702bc2" } }
{ "method": "applet", "params": { "action": "install-chunk", "seq": 0, "crc32": "5e6f7a8b", "data": "<base64, ≤ 192 байт сырых данных>" } }
{ "method": "applet", "params": { "action": "install-end" } }
{ "method": "applet", "params": { "action": "install-abort" } }
```

Поля:
* `install-begin`: `name` (строчные латинские буквы, цифры, `_`, `-`, до 15 символов), `file` (`app` или `json`), `size` (1…65536, десятичное), `crc32` (CRC-32 всего файла, 8 hex-символов).
* `install-chunk`: `seq` (0, 1, 2, …), `crc32` (CRC-32 сырых байт чанка, hex), `data` (base64, до 256 символов ≈ 192 байта).

* Один чанк — 192 байта сырых данных (256 символов base64). Для образа `iot.app` (18888 байт) нужно 99 вызовов. Задержка одного чанка на устройстве — 170–300 ms (замер на плате), `install-end` для 192 байт — около 0.8 s (запись во флеш).
* Чанки принимаются строго по порядку `seq` (0, 1, 2, …). Повтор уже принятого `seq` даёт `409 unexpected sequence` и не сбрасывает передачу: `install-end` после него проходит (проверено на плате). Значит, `409` при повторе не портит установку, и платформа может его игнорировать.
* `install-end` проверяет размер и CRC-32 всего файла. Несовпадение → `422 file crc mismatch`, старый файл не тронут (проверено на плате).
* Работает поверх того транспорта, по которому идёт RPC (MQTT или CoAP). Не требует HTTP-клиента.
* Одновременно идёт одна установка. Новая `install-begin` прерывает предыдущую незавершённую.
* Установка не работает, если `rpc.app` не запущен (`503`).

Рекомендация была: вариант B. Выбран он, потому что использует проверенный протокол `UartLoader`, не требует нового сетевого клиента и идёт по тому же каналу, по которому платформа управляет устройством.

#### 3.6.4. Статусы и ошибки установки

| Код | `message` | Значение |
| --- | --- | --- |
| `0` | `ok` | Шаг принят. В `data.text` ответ консоли: `!OK READY`, `!OK <seq>`, `!OK STORED <байт>`, `!OK ABORTED` |
| `400` | `invalid applet name` / `file must be app or json` / `bad size` / `bad crc32` / `bad seq` / `bad data` | Неверные параметры |
| `409` | `stop applet before install` | Апплет запущен |
| `409` | `cannot install iot over RPC` | Защита: `iot` не заменяется по RPC |
| `409` | `unexpected sequence` | Чанк не в порядке `seq` (в том числе повтор) |
| `409` | `no active transfer` | `install-chunk` или `install-end` без `install-begin` |
| `409` | `transfer line not allowed` | Строка отклонена фильтром rpc.app (например, путь не в `apps/`, или апплет запущен) |
| `422` | `file crc mismatch` / `size mismatch` / `chunk crc mismatch` | Данные не совпадают с CRC или размером. Старый файл не тронут |
| `500` | `write_begin failed` / `write_end failed` / `write_chunk failed` | Ошибка записи во флеш-память |
| `503` | `rpc applet is not running` | Нужен запущенный `rpc.app` |

Ошибки в сообщении приходят из консоли (`!ERR …`), поэтому `message` совпадает с причиной из `!ERR`.

#### 3.6.5. Жизненный цикл обновления (целевой)

```mermaid
sequenceDiagram
    participant UI as Applets (платформа)
    participant P as Платформа
    participant D as Устройство
    UI->>P: Обновить site до 1.0.1
    P->>D: applet stop site
    D-->>P: ok
    P->>D: applet install-begin (name, file, size, crc32)
    D-->>P: ok (!OK READY)
    loop каждые 192 байта
        P->>D: applet install-chunk (seq, crc32, data)
        D-->>P: ok
    end
    P->>D: applet install-end
    D-->>P: ok (!OK STORED n)
    P->>D: applet start site
    D-->>P: ok (running)
    P-->>UI: Версия 1.0.1, running
```

---

## 4. Требования к UI (`iot-platform`)

1. **Вкладка `Applets`** на странице устройства (видна при `"applets" in reported.features`):
   * Заголовок: сводка `Running: N / Total`, `Applets RAM: X KB` (сумма `ram` по всем запущенным).
   * Таблица / карточки апплетов: `name`, `version` (из `manifest.version`), badge `state` (`running` / `stopped` / `failed`), `ram`, `refs`, кнопки `Start` / `Stop` / `Restart` / `Details`.
   * Кнопка `Stop` отключена для `iot` (защита от потери связи) и для апплетов с `refs > 0` (tooltip: *"Used by N running applet(s)"*).
   * Кнопка **Install / Update** (устройство ✅, кнопка на платформе ⏳): загрузка пары `.app` + `.json` с компьютера пользователя или выбор версии из каталога платформы. Для запущенного апплета платформа сначала предлагает `Stop`, затем выполняет установку и `Start`.
   * Кнопка **Remove** доступна только для остановленных апплетов (`remove` требует `state != running`).
2. **Панель деталей апплета (Drawer / Modal)** по клику на апплет:
   * Вызывает `applet(action="info", name)`.
   * Отображает `title`, `version`, `description`, `exports`, `deps` (кликабельные бейджи).
   * Если `manifest.properties.length > 0` — рендерит форму по типам (`boolean` → Switch, `enum` → Select, `number` → NumberInput, `string` → TextInput) со значениями из `config ?? default` и кнопкой **Save** (отправляет `applet-config` `set`, ⏳).
   * Вкладка **Console** (✅): поле ввода строки и вывод `cmd` с `data.text`. Команды `PUT`, `REBOOT` и прочие запрещённые не предлагаются в подсказках.
3. **Синхронизация состояния:**
   * После успешного `start`/`stop`/`restart` обновлять таблицу из ответа RPC и/или `reported.apps`.
   * При статусе устройства `offline` — показывать последнее известное состояние из `reported.apps` в режиме read-only. Установка и запуск в этом режиме недоступны.
   * Во время установки (вариант B) показывать прогресс `seq / total` и блокировать другие действия над апплетом.
4. **Версии.** Если платформа хранит каталог версий апплетов, UI подсвечивает `Update available` при `manifest.version` ниже версии в каталоге.

---

## 5. План внедрения (фазы)

* **Фаза 1 (MVP — в прошивке `hello-stm32f4`):**
  * `reported.features: ["applets"]`
  * RPC `applet(list | info | status | start | stop | restart | remove)`
  * Манифесты `/flash/apps/<name>.json`, конфиг `/flash/cfg/<name>.json` (читается, не пишется)
  * RPC `cmd` — консоль оператора (`rpc.app`)
  * Выбор транспорта `iot` (`coap` или `mqtt`) во время работы
* **Фаза 2 (расширение):**
  * `applet-config` `get` и `set` для произвольных апплетов (раздел 3.4)
  * Установка и обновление апплетов чанками через RPC (вариант B, раздел 3.6.3): в прошивке ✅, нужна кнопка на стороне платформы
  * Вкладка Applets на платформе: Install / Update, Remove, редактирование конфига, версии (⏳)
* **Фаза 3 (по необходимости):**
  * Обработка OTA-топиков `v1/me/o/*` и обновление прошивки (`fw_version`, `auto_ota`)
  * Подписи образов и проверка заголовка образа при установке (сейчас проверяется только размер и CRC-32)
