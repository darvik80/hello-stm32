/**
 * @file iot_applet.cpp
 * @brief ABI 4 Cogitor IoT v1 client applet.
 *
 * Pure event-driven IoT client running on the microkernel EventLoop (no OS thread).
 * Dynamically binds to `coap.v1` or `mqtt.v1` according to `kernel.config->iot_transport()`,
 * using `kernel.crypto->sha256` for DTLS PSK derivation, `kernel.sys->metrics` for
 * telemetry, `kernel.log->set_sink` for log upload, and `kernel.applet` for remote
 * applet lifecycle management (`app` RPC + desired `apps` attributes).
 */

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "coap/coap_api.h"
#include "etl/string_view.h"
#include "kernel/kernel_api.h"
#include "mqtt/mqtt_api.h"

namespace {

constexpr uint32_t kReconnectMs      = 5000u;
constexpr uint32_t kTelemetryMs      = 10000u;
constexpr uint32_t kLogFlushMs       = 3000u;
constexpr uint32_t kNtpResyncMs      = 3600000u;
constexpr uint8_t  kLogRingCap       = 6u;
constexpr size_t   kLogEntryMax      = 112u;

const KernelApi* g_k    = nullptr;
const CoapApiV1* g_coap = nullptr;
const MqttApiV1* g_mqtt = nullptr;

//--- Zero-libc formatting & minimal JSON helpers ---

struct StrBuf {
    char*  data;
    size_t cap;
    size_t len = 0;

    void put(char c) noexcept
    {
        if (len + 1 < cap) { data[len++] = c; data[len] = '\0'; }
    }
    void puts(const char* s) noexcept
    {
        if (!s) return;
        while (*s && len + 1 < cap) { data[len++] = *s++; }
        if (cap > 0) data[len] = '\0';
    }
    void put_sv(etl::string_view sv) noexcept
    {
        for (size_t i = 0; i < sv.size() && len + 1 < cap; ++i) data[len++] = sv[i];
        if (cap > 0) data[len] = '\0';
    }
    void put_u64(uint64_t v) noexcept
    {
        char tmp[24];
        size_t n = 0;
        do {
            tmp[n++] = static_cast<char>('0' + (v % 10u));
            v /= 10u;
        } while (v > 0);
        while (n > 0) put(tmp[--n]);
    }
    void put_i64(int64_t v) noexcept
    {
        if (v < 0) {
            put('-');
            put_u64(static_cast<uint64_t>(-(v + 1)) + 1u);
        } else {
            put_u64(static_cast<uint64_t>(v));
        }
    }
    void put_json_str(const char* s) noexcept
    {
        put('"');
        if (s) {
            for (; *s; ++s) {
                const unsigned char c = static_cast<unsigned char>(*s);
                if (c == '"' || c == '\\') { put('\\'); put(static_cast<char>(c)); }
                else if (c == '\n') { puts("\\n"); }
                else if (c == '\r') { puts("\\r"); }
                else if (c == '\t') { puts("\\t"); }
                else if (c >= 0x20u && c < 0x7Fu) { put(static_cast<char>(c)); }
            }
        }
        put('"');
    }
    void put_json_sv(etl::string_view sv) noexcept
    {
        put('"');
        for (size_t i = 0; i < sv.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(sv[i]);
            if (c == '"' || c == '\\') { put('\\'); put(static_cast<char>(c)); }
            else if (c == '\n') { puts("\\n"); }
            else if (c == '\r') { puts("\\r"); }
            else if (c == '\t') { puts("\\t"); }
            else if (c >= 0x20u && c < 0x7Fu) { put(static_cast<char>(c)); }
        }
        put('"');
    }
};

bool is_ws(char c) noexcept { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

size_t skip_ws(etl::string_view s, size_t i) noexcept
{
    while (i < s.size() && is_ws(s[i])) ++i;
    return i;
}

/// Skip one JSON value starting at index i; returns index right after the value, or s.size()+1 on error.
size_t skip_json_value(etl::string_view s, size_t i) noexcept
{
    i = skip_ws(s, i);
    if (i >= s.size()) return s.size() + 1;
    const char c = s[i];
    if (c == '"') {
        ++i;
        while (i < s.size()) {
            if (s[i] == '\\') { i += 2; continue; }
            if (s[i] == '"') return i + 1;
            ++i;
        }
        return s.size() + 1;
    }
    if (c == '{' || c == '[') {
        const char open = c;
        const char close = (c == '{') ? '}' : ']';
        int depth = 1;
        ++i;
        while (i < s.size() && depth > 0) {
            if (s[i] == '"') {
                i = skip_json_value(s, i);
                if (i > s.size()) return i;
                continue;
            }
            if (s[i] == open) ++depth;
            else if (s[i] == close) --depth;
            ++i;
        }
        return depth == 0 ? i : s.size() + 1;
    }
    // Number, boolean, null.
    while (i < s.size() && !is_ws(s[i]) && s[i] != ',' && s[i] != '}' && s[i] != ']') ++i;
    return i;
}

/// Find top-level key in a JSON object; sets out_raw to the exact raw value slice.
bool json_find_raw(etl::string_view json, etl::string_view key, etl::string_view& out_raw) noexcept
{
    size_t i = skip_ws(json, 0);
    if (i >= json.size() || json[i] != '{') return false;
    ++i;
    while (i < json.size()) {
        i = skip_ws(json, i);
        if (i >= json.size() || json[i] == '}') return false;
        if (json[i] == ',') { ++i; continue; }
        if (json[i] != '"') return false;
        const size_t kstart = i + 1;
        const size_t kend = skip_json_value(json, i);
        if (kend > json.size() || kend < kstart + 1) return false;
        const etl::string_view k(json.data() + kstart, (kend - 1) - kstart);
        i = skip_ws(json, kend);
        if (i >= json.size() || json[i] != ':') return false;
        const size_t vstart = skip_ws(json, i + 1);
        const size_t vend = skip_json_value(json, vstart);
        if (vend > json.size()) return false;
        if (k == key) {
            out_raw = etl::string_view(json.data() + vstart, vend - vstart);
            return true;
        }
        i = vend;
    }
    return false;
}

bool json_get_string(etl::string_view json, etl::string_view key, etl::string_view& out) noexcept
{
    etl::string_view raw;
    if (!json_find_raw(json, key, raw) || raw.size() < 2 || raw.front() != '"' || raw.back() != '"')
        return false;
    out = etl::string_view(raw.data() + 1, raw.size() - 2);
    return true;
}

bool json_get_int(etl::string_view json, etl::string_view key, int64_t& out) noexcept
{
    etl::string_view raw;
    if (!json_find_raw(json, key, raw) || raw.empty()) return false;
    size_t i = 0;
    bool neg = false;
    if (raw[0] == '-') { neg = true; i = 1; }
    if (i >= raw.size() || raw[i] < '0' || raw[i] > '9') return false;
    int64_t v = 0;
    while (i < raw.size() && raw[i] >= '0' && raw[i] <= '9') {
        v = v * 10 + (raw[i++] - '0');
    }
    out = neg ? -v : v;
    return true;
}

bool json_get_bool(etl::string_view json, etl::string_view key, bool& out) noexcept
{
    etl::string_view raw;
    if (!json_find_raw(json, key, raw)) return false;
    if (raw == "true")  { out = true;  return true; }
    if (raw == "false") { out = false; return true; }
    return false;
}

const char* state_str(KernelAppletState s) noexcept
{
    switch (s) {
    case KERNEL_APP_RUNNING: return "running";
    case KERNEL_APP_STOPPED: return "stopped";
    case KERNEL_APP_FAILED:  return "failed";
    default:                 return "absent";
    }
}

const char* log_level_name(KernelLogLevel lv) noexcept
{
    switch (lv) {
    case KERNEL_LOG_DEBUG: return "debug";
    case KERNEL_LOG_INFO:  return "info";
    case KERNEL_LOG_WARN:  return "warn";
    case KERNEL_LOG_ERROR: return "error";
    default:               return "info";
    }
}

bool parse_log_level(etl::string_view sv, KernelLogLevel& out) noexcept
{
    if (sv == "debug") { out = KERNEL_LOG_DEBUG; return true; }
    if (sv == "info")  { out = KERNEL_LOG_INFO;  return true; }
    if (sv == "warn")  { out = KERNEL_LOG_WARN;  return true; }
    if (sv == "error") { out = KERNEL_LOG_ERROR; return true; }
    return false;
}

bool valid_applet_name(etl::string_view s) noexcept
{
    if (s.empty() || s.size() >= 16) return false;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok) return false;
    }
    return true;
}

