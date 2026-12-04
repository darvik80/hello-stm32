# ТЗ: Интеграция управления апплетами в Cogitor IoT Platform

## 1. Цель

Добавить в **Cogitor IoT Platform** вкладку **Applets** на странице устройства, которая автоматически отображается для устройств с поддержкой динамических апплетов и позволяет:
* просматривать установленные/запущенные апплеты, их статус, потребление RAM и граф зависимостей;
* запускать, останавливать, перезапускать и удалять апплеты;
* просматривать метаданные апплета (описание, версия, экспорты, зависимости) и редактировать его `properties` через автогенерируемую форму.

---

## 2. Обнаружение поддержки (Feature Detection)

Устройство публикует read-only reported-атрибут `features`:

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

Все операции выполняются через стандартный механизм RPC (`POST /v1/r/cmd` / `invoke_rpc`).

### 3.1. Список апплетов — `applet` (`action: "list"`)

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
    { "name": "iot",   "state": "running", "ram": 13028, "refs": 0 },
    { "name": "coap",  "state": "running", "ram": 10468, "refs": 0 }
  ]
}
```

| Поле | Тип | Описание |
| --- | --- | --- |
| `name` | `string` | Имя апплета (`[a-z0-9_-]{1,15}`) |
| `state` | `enum` | `"running" \| "stopped" \| "failed" \| "missing"` |
| `ram` | `number` | Выделенная SRAM в байтах (`0`, если остановлен) |
| `refs` | `number` | Количество других запущенных апплетов, зависящих от данного (`refs > 0` → кнопка **Stop** заблокирована с подсказкой) |

### 3.2. Метаданные и конфиг апплета — `applet` (`action: "info"`)

Устройство читает манифест `/flash/apps/<name>.json` и текущий конфиг `/flash/cfg/<name>.json` с флеш-памяти (0 байт в SRAM).

**Запрос:**
```json
{ "method": "applet", "params": { "action": "info", "name": "iot" } }
```

**Ответ (`data`):**
```json
{
  "name": "iot",
  "state": "running",
  "ram": 13028,
  "refs": 0,
  "manifest": {
    "name": "iot",
    "title": "Cogitor IoT Client",
    "version": "1.0.0",
    "description": "Telemetry, NTP, logs, attributes and RPC over CoAPS or MQTT",
    "exports": [],
    "deps": ["coap"],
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

#### Схема `manifest.properties[]`

| Поле | Тип | Обязательно | Описание |
| --- | --- | --- | --- |
| `key` | `string` | да | Ключ свойства в JSON-конфиге |
| `type` | `enum` | да | `"boolean" \| "number" \| "string" \| "enum"` |
| `label` | `string` | да | Подпись поля в UI |
| `default` | `any` | нет | Значение по умолчанию |
| `values` | `string[]` | для `enum` | Список допустимых значений |
| `min` / `max` | `number` | нет | Границы для `number` |

### 3.3. Управление жизненным циклом — `applet` (`start` / `stop` / `restart` / `remove`)

**Запрос:**
```json
{ "method": "applet", "params": { "action": "start|stop|restart|remove", "name": "site" } }
```

* `start` — загружает апплет и его зависимости из `/flash/apps/`, обновляет `autostart.txt` и `reported.apps`.
* `stop` — останавливает и выгружает апплет из RAM. Возвращает `code: 409`, если `refs > 0` или `name == "iot"`.
* `restart` — `stop` + `start`.
* `stop` / `restart` для `coap` и `mqtt` — транспорт, по которому идёт сам RPC, поэтому ответ приходит сразу с `message: "scheduled"`, а выгрузка выполняется через ~400 мс. Если остановлен активный транспорт, `iot` переключается на второй (`coap` ↔ `mqtt`) и переподключается. Устройство на время переключения может показываться `offline`. Подробности: [README, «Транспорт IoT»](../README.md#транспорт-iot-выбор-во-время-работы).
* `remove` — удаляет `/flash/apps/<name>.app` (требует `state != "running"`).

### 3.4. Конфигурация апплета — `applet-config`

**Чтение:**
```json
{ "method": "applet-config", "params": { "name": "iot", "action": "get" } }
```

**Запись (фаза 2):**
```json
{ "method": "applet-config", "params": { "name": "iot", "action": "set", "autostart": true, "config": { "logLevel": "warn" } } }
```

---

### 3.5. Консоль оператора — `cmd`

Строка команд из `uart` (тот же разбор), выполняется апплетом `rpc`. Ответ — текст консоли.

```json
{ "method": "cmd", "params": { "line": "APPS" } }
```

Ответ (`data.text` содержит текст, который вернула бы консоль):

```json
{ "id": "42", "code": 0, "message": "ok", "data": { "text": "!OK http=running,store=running,...\n" } }
```

* Разрешены: `PING`, `LS <flash|sd> [dir]`, `APPS`, `START <name>`, `STOP <name>`, `BOOT [normal|safe]`. Префикс `!` необязателен.
* Отклоняются с текстом `!ERR command not allowed over RPC`: `PUT`, `D`, `END`, `ABORT`, `RM`, `REBOOT` (перезагрузка — метод `reboot`).
* `STOP rpc|iot|coap|mqtt` отклоняется с текстом `... is stopped with the applet RPC, not from the console`. Для `coap`/`mqtt` используйте `applet` `stop`.
* Текст ответа обрезается до 255 байт.
* Ошибки RPC: `400 missing line` (нет или пустой `line`, длиннее 300 байт), `503 rpc applet is not running` (апплет `rpc` не запущен).

---

## 4. Требования к UI (`iot-platform`)

1. **Вкладка `Applets`** на странице устройства (видна при `"applets" in reported.features`):
   * Заголовок: сводка `Running: N / Total`, `Applets RAM: X KB` (сумма `ram` по всем запущенным).
   * Таблица / карточки апплетов: `name`, badge `state` (`running` / `stopped` / `failed`), `ram`, `refs`, кнопки `Start` / `Stop` / `Restart` / `Details`.
   * Кнопка `Stop` отключена для `iot` (защита от потери связи) и для апплетов с `refs > 0` (tooltip: *"Used by N running applet(s)"*).
2. **Панель деталей апплета (Drawer / Modal)** по клику на апплет:
   * Вызывает `applet(action="info", name)`.
   * Отображает `title`, `version`, `description`, `exports`, `deps` (кликабельные бейджи).
   * Если `manifest.properties.length > 0` — рендерит форму по типам (`boolean` → Switch, `enum` → Select, `number` → NumberInput, `string` → TextInput) со значениями из `config ?? default` и кнопкой **Save**.
3. **Синхронизация состояния:**
   * После успешного `start`/`stop`/`restart` обновлять таблицу из ответа RPC и/или `reported.apps`.
   * При статусе устройства `offline` — показывать последнее известное состояние из `reported.apps` в режиме read-only.

---

## 5. План внедрения (фазы)

* **Фаза 1 (MVP — уже поддержано в прошивке `hello-stm32f4`):**
  * `reported.features: ["applets"]`
  * RPC `applet(list | info | start | stop | restart | remove)`
  * Манифесты `/flash/apps/<name>.json` + конфиг `/flash/cfg/iot.json`
* **Фаза 2 (расширение):**
  * Персистентный `applet-config(set)` для произвольных апплетов
  * OTA-установка `.app` + `.json` с платформы: `applet(action="install", name, url, sha256)`
