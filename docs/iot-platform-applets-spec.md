# ТЗ: Applets на STM32F4 ↔ Cogitor IoT Platform

Версия: v1.1 · Прошивка: `hello-stm32f4` (STM32F407VET6)

Базовый контракт платформы — тот же, что у
[`embed-framework` / `iot-platform-embed-applets-spec.md`](../../embed-framework/docs/iot-platform-embed-applets-spec.md)
(v3.4). UI вкладки Applets (List / Console / Install / Details) **один**.
Этот документ фиксирует только отличия STM32 и то, что платформа должна
учитывать для семейства без объекта `transport`… нет: STM32 **публикует**
`transport`, как embed. Семейство определяется по железу/модели, а не по
скрытию вкладок.

---

## 1. Главное отличие: `kind = external`

На STM32 апплеты — ELF-образы в LittleFS `/flash/apps/<name>.app` (+
`<name>.json`). Они **не** вшиты в прошивку ядра.

| Поле | STM32 |
|---|---|
| `kind` | всегда `"external"` |
| `role` | `core` = `iot`; `transport` = `mqtt`/`coap`; остальное `normal` |
| Install / Update | RPC `applet` `install-*` (чанки) → файл на `/flash` |
| `update` action | `501 not implemented` (используйте `install-*`) |
| `create` | `501 not implemented` |
| `destroy` / `remove` | удаляет `.app` (+ `.json`); только если `stopped` |
| Desired `apps` | **не применяется** (локальный autostart.txt) |

Список апплетов в образе поставки: `uart`, `http`, `store`, `site`, `iot`,
`coap`, `mqtt`, `rpc`. Отдельных `led` / `garland` / `lua` нет.

---

## 2. Reported-атрибуты

```json
{
  "features": ["applets", "rpc", "uart"],
  "transport": {
    "active": "coap",
    "available": ["mqtt", "coap"]
  },
  "apps": {
    "iot": "running",
    "coap": "running",
    "mqtt": "stopped",
    "http": "running",
    "site": "running",
    "store": "stopped",
    "uart": "running",
    "rpc": "running"
  }
}
```

* Транспорты **не** дублируются в `features` — только в `transport.available`.
* `features` содержит `rpc` / `uart`, когда соответствующие апплеты установлены
  (на этой прошивке — всегда в поставке).

---

## 3. RPC `applet` — поведение STM32

Совпадает с embed-спекой по именам action и кодам ошибок, с нюансами:

### 3.1. `list` / `info` / `status`

* `list` отдаёт `kind`, `role`, `version`, `dependsOn` / `softDepends`.
* `iot.softDepends` = `["mqtt","coap"]`; `site`/`store`.`dependsOn` = `"http"`.
* `status` дополнительно включает `transport` (active/available).

### 3.2. Lifecycle

| Action | STM32 |
|---|---|
| `start` / `stop` / `restart` | Normal external; пишет `apps/autostart.txt` |
| `mqtt` / `coap` start/stop/restart | `409 use transport.set` |
| `iot` stop/restart/remove | `409 always on` |
| `remove` / `destroy` | удаляет файл(ы) с `/flash/apps/` |
| `update` / `create` | `501 not implemented` |

### 3.3. `transport.set`

```json
{ "method": "applet", "params": { "action": "transport.set", "transport": "mqtt" } }
```

* Уже активный → `0 ok` без переключения.
* Иначе → `0 scheduled`, через ~400 мс hot-switch (unload старого + load нового).
* **Без reboot** (в отличие от embed, где reboot нужен, чтобы выгрузить libcoap).
* После переключения обновляются `reported.transport.active` и `apps`.

### 3.4. `config-get` / `config-set`

Только `iot` имеет `manifest.properties` (`logsEnabled`, `logLevel`).

```json
{ "action": "config-get", "name": "iot" }
{ "action": "config-set", "name": "iot", "config": { "logLevel": "warn" } }
```

Неизвестные ключи (в т.ч. embed-only `metricsEnabled` / `otaEnabled` / …) →
`400 unknown property`. Метод `applet-config` убран из каталога.

### 3.5. `install-*`

Как в embed §5.9 / прежнем STM32-контракте: `file=app|json`, чанки ≤192 B,
нужен running `rpc`. Цель — `/flash/apps/<name>.{app,json}`. Нельзя ставить
`iot` по RPC. Установка **не** меняет autostart (нужен отдельный `start`).

---

## 4. Консоль `cmd` / UART

Как в embed §6–7: регистронезависимое командное слово; `cmd` режет
`REBOOT` / streaming; ответ в `data.text`.

* `!STOP coap|mqtt` → ошибка с текстом `use transport.set`.
* `!STOP rpc|iot` → ошибка «через applet RPC».
* Safe mode (`!BOOT`): загружаются `uart`, `http`, `store`, `iot`
  (`autostart.txt` игнорируется). `iot` поднимает транспорт сам.

---

## 5. UI платформы

Без ветвления по семейству. Capability-based:

* Switch transport при наличии `transport.available`.
* Remove / Install — для `kind=external` (у STM32 все такие).
* Stop/Restart disabled для `role=core` и transport / `refs>0`.
* Форма конфига только из `info.manifest.properties` → `config-set`.

---

## 6. Приёмка (STM32)

1. `features` = `applets`, `rpc`, `uart`; транспорты только в `transport{}`.
2. Все апплеты в `list` имеют `kind: external` и корректный `role`.
3. `stop mqtt|coap` → `409 use transport.set`; `transport.set` → hot-switch.
4. Desired `apps` не поднимает апплеты после reboot.
5. `config-set` для `iot` пишет `/flash/cfg/iot.json`; чужие ключи → 400.
6. `install-*` обновляет `.app`/`.json`; `update` → 501.
7. Safe mode держит `iot` online.