//--- IoT applet runtime state ---

struct LogEntry {
    uint32_t       ts_ms = 0;
    KernelLogLevel level = KERNEL_LOG_INFO;
    char           mod[12]{};
    char           msg[kLogEntryMax]{};
};

struct IotState {
    bool               use_coap        = true;
    bool               online          = false;
    bool               connecting      = false;
    bool               logs_enabled    = true;
    KernelLogLevel     log_level       = KERNEL_LOG_INFO;

    char               auth_query[120]{};   // "token=<access_token>"
    char               identity[96]{};      // "<product>.<device>"
    uint8_t            psk_hex[64]{};       // lowercase hex(SHA256(token))

    bool               ntp_synced      = false;
    int64_t            ntp_offset_ms   = 0;
    int64_t            ntp_t1_ms       = 0;
    uint32_t           ntp_last_ms     = 0;

    KernelEventSubId   net_up_lid      = 0;
    KernelTimerId      reconnect_tid   = 0;
    KernelTimerId      telemetry_tid   = 0;
    KernelTimerId      log_flush_tid   = 0;
    KernelTimerId      reboot_tid      = 0;

    LogEntry           log_ring[kLogRingCap]{};
    volatile uint32_t  log_head        = 0;
    volatile uint32_t  log_tail        = 0;
    bool               in_log_flush    = false;
};

IotState g_iot{};

uint32_t now_ms() noexcept
{
    return (g_k && g_k->sys && g_k->sys->now_ms) ? g_k->sys->now_ms() : 0u;
}

void log_msg(KernelLogLevel lv, const char* msg) noexcept
{
    if (g_k && g_k->log && g_k->log->write) g_k->log->write(lv, "iot", msg);
}

void format_apps_object(StrBuf& sb) noexcept
{
    sb.put('{');
    if (g_k && g_k->applet && g_k->applet->count && g_k->applet->info) {
        const uint32_t n = g_k->applet->count();
        bool first = true;
        for (uint32_t i = 0; i < n; ++i) {
            KernelAppletStatus st{};
            if (!g_k->applet->info(i, &st)) continue;
            if (!first) sb.put(',');
            first = false;
            sb.put_json_str(st.name);
            sb.put(':');
            sb.put_json_str(state_str(st.state));
        }
    }
    sb.put('}');
}

//--- Transport-agnostic publish helpers ---

bool iot_send(const char* coap_path, const char* mqtt_topic,
              const char* json, size_t len, bool confirmable = true) noexcept
{
    if (!g_iot.online) return false;
    const auto* bytes = reinterpret_cast<const uint8_t*>(json);
    if (g_iot.use_coap && g_coap && g_coap->connected()) {
        return g_coap->request(COAP_M_POST, confirmable ? 1 : 0,
                               coap_path, g_iot.auth_query, COAP_FMT_JSON,
                               bytes, static_cast<uint32_t>(len), nullptr, nullptr) != 0;
    }
    if (!g_iot.use_coap && g_mqtt && g_mqtt->connected()) {
        return g_mqtt->publish(mqtt_topic, bytes, static_cast<uint32_t>(len),
                               confirmable ? 1u : 0u, 0) != 0;
    }
    return false;
}

void publish_attributes(const char* json, size_t len) noexcept
{
    iot_send("/v1/a", "a", json, len, true);
}

void report_apps() noexcept
{
    char buf[200];
    StrBuf sb{buf, sizeof buf};
    sb.puts("{\"apps\":");
    format_apps_object(sb);
    sb.put('}');
    publish_attributes(sb.data, sb.len);
}

void report_log_config() noexcept
{
    char buf[96];
    StrBuf sb{buf, sizeof buf};
    sb.puts("{\"logsEnabled\":");
    sb.puts(g_iot.logs_enabled ? "true" : "false");
    sb.puts(",\"logLevel\":");
    sb.put_json_str(log_level_name(g_iot.log_level));
    sb.put('}');
    publish_attributes(sb.data, sb.len);
}

void publish_device_info() noexcept
{
    char buf[448];
    StrBuf sb{buf, sizeof buf};
    sb.puts("{\"appName\":\"hello-stm32f4\",\"chip\":\"STM32F407\","
            "\"model\":\"STM32F407VET6\",\"vendor\":\"cogitor\","
            "\"version\":\"0.2.0\",\"protocol\":\"iot/v1\","
            "\"features\":[\"applets\"],\"productId\":");
    sb.put_json_str(g_k->config->iot_product());
    sb.puts(",\"deviceId\":");
    sb.put_json_str(g_k->config->iot_device());
    sb.puts(",\"logsEnabled\":");
    sb.puts(g_iot.logs_enabled ? "true" : "false");
    sb.puts(",\"logLevel\":");
    sb.put_json_str(log_level_name(g_iot.log_level));
    sb.puts(",\"apps\":");
    format_apps_object(sb);
    sb.put('}');
    publish_attributes(sb.data, sb.len);
}

void publish_telemetry() noexcept
{
    if (!g_iot.online || !g_k || !g_k->sys || !g_k->sys->metrics) return;
    KernelMetrics m{};
    g_k->sys->metrics(&m);

    char buf[320];
    StrBuf sb{buf, sizeof buf};
    sb.puts("{\"uptimeSeconds\":");
    sb.put_u64(m.uptime_s);
    sb.puts(",\"cpuUsagePercent\":");
    sb.put_u64(m.cpu_permille / 10u);
    sb.put('.');
    sb.put_u64(m.cpu_permille % 10u);
    sb.puts(",\"freeHeap\":");
    sb.put_u64(m.free_ram_bytes);
    sb.puts(",\"minFreeHeap\":");
    sb.put_u64(m.min_free_ram_bytes);
    sb.puts(",\"totalDram\":");
    sb.put_u64(m.total_ram_bytes);
    sb.puts(",\"storageUsedBytes\":");
    sb.put_u64(m.flash_used_bytes);
    sb.puts(",\"storageTotalBytes\":");
    sb.put_u64(m.flash_total_bytes);
    sb.puts(",\"wifiConnected\":");
    const bool up = g_k->net && g_k->net->is_up && g_k->net->is_up();
    sb.puts(up ? "true" : "false");
    if (up && g_k->net->ip) {
        sb.puts(",\"wifiIp\":");
        sb.put_json_str(g_k->net->ip());
    }
    sb.put('}');

    iot_send("/v1/t", "t", sb.data, sb.len, false);
}

//--- Desired attributes handler ---

void apply_desired_apps(etl::string_view apps_obj) noexcept
{
    if (!g_k || !g_k->applet) return;
    size_t i = skip_ws(apps_obj, 0);
    if (i >= apps_obj.size() || apps_obj[i] != '{') return;
    ++i;
    bool changed = false;

    while (i < apps_obj.size()) {
        i = skip_ws(apps_obj, i);
        if (i >= apps_obj.size() || apps_obj[i] == '}') break;
        if (apps_obj[i] == ',') { ++i; continue; }
        if (apps_obj[i] != '"') break;
        const size_t kstart = i + 1;
        const size_t kend = skip_json_value(apps_obj, i);
        if (kend > apps_obj.size() || kend < kstart + 1) break;
        const etl::string_view name_sv(apps_obj.data() + kstart, (kend - 1) - kstart);
        i = skip_ws(apps_obj, kend);
        if (i >= apps_obj.size() || apps_obj[i] != ':') break;
        const size_t vstart = skip_ws(apps_obj, i + 1);
        const size_t vend = skip_json_value(apps_obj, vstart);
        if (vend > apps_obj.size()) break;
        const etl::string_view val_raw(apps_obj.data() + vstart, vend - vstart);
        i = vend;

        if (!valid_applet_name(name_sv) || val_raw.size() < 2 || val_raw.front() != '"') continue;
        const etl::string_view want(val_raw.data() + 1, val_raw.size() - 2);
        char name[16];
        std::memcpy(name, name_sv.data(), name_sv.size());
        name[name_sv.size()] = '\0';

        // Do not unload ourselves via desired attributes mid-callback.
        if (std::strcmp(name, "iot") == 0) continue;

        const bool running = g_k->applet->state(name) == KERNEL_APP_RUNNING;
        char err[48];
        if (want == "running" && !running) {
            if (g_k->applet->load(name, err, sizeof err)) changed = true;
        } else if (want == "stopped" && running) {
            if (g_k->applet->unload(name, err, sizeof err)) changed = true;
        }
    }

    if (changed) report_apps();
}

constexpr char kIotCfgPath[] = "cfg/iot.json";

void load_iot_cfg() noexcept
{
    if (!g_k || !g_k->fs || !g_k->fs->open_read || !g_k->fs->read_at || !g_k->fs->close_read) return;
    uint32_t sz = 0;
    if (!g_k->fs->open_read(KERNEL_VOL_FLASH, kIotCfgPath, &sz) || sz == 0 || sz >= 128u) {
        if (sz > 0) g_k->fs->close_read(KERNEL_VOL_FLASH);
        return;
    }
    char buf[128]{};
    const int n = g_k->fs->read_at(KERNEL_VOL_FLASH, 0, reinterpret_cast<uint8_t*>(buf), sz);
    g_k->fs->close_read(KERNEL_VOL_FLASH);
    if (n <= 0) return;

    const etl::string_view sv(buf, static_cast<size_t>(n));
    bool en = false;
    if (json_get_bool(sv, "logsEnabled", en)) g_iot.logs_enabled = en;
    etl::string_view lv_sv;
    KernelLogLevel lv = KERNEL_LOG_INFO;
    if (json_get_string(sv, "logLevel", lv_sv) && parse_log_level(lv_sv, lv)) {
        g_iot.log_level = lv;
        if (g_k->log && g_k->log->set_level) g_k->log->set_level(lv);
    }
}

void save_iot_cfg() noexcept
{
    if (!g_k || !g_k->fs || !g_k->fs->write_begin || !g_k->fs->write_chunk || !g_k->fs->write_end) return;
    char buf[96];
    StrBuf sb{buf, sizeof buf};
    sb.puts("{\"logsEnabled\":");
    sb.puts(g_iot.logs_enabled ? "true" : "false");
    sb.puts(",\"logLevel\":");
    sb.put_json_str(log_level_name(g_iot.log_level));
    sb.put('}');
    if (!g_k->fs->write_begin(KERNEL_VOL_FLASH, kIotCfgPath)) return;
    const int ok = g_k->fs->write_chunk(KERNEL_VOL_FLASH,
                                        reinterpret_cast<const uint8_t*>(sb.data),
                                        static_cast<uint32_t>(sb.len));
    if (ok) g_k->fs->write_end(KERNEL_VOL_FLASH);
    else if (g_k->fs->write_abort) g_k->fs->write_abort(KERNEL_VOL_FLASH);
}

void handle_desired_object(etl::string_view obj) noexcept
{
    bool log_changed = false;
    bool en = false;
    if (json_get_bool(obj, "logsEnabled", en) && en != g_iot.logs_enabled) {
        g_iot.logs_enabled = en;
        log_changed = true;
    }
    etl::string_view lv_sv;
    KernelLogLevel lv = KERNEL_LOG_INFO;
    if (json_get_string(obj, "logLevel", lv_sv) && parse_log_level(lv_sv, lv) && lv != g_iot.log_level) {
        g_iot.log_level = lv;
        if (g_k && g_k->log && g_k->log->set_level) g_k->log->set_level(lv);
        log_changed = true;
    }
    if (log_changed) {
        save_iot_cfg();
        report_log_config();
    }

    etl::string_view apps_raw;
    if (json_find_raw(obj, "apps", apps_raw)) {
        apply_desired_apps(apps_raw);
    }
}

void handle_attributes_payload(etl::string_view payload) noexcept
{
    etl::string_view desired;
    if (json_find_raw(payload, "desired", desired)) {
        handle_desired_object(desired);
    } else {
        handle_desired_object(payload);
    }
}

//--- RPC handler ---

void send_rpc_reply(etl::string_view req_id, int code, const char* msg,
                    etl::string_view data_json = {}) noexcept
{
    char buf[768];
    StrBuf sb{buf, sizeof buf};
    sb.put('{');
    if (g_iot.use_coap) {
        sb.puts("\"id\":\"");
        sb.put_sv(req_id);
        sb.puts("\",");
    }
    sb.puts("\"code\":");
    sb.put_i64(code);
    sb.puts(",\"message\":");
    sb.put_json_str(msg ? msg : "");
    if (!data_json.empty()) {
        sb.puts(",\"data\":");
        sb.put_sv(data_json);
    }
    sb.put('}');

    if (g_iot.use_coap) {
        iot_send("/v1/r/res", "", sb.data, sb.len, true);
    } else {
        char path[64];
        StrBuf pb{path, sizeof path};
        pb.puts("r/res/");
        pb.put_sv(req_id);
        iot_send("", pb.data, sb.data, sb.len, true);
    }
}

void on_reboot_timer(void*) noexcept
{
    g_iot.reboot_tid = 0;
    if (g_k && g_k->sys && g_k->sys->reboot) g_k->sys->reboot(50u);
}

void handle_rpc_request(etl::string_view req_id, etl::string_view payload) noexcept
{
    etl::string_view method;
    if (!json_get_string(payload, "method", method)) {
        send_rpc_reply(req_id, 400, "missing method");
        return;
    }

    etl::string_view params("{}");
    (void)json_find_raw(payload, "params", params);

    if (method == "rpc-list" || method == "rpc_list") {
        static const char kCatalog[] =
            "{\"methods\":["
            "{\"name\":\"reboot\",\"label\":\"Reboot\",\"params\":[{\"name\":\"delayMs\",\"type\":\"number\",\"default\":500}]},"
            "{\"name\":\"applet\",\"label\":\"Applets\",\"params\":[{\"name\":\"action\",\"type\":\"string\",\"default\":\"list\"},{\"name\":\"name\",\"type\":\"string\"}]},"
            "{\"name\":\"applet-config\",\"label\":\"Applet config\",\"params\":[{\"name\":\"name\",\"type\":\"string\"},{\"name\":\"autostart\",\"type\":\"boolean\"}]},"
            "{\"name\":\"led\",\"label\":\"Board LED\",\"params\":[{\"name\":\"on\",\"type\":\"boolean\"}]}"
            "]}";
        send_rpc_reply(req_id, 0, "ok", etl::string_view(kCatalog));
        return;
    }

    if (method == "reboot") {
        int64_t delay_ms = 500;
        (void)json_get_int(params, "delayMs", delay_ms);
        if (delay_ms < 50) delay_ms = 50;
        if (delay_ms > 30000) delay_ms = 30000;
        send_rpc_reply(req_id, 0, "rebooting");
        if (g_k && g_k->loop && g_k->loop->timer_add) {
            if (g_iot.reboot_tid > 0) g_k->loop->timer_cancel(g_iot.reboot_tid);
            g_iot.reboot_tid = g_k->loop->timer_add(static_cast<uint32_t>(delay_ms), 0, on_reboot_timer, nullptr);
        }
        return;
    }

    if (method == "led") {
        if (!g_k || !g_k->hw || !g_k->hw->led_set || !g_k->hw->led_get) {
            send_rpc_reply(req_id, 500, "hw unavailable");
            return;
        }
        bool on = false;
        if (json_get_bool(params, "on", on)) {
            g_k->hw->led_set(0, on ? 1 : 0);
        } else {
            g_k->hw->led_set(0, g_k->hw->led_get(0) ? 0 : 1);
        }
        const int cur = g_k->hw->led_get(0);
        send_rpc_reply(req_id, 0, "ok", cur ? etl::string_view("{\"led\":true}") : etl::string_view("{\"led\":false}"));
        return;
    }

    if (method == "applet" || method == "app") {
        etl::string_view action(method == "applet" ? "list" : "status");
        (void)json_get_string(params, "action", action);

        char data[420];
        StrBuf sb{data, sizeof data};
        if (action == "list") {
            sb.puts("{\"applets\":[");
            const uint32_t n = (g_k && g_k->applet && g_k->applet->count) ? g_k->applet->count() : 0u;
            bool first = true;
            for (uint32_t i = 0; i < n; ++i) {
                KernelAppletStatus st{};
                if (!g_k->applet->info(i, &st) || !st.name) continue;
                const char* s = "stopped";
                if (st.state == KERNEL_APP_RUNNING) s = "running";
                else if (st.state == KERNEL_APP_FAILED) s = "failed";
                else if (st.state == KERNEL_APP_MISSING) s = "missing";
                if (!first) sb.put(',');
                first = false;
                sb.puts("{\"name\":");
                sb.put_json_str(st.name);
                sb.puts(",\"state\":");
                sb.put_json_str(s);
                sb.puts(",\"ram\":");
                sb.put_u64(st.mem_bytes);
                sb.puts(",\"refs\":");
                sb.put_u64(st.refcount);
                sb.put('}');
            }
            sb.puts("]}");
            send_rpc_reply(req_id, 0, "ok", etl::string_view(sb.data, sb.len));
            return;
        }

        if (action == "status") {
            sb.puts("{\"apps\":");
            format_apps_object(sb);
            sb.put('}');
            send_rpc_reply(req_id, 0, "ok", etl::string_view(sb.data, sb.len));
            return;
        }

        if (action == "info") {
            etl::string_view name_sv;
            if (!json_get_string(params, "name", name_sv) || !valid_applet_name(name_sv)) {
                send_rpc_reply(req_id, 400, "invalid applet name");
                return;
            }
            char name[16];
            std::memcpy(name, name_sv.data(), name_sv.size());
            name[name_sv.size()] = '\0';

            char out[640];
            StrBuf ob{out, sizeof out};
            ob.puts("{\"name\":");
            ob.put_json_str(name);

            // Runtime state from ModuleLoader.
            const KernelAppletState st_e = g_k->applet->state(name);
            const char* st_s = (st_e == KERNEL_APP_RUNNING) ? "running" :
                               (st_e == KERNEL_APP_FAILED)  ? "failed"  :
                               (st_e == KERNEL_APP_MISSING) ? "missing" : "stopped";
            uint32_t ram = 0, refs = 0;
            const uint32_t cnt = g_k->applet->count ? g_k->applet->count() : 0u;
            for (uint32_t i = 0; i < cnt; ++i) {
                KernelAppletStatus info{};
                if (g_k->applet->info(i, &info) && info.name && std::strcmp(info.name, name) == 0) {
                    ram = info.mem_bytes;
                    refs = info.refcount;
                    break;
                }
            }
            ob.puts(",\"state\":");
            ob.put_json_str(st_s);
            ob.puts(",\"ram\":");
            ob.put_u64(ram);
            ob.puts(",\"refs\":");
            ob.put_u64(refs);

            // Read /flash/apps/<name>.json manifest if present.
            if (g_k->fs && g_k->fs->open_read && g_k->fs->read_at && g_k->fs->close_read) {
                char mpath[32];
                StrBuf mp{mpath, sizeof mpath};
                mp.puts("apps/");
                mp.puts(name);
                mp.puts(".json");
                uint32_t msz = 0;
                if (g_k->fs->open_read(KERNEL_VOL_FLASH, mp.data, &msz) && msz > 0 && msz < 440u) {
                    char mbuf[448];
                    const int mn = g_k->fs->read_at(KERNEL_VOL_FLASH, 0, reinterpret_cast<uint8_t*>(mbuf), msz);
                    g_k->fs->close_read(KERNEL_VOL_FLASH);
                    if (mn > 0) {
                        ob.puts(",\"manifest\":");
                        ob.put_sv(etl::string_view(mbuf, static_cast<size_t>(mn)));
                    }
                } else if (msz > 0) {
                    g_k->fs->close_read(KERNEL_VOL_FLASH);
                }

                // Read /flash/cfg/<name>.json config if present.
                char cpath[32];
                StrBuf cp{cpath, sizeof cpath};
                cp.puts("cfg/");
                cp.puts(name);
                cp.puts(".json");
                uint32_t csz = 0;
                if (g_k->fs->open_read(KERNEL_VOL_FLASH, cp.data, &csz) && csz > 0 && csz < 128u) {
                    char cbuf[128];
                    const int cn = g_k->fs->read_at(KERNEL_VOL_FLASH, 0, reinterpret_cast<uint8_t*>(cbuf), csz);
                    g_k->fs->close_read(KERNEL_VOL_FLASH);
                    if (cn > 0) {
                        ob.puts(",\"config\":");
                        ob.put_sv(etl::string_view(cbuf, static_cast<size_t>(cn)));
                    }
                } else if (csz > 0) {
                    g_k->fs->close_read(KERNEL_VOL_FLASH);
                }
            }

            ob.put('}');
            send_rpc_reply(req_id, 0, "ok", etl::string_view(ob.data, ob.len));
            return;
        }

        if (action != "start" && action != "stop" && action != "restart" && action != "remove") {
            send_rpc_reply(req_id, 400, "invalid action (use list|info|status|start|stop|restart|remove)");
            return;
        }

        etl::string_view name_sv;
        if (!json_get_string(params, "name", name_sv) || !valid_applet_name(name_sv)) {
            send_rpc_reply(req_id, 400, "invalid applet name");
            return;
        }
        char name[16];
        std::memcpy(name, name_sv.data(), name_sv.size());
        name[name_sv.size()] = '\0';

        if ((action == "stop" || action == "restart" || action == "remove") && std::strcmp(name, "iot") == 0) {
            send_rpc_reply(req_id, 409, "cannot stop iot via iot rpc");
            return;
        }

        if (action == "remove") {
            if (g_k->applet->state(name) == KERNEL_APP_RUNNING) {
                send_rpc_reply(req_id, 409, "stop applet before remove");
                return;
            }
            char path[32];
            StrBuf pb{path, sizeof path};
            pb.puts("apps/");
            pb.puts(name);
            pb.puts(".app");
            if (!g_k->fs || !g_k->fs->remove || !g_k->fs->remove(KERNEL_VOL_FLASH, pb.data)) {
                send_rpc_reply(req_id, 404, "remove failed");
                return;
            }
            send_rpc_reply(req_id, 0, "ok");
            return;
        }

        char err[48] = {};
        int ok = 0;
        if (action == "start") {
            ok = g_k->applet->load(name, err, sizeof err);
        } else if (action == "stop") {
            ok = g_k->applet->unload(name, err, sizeof err);
        } else { // restart
            if (g_k->applet->state(name) == KERNEL_APP_RUNNING) {
                (void)g_k->applet->unload(name, err, sizeof err);
            }
            ok = g_k->applet->load(name, err, sizeof err);
        }
        if (!ok) {
            send_rpc_reply(req_id, 409, err[0] ? err : "failed");
            return;
        }

        sb.puts("{\"apps\":");
        format_apps_object(sb);
        sb.put('}');
        publish_attributes(sb.data, sb.len);
        send_rpc_reply(req_id, 0, "ok", etl::string_view(sb.data, sb.len));
        return;
    }

    if (method == "applet-config") {
        char data[160];
        StrBuf sb{data, sizeof data};
        sb.puts("{\"autostart\":");
        format_apps_object(sb);
        sb.put('}');
        send_rpc_reply(req_id, 0, "ok", etl::string_view(sb.data, sb.len));
        return;
    }

    send_rpc_reply(req_id, 404, "unknown method");
}

//--- NTP sync ---

void handle_ntp_response(etl::string_view payload) noexcept
{
    int64_t t1 = 0, t2 = 0, t3 = 0;
    if (!json_get_int(payload, "serverRecvTime", t2) ||
        !json_get_int(payload, "serverSendTime", t3)) {
        return;
    }
    if (!json_get_int(payload, "deviceSendTime", t1)) t1 = g_iot.ntp_t1_ms;
    const int64_t t4 = static_cast<int64_t>(now_ms());
    g_iot.ntp_offset_ms = ((t2 - t1) + (t3 - t4)) / 2;
    g_iot.ntp_synced    = true;
    g_iot.ntp_last_ms   = now_ms();
    log_msg(KERNEL_LOG_INFO, "NTP synced");
}

void request_ntp() noexcept
{
    if (!g_iot.online) return;
    g_iot.ntp_t1_ms = static_cast<int64_t>(now_ms());
    char buf[64];
    StrBuf sb{buf, sizeof buf};
    sb.puts("{\"deviceSendTime\":");
    sb.put_i64(g_iot.ntp_t1_ms);
    sb.put('}');

    if (g_iot.use_coap && g_coap && g_coap->connected()) {
        g_coap->request(
            COAP_M_POST, 1, "/v1/ntp", g_iot.auth_query, COAP_FMT_JSON,
            reinterpret_cast<const uint8_t*>(sb.data), static_cast<uint32_t>(sb.len),
            [](uint8_t code, const uint8_t* p, uint32_t len, void*) {
                if (code >= 0x40u && code < 0x60u && p && len > 0) {
                    handle_ntp_response(etl::string_view(reinterpret_cast<const char*>(p), len));
                }
            },
            nullptr);
    } else if (!g_iot.use_coap && g_mqtt && g_mqtt->connected()) {
        g_mqtt->publish("ntp/req/1", reinterpret_cast<const uint8_t*>(sb.data),
                        static_cast<uint32_t>(sb.len), 1u, 0);
    }
}

//--- Log upload sink ---

void on_kernel_log(uint32_t ts_ms, KernelLogLevel level,
                   const char* module, const char* msg, void*) noexcept
{
    if (!g_iot.logs_enabled || !g_iot.online || g_iot.in_log_flush) return;
    if (level < g_iot.log_level) return;
    const uint32_t tail = g_iot.log_tail;
    if ((tail - g_iot.log_head) >= kLogRingCap) return;

    LogEntry& e = g_iot.log_ring[tail & (kLogRingCap - 1u)];
    e.ts_ms = ts_ms;
    e.level = level;
    size_t i = 0;
    if (module) {
        while (module[i] && i + 1 < sizeof e.mod) { e.mod[i] = module[i]; ++i; }
    }
    e.mod[i] = '\0';
    i = 0;
    if (msg) {
        while (msg[i] && i + 1 < sizeof e.msg) { e.msg[i] = msg[i]; ++i; }
    }
    e.msg[i] = '\0';

    g_iot.log_tail = tail + 1u;
}

void flush_logs() noexcept
{
    if (!g_iot.online || !g_iot.logs_enabled || g_iot.log_head == g_iot.log_tail) return;

    g_iot.in_log_flush = true;
    char buf[448];
    StrBuf sb{buf, sizeof buf};
    sb.put('[');
    uint8_t sent = 0;
    while (g_iot.log_head != g_iot.log_tail && sb.len + 140 < sizeof buf) {
        const uint32_t head = g_iot.log_head;
        const LogEntry& e = g_iot.log_ring[head & (kLogRingCap - 1u)];
        if (sent > 0) sb.put(',');
        sb.puts("{\"ts\":");
        sb.put_i64(g_iot.ntp_synced ? (static_cast<int64_t>(e.ts_ms) + g_iot.ntp_offset_ms)
                                    : static_cast<int64_t>(e.ts_ms));
        sb.puts(",\"level\":");
        sb.put_json_str(log_level_name(e.level));
        sb.puts(",\"module\":");
        sb.put_json_str(e.mod);
        sb.puts(",\"message\":");
        sb.put_json_str(e.msg);
        sb.put('}');

        g_iot.log_head = head + 1u;
        ++sent;
    }
    sb.put(']');

    if (sent > 0) {
        iot_send("/v1/l", "l", sb.data, sb.len, false);
    }
    g_iot.in_log_flush = false;
}

//--- Timers & connection lifecycle ---

void stop_active_timers() noexcept
{
    if (!g_k || !g_k->loop || !g_k->loop->timer_cancel) return;
    if (g_iot.telemetry_tid > 0) { g_k->loop->timer_cancel(g_iot.telemetry_tid); g_iot.telemetry_tid = 0; }
    if (g_iot.log_flush_tid > 0) { g_k->loop->timer_cancel(g_iot.log_flush_tid); g_iot.log_flush_tid = 0; }
}

void schedule_reconnect() noexcept;

void on_telemetry_tick(void*) noexcept
{
    if (!g_iot.online) return;
    publish_telemetry();
    if (!g_iot.ntp_synced || (now_ms() - g_iot.ntp_last_ms >= kNtpResyncMs)) {
        request_ntp();
    }
}

void on_log_flush_tick(void*) noexcept
{
    flush_logs();
}

void on_transport_ready() noexcept
{
    g_iot.connecting = false;
    g_iot.online     = true;
    log_msg(KERNEL_LOG_INFO, "connected");

    if (g_iot.use_coap && g_coap) {
        static const char kOnline[] = "{\"online\":true}";
        g_coap->request(
            COAP_M_POST, 1, "/v1/s", g_iot.auth_query, COAP_FMT_JSON,
            reinterpret_cast<const uint8_t*>(kOnline), sizeof(kOnline) - 1,
            [](uint8_t code, const uint8_t*, uint32_t, void*) {
                if (code == 0) {
                    log_msg(KERNEL_LOG_WARN, "online ping timed out");
                    if (g_coap) g_coap->disconnect();
                    g_iot.online = false;
                    stop_active_timers();
                    schedule_reconnect();
                }
            },
            nullptr);

        g_coap->observe(
            "/v1/a/upd", g_iot.auth_query,
            [](const char*, uint8_t, uint32_t, const uint8_t* p, uint32_t len, void*) {
                if (p && len > 0) {
                    handle_attributes_payload(etl::string_view(reinterpret_cast<const char*>(p), len));
                }
            },
            nullptr);

        g_coap->observe(
            "/v1/r/cmd", g_iot.auth_query,
            [](const char*, uint8_t, uint32_t, const uint8_t* p, uint32_t len, void*) {
                if (!p || len == 0) return;
                const etl::string_view sv(reinterpret_cast<const char*>(p), len);
                etl::string_view id_raw;
                if (!json_find_raw(sv, "id", id_raw) || id_raw.empty()) return;
                if (id_raw.size() >= 2 && id_raw.front() == '"' && id_raw.back() == '"') {
                    id_raw = etl::string_view(id_raw.data() + 1, id_raw.size() - 2);
                }
                handle_rpc_request(id_raw, sv);
            },
            nullptr);

        publish_device_info();

        // Fetch desired attributes.
        g_coap->request(
            COAP_M_GET, 1, "/v1/a", g_iot.auth_query, COAP_FMT_NONE, nullptr, 0,
            [](uint8_t code, const uint8_t* p, uint32_t len, void*) {
                if (code >= 0x40u && code < 0x60u && p && len > 0) {
                    handle_attributes_payload(etl::string_view(reinterpret_cast<const char*>(p), len));
                }
            },
            nullptr);
    } else if (!g_iot.use_coap && g_mqtt) {
        g_mqtt->subscribe("a/upd", 1u);
        g_mqtt->subscribe("a/res/+", 1u);
        g_mqtt->subscribe("r/cmd/+", 1u);
        g_mqtt->subscribe("ntp/res/+", 1u);
        publish_device_info();
        static const char kReq[] = "{\"desired\":true}";
        g_mqtt->publish("a/req/1", reinterpret_cast<const uint8_t*>(kReq), sizeof(kReq) - 1, 1u, 0);
    }

    request_ntp();
    publish_telemetry();

    stop_active_timers();
    if (g_k && g_k->loop && g_k->loop->timer_add) {
        g_iot.telemetry_tid = g_k->loop->timer_add(kTelemetryMs, 1, on_telemetry_tick, nullptr);
        g_iot.log_flush_tid = g_k->loop->timer_add(kLogFlushMs, 1, on_log_flush_tick, nullptr);
    }
}

void on_transport_lost(int) noexcept
{
    g_iot.connecting = false;
    g_iot.online     = false;
    stop_active_timers();
    log_msg(KERNEL_LOG_WARN, "disconnected, retry in 5s");
    schedule_reconnect();
}

void on_mqtt_msg(const char* topic, const uint8_t* payload, uint32_t len, void*) noexcept
{
    if (!topic || !payload) return;
    const etl::string_view t(topic);
    const etl::string_view body(reinterpret_cast<const char*>(payload), len);
    if (t == "a/upd" || (t.size() > 6 && std::memcmp(t.data(), "a/res/", 6) == 0)) {
        handle_attributes_payload(body);
    } else if (t.size() > 6 && std::memcmp(t.data(), "r/cmd/", 6) == 0) {
        handle_rpc_request(etl::string_view(t.data() + 6, t.size() - 6), body);
    } else if (t.size() > 8 && std::memcmp(t.data(), "ntp/res/", 8) == 0) {
        handle_ntp_response(body);
    }
}

void begin_connect() noexcept
{
    if (g_iot.online || g_iot.connecting || !g_k || !g_k->config || !g_k->net) return;
    if (!g_k->net->is_up || !g_k->net->is_up()) return;

    const char* host    = g_k->config->iot_host();
    const uint16_t port = g_k->config->iot_port();
    const char* product = g_k->config->iot_product();
    const char* device  = g_k->config->iot_device();
    const char* token   = g_k->config->iot_token();
    if (!host || !host[0] || !token || !token[0]) return;

    {
        StrBuf qb{g_iot.auth_query, sizeof g_iot.auth_query};
        qb.puts("token=");
        qb.puts(token);
        StrBuf idb{g_iot.identity, sizeof g_iot.identity};
        idb.puts(product ? product : "");
        idb.put('.');
        idb.puts(device ? device : "");
    }

    log_msg(KERNEL_LOG_INFO, "connecting...");
    g_iot.connecting = true;

    if (g_iot.use_coap && g_coap) {
        const bool use_dtls = g_k->config->iot_dtls && g_k->config->iot_dtls() != 0;
        if (use_dtls && g_k->crypto && g_k->crypto->sha256) {
            uint8_t digest[32];
            g_k->crypto->sha256(reinterpret_cast<const uint8_t*>(token),
                                static_cast<uint32_t>(std::strlen(token)), digest);
            static const char kHex[] = "0123456789abcdef";
            for (size_t i = 0; i < 32; ++i) {
                g_iot.psk_hex[2 * i]     = static_cast<uint8_t>(kHex[digest[i] >> 4]);
                g_iot.psk_hex[2 * i + 1] = static_cast<uint8_t>(kHex[digest[i] & 0x0Fu]);
            }
        }

        CoapConnectConfig cfg{};
        cfg.host            = host;
        cfg.port            = port;
        cfg.use_dtls        = use_dtls ? 1 : 0;
        cfg.psk_identity    = g_iot.identity;
        cfg.psk_key         = g_iot.psk_hex;
        cfg.psk_key_len     = sizeof(g_iot.psk_hex);
        cfg.on_connected    = [](void*) { on_transport_ready(); };
        cfg.on_disconnected = [](int r, void*) { on_transport_lost(r); };
        cfg.ctx             = nullptr;

        if (!g_coap->connect(&cfg)) {
            g_iot.connecting = false;
            schedule_reconnect();
        }
    } else if (!g_iot.use_coap && g_mqtt) {
        MqttConnectConfig cfg{};
        cfg.host            = host;
        cfg.port            = port;
        cfg.client_id       = g_iot.identity;
        cfg.username        = g_iot.identity;
        cfg.password        = token;
        cfg.keep_alive_s    = 60;
        cfg.use_tls         = 0;
        cfg.on_connected    = [](void*) { on_transport_ready(); };
        cfg.on_disconnected = [](int r, void*) { on_transport_lost(r); };
        cfg.on_message      = on_mqtt_msg;
        cfg.ctx             = nullptr;

        if (!g_mqtt->connect(&cfg)) {
            g_iot.connecting = false;
            schedule_reconnect();
        }
    } else {
        g_iot.connecting = false;
    }
}

void on_reconnect_timer(void*) noexcept
{
    g_iot.reconnect_tid = 0;
    begin_connect();
}

void schedule_reconnect() noexcept
{
    if (!g_k || !g_k->loop || !g_k->loop->timer_add) return;
    if (g_iot.reconnect_tid > 0) return;
    g_iot.reconnect_tid = g_k->loop->timer_add(kReconnectMs, 0, on_reconnect_timer, nullptr);
}

void on_net_up(KernelEvent, const void*, void*) noexcept
{
    if (!g_iot.online && !g_iot.connecting) {
        begin_connect();
    }
}

//--- AppletModule lifecycle ---

int iot_init(const KernelApi* kernel) noexcept
{
    g_k    = kernel;
    g_coap = nullptr;
    g_mqtt = nullptr;
    g_iot  = IotState{};

    if (!g_k || !g_k->config || !g_k->applet || !g_k->loop) return -1;

    g_iot.use_coap = (g_k->config->iot_transport && g_k->config->iot_transport() == KERNEL_IOT_COAP);

    char err[48];
    if (g_iot.use_coap) {
        if (!g_k->applet->load("coap", err, sizeof err)) return -2;
        g_coap = static_cast<const CoapApiV1*>(g_k->applet->get_function("coap", COAP_API_V1_NAME));
        if (!g_coap || g_coap->version < 1u) return -3;
    } else {
        if (!g_k->applet->load("mqtt", err, sizeof err)) return -2;
        g_mqtt = static_cast<const MqttApiV1*>(g_k->applet->get_function("mqtt", MQTT_API_V1_NAME));
        if (!g_mqtt || g_mqtt->version < 1u) return -3;
    }

    load_iot_cfg();

    if (g_k->log && g_k->log->set_sink) {
        g_k->log->set_sink(on_kernel_log, g_iot.log_level, nullptr);
    }

    g_iot.net_up_lid = g_k->loop->on_event(KERNEL_EVT_NET_UP, on_net_up, nullptr);

    if (g_k->net && g_k->net->is_up && g_k->net->is_up()) {
        // Connect asynchronously on the next tick so init() returns cleanly first.
        g_iot.reconnect_tid = g_k->loop->timer_add(50u, 0, on_reconnect_timer, nullptr);
    }
    return 0;
}

void iot_deinit() noexcept
{
    if (g_k && g_k->log && g_k->log->set_sink) {
        g_k->log->set_sink(nullptr, KERNEL_LOG_INFO, nullptr);
    }
    stop_active_timers();
    if (g_k && g_k->loop) {
        if (g_iot.net_up_lid > 0 && g_k->loop->off_event) g_k->loop->off_event(g_iot.net_up_lid);
        if (g_iot.reconnect_tid > 0 && g_k->loop->timer_cancel) g_k->loop->timer_cancel(g_iot.reconnect_tid);
        if (g_iot.reboot_tid > 0 && g_k->loop->timer_cancel) g_k->loop->timer_cancel(g_iot.reboot_tid);
    }
    if (g_coap && g_coap->connected()) {
        static const char kOff[] = "{\"online\":false,\"reason\":\"unload\"}";
        g_coap->request(COAP_M_POST, 0, "/v1/s", g_iot.auth_query, COAP_FMT_JSON,
                        reinterpret_cast<const uint8_t*>(kOff), sizeof(kOff) - 1, nullptr, nullptr);
        g_coap->disconnect();
    }
    if (g_mqtt && g_mqtt->connected()) {
        g_mqtt->disconnect();
    }
    g_coap = nullptr;
    g_mqtt = nullptr;
    g_k    = nullptr;
}

void* iot_get_function(const char*) noexcept { return nullptr; }

} // namespace

#ifndef APPLET_MODULE_SYMBOL
#define APPLET_MODULE_SYMBOL applet_info
#endif

extern const AppletModule APPLET_MODULE_SYMBOL;
__attribute__((used, section(".applet_info")))
const AppletModule APPLET_MODULE_SYMBOL = {
    KERNEL_ABI,
    "iot",
    KERNEL_VERSION(1, 0, 0),
    nullptr,
    0u,
    iot_init,
    iot_deinit,
    iot_get_function,
};
