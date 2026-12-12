/**
 * @file iot_applet.cpp
 * @brief ABI 4 Cogitor IoT v1 client applet.
 *
 * Pure event-driven IoT client running on the microkernel EventLoop (no OS thread).
 * Binds to `coap.v1` or `mqtt.v1` at run time: the running transport applet is used (coap
 * preferred when both run). Stopping the attached transport switches to the other one.
 * using `kernel.crypto->sha256` for DTLS PSK derivation, `kernel.sys->metrics` for
 * telemetry, `kernel.log->set_sink` for log upload, and `kernel.applet` for remote
 * applet lifecycle management (`applet` RPC). Desired `apps` is not applied.
 * Platform contract: same Applets UI as embed-framework; STM32 applets are kind=external.
 */

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "coap/coap_api.h"
#include "etl/string_view.h"
#include "kernel/kernel_api.h"
#include "mqtt/mqtt_api.h"
#include "rpc/rpc_api.h"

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
    case KERNEL_APP_MISSING: return "missing";
    default:                 return "missing";
    }
}

/// STM32 loads applets from /flash/apps/*.app — always external for the platform UI.
const char* applet_kind(const char*) noexcept { return "external"; }

const char* applet_role(const char* name) noexcept
{
    if (!name) return "normal";
    if (std::strcmp(name, "iot") == 0) return "core";
    if (std::strcmp(name, "coap") == 0 || std::strcmp(name, "mqtt") == 0) return "transport";
    return "normal";
}

const char* applet_depends_on(const char* name) noexcept
{
    if (!name) return nullptr;
    if (std::strcmp(name, "site") == 0 || std::strcmp(name, "store") == 0) return "http";
    return nullptr;
}

bool applet_has_soft_depends(const char* name) noexcept
{
    return name && std::strcmp(name, "iot") == 0;
}

void put_applet_meta(StrBuf& sb, const char* name) noexcept
{
    sb.puts(",\"kind\":");
    sb.put_json_str(applet_kind(name));
    sb.puts(",\"role\":");
    sb.put_json_str(applet_role(name));
    sb.puts(",\"version\":\"1.0.0\"");
    if (const char* dep = applet_depends_on(name)) {
        sb.puts(",\"dependsOn\":");
        sb.put_json_str(dep);
    }
    if (applet_has_soft_depends(name)) {
        sb.puts(",\"softDepends\":[\"mqtt\",\"coap\"]");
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

/// Transport kinds. The transport is a runtime choice: whichever of the coap / mqtt
/// applets is running, or the preferred one when neither is.
enum : uint8_t { kTxNone = 0, kTxCoap = 1, kTxMqtt = 2 };

struct IotState {
    uint8_t            tx              = kTxNone;   ///< Active transport (kTxNone while detached).
    uint8_t            excluded_tx     = kTxNone;   ///< Transport that was just stopped: never pick it.
    bool               prefer_coap     = true;      ///< Saved transport choice (cfg/iot.json).
    bool               tx_from_cfg     = false;     ///< prefer_coap came from cfg/iot.json.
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
    KernelEventSubId   app_chg_lid     = 0;
    KernelTimerId      reconnect_tid   = 0;
    KernelTimerId      telemetry_tid   = 0;
    KernelTimerId      log_flush_tid   = 0;
    KernelTimerId      reboot_tid      = 0;
    KernelTimerId      tx_action_tid   = 0;   ///< Deferred stop/restart of a transport applet.
    uint8_t            tx_action_kind  = kTxNone;
    bool               tx_action_restart = false;
    uint8_t            tx_load_fails   = 0;   ///< Consecutive transport load failures; 3 -> reboot.

    LogEntry           log_ring[kLogRingCap]{};
    volatile uint32_t  log_head        = 0;
    volatile uint32_t  log_tail        = 0;
    bool               in_log_flush    = false;
};

IotState g_iot{};

// Shared with the whole event loop (5 KB stack): RPC reply buffers are static.
char g_rpc_reply[1280];  ///< One RPC reply envelope (send_rpc_reply).
char g_info_out[1152];   ///< device info / applet list / applet info JSON.
char g_cfg_buf[512];     ///< /flash/cfg/<name>.json, read limit 512 bytes.

uint32_t now_ms() noexcept
{
    return (g_k && g_k->sys && g_k->sys->now_ms) ? g_k->sys->now_ms() : 0u;
}

void log_msg(KernelLogLevel lv, const char* msg) noexcept
{
    if (g_k && g_k->log && g_k->log->write) g_k->log->write(lv, "iot", msg);
}

// Compiled out completely (including the string literal) when LOG_MIN_LEVEL > 1 (Info+).
inline void log_debug(const char* msg) noexcept
{
#if !defined(LOG_MIN_LEVEL) || LOG_MIN_LEVEL <= 1
    log_msg(KERNEL_LOG_DEBUG, msg);
#else
    (void)msg;
#endif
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

void format_transport_object(StrBuf& sb) noexcept
{
    sb.puts("{\"active\":");
    if (g_iot.tx == kTxCoap) sb.put_json_str("coap");
    else if (g_iot.tx == kTxMqtt) sb.put_json_str("mqtt");
    else sb.puts("null");
    sb.puts(",\"available\":[\"mqtt\",\"coap\"]}");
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
    iot_send("/v1/a", "v1/me/a", json, len, true);
}

void report_apps() noexcept
{
    char buf[320];
    StrBuf sb{buf, sizeof buf};
    sb.puts("{\"apps\":");
    format_apps_object(sb);
    sb.puts(",\"transport\":");
    format_transport_object(sb);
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
    // Use the shared reply buffer: features + transport + 8 apps exceed a 512 B stack slot.
    StrBuf sb{g_info_out, sizeof g_info_out};
    sb.puts("{\"appName\":\"hello-stm32f4\",\"chip\":\"STM32F407\","
            "\"model\":\"STM32F407VET6\",\"vendor\":\"cogitor\","
            "\"version\":\"0.2.0\",\"protocol\":\"iot/v1\","
            "\"features\":[\"applets\",\"rpc\",\"uart\"],\"productId\":");
    sb.put_json_str(g_k->config->iot_product());
    sb.puts(",\"deviceId\":");
    sb.put_json_str(g_k->config->iot_device());
    sb.puts(",\"logsEnabled\":");
    sb.puts(g_iot.logs_enabled ? "true" : "false");
    sb.puts(",\"logLevel\":");
    sb.put_json_str(log_level_name(g_iot.log_level));
    sb.puts(",\"transport\":");
    format_transport_object(sb);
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

    char buf[256];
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
    KernelNetCtlStatus nst{};
    const bool have_netctl = g_k->netctl && g_k->netctl->status && g_k->netctl->status(&nst);
    if (have_netctl && nst.associated) {
        sb.puts(",\"wifiRssiDbm\":");
        sb.put_i64(nst.rssi);
    }
    sb.put('}');

    iot_send("/v1/t", "v1/me/t", sb.data, sb.len, false);

    // Second compact packet (< 256 B, avoids CoAP Block1 on NON): CCMRAM/crypto + external flash/SD.
    char buf2[256];
    StrBuf sb2{buf2, sizeof buf2};
    sb2.put('{');
    bool first = true;
    auto sep = [&]() { if (!first) sb2.put(','); first = false; };
    if (g_k->sys->ccm_metrics) {
        KernelCcmMetrics cm{};
        g_k->sys->ccm_metrics(&cm);
        sep(); sb2.puts("\"ccmUsedBytes\":");    sb2.put_u64(cm.ccm_used_bytes);
        sep(); sb2.puts("\"ccmTotalBytes\":");   sb2.put_u64(cm.ccm_total_bytes);
        sep(); sb2.puts("\"cryptoPoolBytes\":"); sb2.put_u64(cm.crypto_pool_bytes);
    }
    if (g_k->fs && g_k->fs->usage) {
        uint32_t used_blk = 0, total_blk = 0, blk_sz = 0;
        if (g_k->fs->usage(KERNEL_VOL_FLASH, &used_blk, &total_blk, &blk_sz)) {
            sep(); sb2.puts("\"extFlashUsedBytes\":");  sb2.put_u64(static_cast<uint64_t>(used_blk) * blk_sz);
            sep(); sb2.puts("\"extFlashTotalBytes\":"); sb2.put_u64(static_cast<uint64_t>(total_blk) * blk_sz);
        }
        used_blk = total_blk = blk_sz = 0;
        if (g_k->fs->usage(KERNEL_VOL_CARD, &used_blk, &total_blk, &blk_sz)) {
            sep(); sb2.puts("\"sdUsedBytes\":");  sb2.put_u64(static_cast<uint64_t>(used_blk) * blk_sz);
            sep(); sb2.puts("\"sdTotalBytes\":"); sb2.put_u64(static_cast<uint64_t>(total_blk) * blk_sz);
        }
    }
    if (!first) {
        sb2.put('}');
        iot_send("/v1/t", "v1/me/t", sb2.data, sb2.len, false);
    }

    // Third compact packet (< 256 B): netlink health and Wi-Fi radio, which only
    // the C3 can report (RSSI, channel, SSID).
    if (have_netctl) {
        char buf3[256];
        StrBuf sb3{buf3, sizeof buf3};
        sb3.puts("{\"linkReady\":");
        sb3.puts(nst.ready ? "true" : "false");
        sb3.puts(",\"linkBaud\":");
        sb3.put_u64(nst.baud);
        sb3.puts(",\"linkCrcErrors\":");
        sb3.put_u64(nst.crc_errors);
        sb3.puts(",\"linkOversize\":");
        sb3.put_u64(nst.oversize);
        sb3.puts(",\"linkRxFrames\":");
        sb3.put_u64(nst.rx_frames);
        sb3.puts(",\"linkTxFrames\":");
        sb3.put_u64(nst.tx_frames);
        if (nst.associated) {
            sb3.puts(",\"wifiChannel\":");
            sb3.put_u64(nst.channel);
            if (nst.ssid[0] != 0) {
                sb3.puts(",\"wifiSsid\":");
                sb3.put_json_str(reinterpret_cast<const char*>(nst.ssid));
            }
        }
        sb3.put('}');
        iot_send("/v1/t", "v1/me/t", sb3.data, sb3.len, false);
    }
}

//--- Desired attributes handler ---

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
    etl::string_view tx_sv;
    if (json_get_string(sv, "transport", tx_sv)) {
        if (tx_sv == "mqtt") {
            g_iot.prefer_coap = false;
            g_iot.tx_from_cfg = true;
        } else if (tx_sv == "coap") {
            g_iot.prefer_coap = true;
            g_iot.tx_from_cfg = true;
        }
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
    sb.puts(",\"transport\":");
    const bool coap_pref = (g_iot.tx == kTxNone) ? g_iot.prefer_coap : (g_iot.tx == kTxCoap);
    sb.put_json_str(coap_pref ? "coap" : "mqtt");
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

    // desired "apps" is not applied: applet state is local (applet start/stop over RPC or
    // console), so a stale platform value must not start an applet after a reboot.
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

/// Transport kind of an applet name ("coap" / "mqtt"), kTxNone for anything else.
uint8_t transport_kind_of(const char* name) noexcept
{
    if (std::strcmp(name, "coap") == 0) return kTxCoap;
    if (std::strcmp(name, "mqtt") == 0) return kTxMqtt;
    return kTxNone;
}

void schedule_tx_action(uint8_t kind, bool restart) noexcept;
void schedule_transport_set(uint8_t kind) noexcept;

void send_rpc_reply(etl::string_view req_id, int code, const char* msg,
                    etl::string_view data_json = {}) noexcept
{
    StrBuf sb{g_rpc_reply, sizeof g_rpc_reply};
    sb.put('{');
    sb.puts("\"id\":\"");
    sb.put_sv(req_id);
    sb.puts("\",\"code\":");
    sb.put_i64(code);
    sb.puts(",\"message\":");
    sb.put_json_str(msg ? msg : "");
    if (!data_json.empty()) {
        sb.puts(",\"data\":");
        sb.put_sv(data_json);
    }
    sb.put('}');

    iot_send("/v1/r/res", "v1/me/r/res", sb.data, sb.len, true);
}

void on_reboot_timer(void*) noexcept
{
    g_iot.reboot_tid = 0;
    if (g_k && g_k->sys && g_k->sys->reboot) g_k->sys->reboot(50u);
}

// The rpc applet's API v2, or nullptr while rpc.app is not running.
const RpcApiV1* rpc_api() noexcept
{
    if (!g_k || !g_k->applet || !g_k->applet->get_function) return nullptr;
    const RpcApiV1* api = static_cast<const RpcApiV1*>(g_k->applet->get_function("rpc", RPC_API_V1_NAME));
    return (api && api->version == 2u && api->exec && api->transfer) ? api : nullptr;
}

// True when @p word occurs in @p s. The applet runtime has no strstr.
bool has_word(const char* s, const char* word) noexcept
{
    const size_t wl = std::strlen(word);
    for (; *s; ++s) {
        if (std::strncmp(s, word, wl) == 0) return true;
    }
    return false;
}

// A console reply "!OK ..." or "!ERR <reason>" as an RPC reply. Code 0 is ok.
void reply_console_text(etl::string_view req_id, const char* text) noexcept
{
    if (std::strncmp(text, "!ERR ", 5) == 0) {
        char msg[96];
        size_t n = 0;
        for (const char* p = text + 5; *p && *p != '\n' && n + 1 < sizeof msg; ++p) msg[n++] = *p;
        msg[n] = '\0';
        // Mismatch: the bytes were received but do not match the CRC/size. Bad: the request
        // itself is malformed. Failed: the flash write failed. Anything else: wrong state.
        const int code = has_word(msg, "mismatch") ? 422 :
                         (std::strncmp(msg, "bad ", 4) == 0 || std::strncmp(msg, "usage", 5) == 0) ? 400 :
                         has_word(msg, "failed") ? 500 : 409;
        send_rpc_reply(req_id, code, msg);
        return;
    }
    char data[400];                   // text is at most 160 bytes; JSON escapes at most 2x
    StrBuf sb{data, sizeof data};
    sb.puts("{\"text\":");
    sb.put_json_str(text);
    sb.put('}');
    send_rpc_reply(req_id, 0, "ok", etl::string_view(sb.data, sb.len));
}

// applet install-begin|install-chunk|install-end|install-abort. The rpc applet runs the
// console's file transfer (!PUT, !D, !END, !ABORT) into apps/<name>.app or .json.
void handle_install_rpc(etl::string_view req_id, etl::string_view action, etl::string_view params) noexcept
{
    const RpcApiV1* rpc = rpc_api();
    if (!rpc) {
        send_rpc_reply(req_id, 503, "rpc applet is not running");
        return;
    }

    char line[320];
    StrBuf lb{line, sizeof line};
    if (action == "install-begin") {
        etl::string_view name_sv, file_sv, crc_sv;
        int64_t size = 0;
        if (!json_get_string(params, "name", name_sv) || !valid_applet_name(name_sv)) {
            send_rpc_reply(req_id, 400, "invalid applet name");
            return;
        }
        if (!json_get_string(params, "file", file_sv) || (file_sv != "app" && file_sv != "json")) {
            send_rpc_reply(req_id, 400, "file must be app or json");
            return;
        }
        if (!json_get_int(params, "size", size) || size <= 0 || size > 65536) {
            send_rpc_reply(req_id, 400, "bad size");
            return;
        }
        if (!json_get_string(params, "crc32", crc_sv) || crc_sv.empty() || crc_sv.size() > 8) {
            send_rpc_reply(req_id, 400, "bad crc32");
            return;
        }
        char name[16];
        std::memcpy(name, name_sv.data(), name_sv.size());
        name[name_sv.size()] = '\0';
        if (std::strcmp(name, "iot") == 0) {
            send_rpc_reply(req_id, 409, "cannot install iot over RPC");
            return;
        }
        if (g_k->applet->state(name) == KERNEL_APP_RUNNING) {
            send_rpc_reply(req_id, 409, "stop applet before install");
            return;
        }
        lb.puts("!PUT flash apps/");
        lb.puts(name);
        lb.puts(file_sv == "app" ? ".app " : ".json ");
        lb.put_i64(size);
        lb.put(' ');
        lb.put_sv(crc_sv);
    } else if (action == "install-chunk") {
        int64_t seq = -1;
        etl::string_view crc_sv, data_sv;
        if (!json_get_int(params, "seq", seq) || seq < 0 || seq > 0xFFFFFFFFLL) {
            send_rpc_reply(req_id, 400, "bad seq");
            return;
        }
        if (!json_get_string(params, "crc32", crc_sv) || crc_sv.empty() || crc_sv.size() > 8) {
            send_rpc_reply(req_id, 400, "bad crc32");
            return;
        }
        if (!json_get_string(params, "data", data_sv) || data_sv.empty() || data_sv.size() > 256) {
            send_rpc_reply(req_id, 400, "bad data");
            return;
        }
        lb.puts("!D ");
        lb.put_i64(seq);
        lb.put(' ');
        lb.put_sv(crc_sv);
        lb.put(' ');
        lb.put_sv(data_sv);
    } else if (action == "install-end") {
        lb.puts("!END");
    } else {
        lb.puts("!ABORT");
    }

    char text[160];
    if (rpc->transfer(line, text, sizeof text) != 0) {
        send_rpc_reply(req_id, 400, "bad transfer line");
        return;
    }
    reply_console_text(req_id, text);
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
            "{\"name\":\"applet\",\"label\":\"Applets\",\"params\":[{\"name\":\"action\",\"type\":\"string\",\"default\":\"list\"},{\"name\":\"name\",\"type\":\"string\"},{\"name\":\"transport\",\"type\":\"string\"},{\"name\":\"config\",\"type\":\"object\"}]},"
            "{\"name\":\"led\",\"label\":\"Board LED\",\"params\":[{\"name\":\"on\",\"type\":\"boolean\"}]},"
            "{\"name\":\"cmd\",\"label\":\"Console\",\"params\":[{\"name\":\"line\",\"type\":\"string\"}]}"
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
        if (action == "install-begin" || action == "install-chunk" ||
            action == "install-end" || action == "install-abort") {
            handle_install_rpc(req_id, action, params);
            return;
        }

        // Reuse g_info_out: kind/role/version for 8 applets fit under 1152 B.
        StrBuf sb{g_info_out, sizeof g_info_out};
        if (action == "list") {
            sb.puts("{\"applets\":[");
            const uint32_t n = (g_k && g_k->applet && g_k->applet->count) ? g_k->applet->count() : 0u;
            bool first = true;
            for (uint32_t i = 0; i < n; ++i) {
                KernelAppletStatus st{};
                if (!g_k->applet->info(i, &st) || !st.name) continue;
                if (!first) sb.put(',');
                first = false;
                sb.puts("{\"name\":");
                sb.put_json_str(st.name);
                sb.puts(",\"state\":");
                sb.put_json_str(state_str(st.state));
                sb.puts(",\"ram\":");
                sb.put_u64(st.mem_bytes);
                sb.puts(",\"refs\":");
                sb.put_u64(st.refcount);
                put_applet_meta(sb, st.name);
                sb.put('}');
            }
            sb.puts("]}");
            send_rpc_reply(req_id, 0, "ok", etl::string_view(sb.data, sb.len));
            return;
        }

        if (action == "status") {
            sb.puts("{\"apps\":");
            format_apps_object(sb);
            sb.puts(",\"transport\":");
            format_transport_object(sb);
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

            if (g_k->applet->state(name) == KERNEL_APP_MISSING) {
                // Not registered and no flash image seen this boot.
                bool known = false;
                const uint32_t cnt0 = g_k->applet->count ? g_k->applet->count() : 0u;
                for (uint32_t i = 0; i < cnt0; ++i) {
                    KernelAppletStatus info{};
                    if (g_k->applet->info(i, &info) && info.name && std::strcmp(info.name, name) == 0) {
                        known = true;
                        break;
                    }
                }
                if (!known) {
                    send_rpc_reply(req_id, 404, "not installed");
                    return;
                }
            }

            StrBuf ob{g_info_out, sizeof g_info_out};
            ob.puts("{\"name\":");
            ob.put_json_str(name);

            const KernelAppletState st_e = g_k->applet->state(name);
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
            ob.put_json_str(state_str(st_e));
            ob.puts(",\"ram\":");
            ob.put_u64(ram);
            ob.puts(",\"refs\":");
            ob.put_u64(refs);
            put_applet_meta(ob, name);

            if (g_k->fs && g_k->fs->open_read && g_k->fs->read_at && g_k->fs->close_read) {
                char mpath[32];
                StrBuf mp{mpath, sizeof mpath};
                mp.puts("apps/");
                mp.puts(name);
                mp.puts(".json");
                uint32_t msz = 0;
                if (g_k->fs->open_read(KERNEL_VOL_FLASH, mp.data, &msz) && msz > 0 && msz < 600u) {
                    char mbuf[600];
                    const int mn = g_k->fs->read_at(KERNEL_VOL_FLASH, 0, reinterpret_cast<uint8_t*>(mbuf), msz);
                    g_k->fs->close_read(KERNEL_VOL_FLASH);
                    if (mn > 0) {
                        ob.puts(",\"manifest\":");
                        ob.put_sv(etl::string_view(mbuf, static_cast<size_t>(mn)));
                    }
                } else if (msz > 0) {
                    g_k->fs->close_read(KERNEL_VOL_FLASH);
                }

                char cpath[32];
                StrBuf cp{cpath, sizeof cpath};
                cp.puts("cfg/");
                cp.puts(name);
                cp.puts(".json");
                uint32_t csz = 0;
                if (g_k->fs->open_read(KERNEL_VOL_FLASH, cp.data, &csz) && csz > 0 && csz <= sizeof g_cfg_buf) {
                    const int cn = g_k->fs->read_at(KERNEL_VOL_FLASH, 0, reinterpret_cast<uint8_t*>(g_cfg_buf), csz);
                    g_k->fs->close_read(KERNEL_VOL_FLASH);
                    if (cn > 0) {
                        ob.puts(",\"config\":");
                        ob.put_sv(etl::string_view(g_cfg_buf, static_cast<size_t>(cn)));
                    }
                } else if (csz > 0) {
                    g_k->fs->close_read(KERNEL_VOL_FLASH);
                } else if (std::strcmp(name, "iot") == 0) {
                    // Live iot config when the file is missing.
                    ob.puts(",\"config\":{\"logsEnabled\":");
                    ob.puts(g_iot.logs_enabled ? "true" : "false");
                    ob.puts(",\"logLevel\":");
                    ob.put_json_str(log_level_name(g_iot.log_level));
                    ob.puts(",\"transport\":");
                    ob.put_json_str(g_iot.tx == kTxCoap ? "coap"
                                   : g_iot.tx == kTxMqtt ? "mqtt"
                                   : g_iot.prefer_coap ? "coap" : "mqtt");
                    ob.put('}');
                }
            }

            ob.put('}');
            send_rpc_reply(req_id, 0, "ok", etl::string_view(ob.data, ob.len));
            return;
        }

        if (action == "transport.set") {
            etl::string_view tx_sv;
            if (!json_get_string(params, "transport", tx_sv) ||
                (tx_sv != "coap" && tx_sv != "mqtt")) {
                send_rpc_reply(req_id, 400, "bad value");
                return;
            }
            const uint8_t want = (tx_sv == "coap") ? kTxCoap : kTxMqtt;
            if (g_iot.tx == want) {
                g_iot.prefer_coap = (want == kTxCoap);
                save_iot_cfg();
                send_rpc_reply(req_id, 0, "ok");
                return;
            }
            // Hot-switch without reboot (STM32 can unload the old transport applet).
            // Reply first: the current transport may carry this RPC.
            send_rpc_reply(req_id, 0, "scheduled");
            schedule_transport_set(want);
            return;
        }

        if (action == "config-get") {
            etl::string_view name_sv;
            if (!json_get_string(params, "name", name_sv) || !valid_applet_name(name_sv)) {
                send_rpc_reply(req_id, 400, "invalid applet name");
                return;
            }
            char name[16];
            std::memcpy(name, name_sv.data(), name_sv.size());
            name[name_sv.size()] = '\0';
            if (std::strcmp(name, "iot") == 0) {
                sb.puts("{\"logsEnabled\":");
                sb.puts(g_iot.logs_enabled ? "true" : "false");
                sb.puts(",\"logLevel\":");
                sb.put_json_str(log_level_name(g_iot.log_level));
                sb.puts(",\"transport\":");
                sb.put_json_str(g_iot.tx == kTxCoap ? "coap"
                               : g_iot.tx == kTxMqtt ? "mqtt"
                               : g_iot.prefer_coap ? "coap" : "mqtt");
                sb.put('}');
                send_rpc_reply(req_id, 0, "ok", etl::string_view(sb.data, sb.len));
                return;
            }
            send_rpc_reply(req_id, 0, "ok", etl::string_view("{}"));
            return;
        }

        if (action == "config-set") {
            etl::string_view name_sv;
            if (!json_get_string(params, "name", name_sv) || !valid_applet_name(name_sv)) {
                send_rpc_reply(req_id, 400, "invalid applet name");
                return;
            }
            char name[16];
            std::memcpy(name, name_sv.data(), name_sv.size());
            name[name_sv.size()] = '\0';
            etl::string_view cfg_raw;
            if (!json_find_raw(params, "config", cfg_raw) || cfg_raw.empty() || cfg_raw.front() != '{') {
                send_rpc_reply(req_id, 400, "bad value");
                return;
            }
            if (std::strcmp(name, "iot") != 0) {
                send_rpc_reply(req_id, 400, "unknown property");
                return;
            }
            // Metrics/ota keys from embed images are unknown on this firmware.
            etl::string_view junk;
            if (json_find_raw(cfg_raw, "metricsEnabled", junk) ||
                json_find_raw(cfg_raw, "metricsPeriodS", junk) ||
                json_find_raw(cfg_raw, "otaEnabled", junk) ||
                json_find_raw(cfg_raw, "ntpEnabled", junk) ||
                json_find_raw(cfg_raw, "attrsEnabled", junk)) {
                send_rpc_reply(req_id, 400, "unknown property");
                return;
            }
            bool changed = false;
            bool en = false;
            if (json_get_bool(cfg_raw, "logsEnabled", en)) {
                if (en != g_iot.logs_enabled) { g_iot.logs_enabled = en; changed = true; }
            }
            etl::string_view lv_sv;
            KernelLogLevel lv = KERNEL_LOG_INFO;
            if (json_get_string(cfg_raw, "logLevel", lv_sv)) {
                if (!parse_log_level(lv_sv, lv)) {
                    send_rpc_reply(req_id, 400, "bad value");
                    return;
                }
                if (lv != g_iot.log_level) {
                    g_iot.log_level = lv;
                    if (g_k && g_k->log && g_k->log->set_level) g_k->log->set_level(lv);
                    changed = true;
                }
            }
            if (changed) {
                save_iot_cfg();
                report_log_config();
            }
            sb.puts("{\"logsEnabled\":");
            sb.puts(g_iot.logs_enabled ? "true" : "false");
            sb.puts(",\"logLevel\":");
            sb.put_json_str(log_level_name(g_iot.log_level));
            sb.put('}');
            send_rpc_reply(req_id, 0, "ok", etl::string_view(sb.data, sb.len));
            return;
        }

        if (action == "create") {
            send_rpc_reply(req_id, 501, "not implemented");
            return;
        }
        if (action == "update") {
            send_rpc_reply(req_id, 501, "not implemented");
            return;
        }

        if (action != "start" && action != "stop" && action != "restart" &&
            action != "remove" && action != "destroy") {
            send_rpc_reply(req_id, 400, "unknown action");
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

        if ((action == "stop" || action == "restart" || action == "remove" || action == "destroy") &&
            std::strcmp(name, "iot") == 0) {
            send_rpc_reply(req_id, 409, "always on");
            return;
        }

        // Transports: UI uses Switch transport → transport.set, not start/stop.
        if (transport_kind_of(name) != kTxNone &&
            (action == "start" || action == "stop" || action == "restart")) {
            send_rpc_reply(req_id, 409, "use transport.set");
            return;
        }

        if (action == "remove" || action == "destroy") {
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
                send_rpc_reply(req_id, 404, "not installed");
                return;
            }
            // Best-effort: also drop the companion manifest.
            char jpath[32];
            StrBuf jb{jpath, sizeof jpath};
            jb.puts("apps/");
            jb.puts(name);
            jb.puts(".json");
            if (g_k->fs->remove) (void)g_k->fs->remove(KERNEL_VOL_FLASH, jb.data);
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
        sb.puts(",\"transport\":");
        format_transport_object(sb);
        sb.put('}');
        publish_attributes(sb.data, sb.len);
        send_rpc_reply(req_id, 0, "ok", etl::string_view(sb.data, sb.len));
        return;
    }

    if (method == "cmd") {
        // Operator console: the line is run by the rpc applet (see rpc/rpc_api.h).
        etl::string_view line;
        if (!json_get_string(params, "line", line) || line.empty() || line.size() > 300) {
            send_rpc_reply(req_id, 400, "missing line");
            return;
        }
        char line_buf[320];
        std::memcpy(line_buf, line.data(), line.size());
        line_buf[line.size()] = '\0';

        const RpcApiV1* rpc = rpc_api();
        if (!rpc) {
            send_rpc_reply(req_id, 503, "rpc applet is not running");
            return;
        }
        char text[256];                   // longer replies are truncated by rpc.app
        if (rpc->exec(line_buf, text, sizeof text) != 0) {
            send_rpc_reply(req_id, 400, "bad command line");
            return;
        }
        char data[560];                   // text with JSON escapes at most ~2x, plus {"text":}
        StrBuf sb{data, sizeof data};
        sb.puts("{\"text\":");
        sb.put_json_str(text);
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
        log_msg(KERNEL_LOG_WARN, "NTP bad response");
        return;
    }
    if (!json_get_int(payload, "deviceSendTime", t1)) t1 = g_iot.ntp_t1_ms;
    const int64_t t4 = static_cast<int64_t>(now_ms());
    g_iot.ntp_offset_ms = ((t2 - t1) + (t3 - t4)) / 2;
    g_iot.ntp_synced    = true;
    g_iot.ntp_last_ms   = now_ms();
    log_debug("NTP synced");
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
                } else {
                    log_msg(KERNEL_LOG_WARN, "NTP request failed");
                }
            },
            nullptr);
    } else if (!g_iot.use_coap && g_mqtt && g_mqtt->connected()) {
        g_mqtt->publish("v1/me/n/req", reinterpret_cast<const uint8_t*>(sb.data),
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
        iot_send("/v1/l", "v1/me/l", sb.data, sb.len, false);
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
        g_mqtt->subscribe("v1/me/a/upd", 1u);
        g_mqtt->subscribe("v1/me/a/res", 1u);
        g_mqtt->subscribe("v1/me/r/req", 1u);
        g_mqtt->subscribe("v1/me/n/res", 1u);
        publish_device_info();
        static const char kReq[] = "{\"desired\":true}";
        g_mqtt->publish("v1/me/a/req", reinterpret_cast<const uint8_t*>(kReq), sizeof(kReq) - 1, 1u, 0);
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
    if (t == "v1/me/a/upd" || t == "v1/me/a/res") {
        handle_attributes_payload(body);
    } else if (t == "v1/me/r/req") {
        etl::string_view id_raw;
        if (!json_find_raw(body, "id", id_raw) || id_raw.empty()) return;
        if (id_raw.size() >= 2 && id_raw.front() == '"' && id_raw.back() == '"') {
            id_raw = etl::string_view(id_raw.data() + 1, id_raw.size() - 2);
        }
        handle_rpc_request(id_raw, body);
    } else if (t == "v1/me/n/res") {
        handle_ntp_response(body);
    }
}

constexpr uint16_t kMqttPort      = 1883;
constexpr uint16_t kCoapPlainPort = 5683;
constexpr uint16_t kCoapDtlsPort  = 5684;

/// CoAP port follows the DTLS setting (kernel config); MQTT always uses 1883.
uint16_t coap_port() noexcept
{
    const bool dtls = g_k && g_k->config && g_k->config->iot_dtls && g_k->config->iot_dtls() != 0;
    return dtls ? kCoapDtlsPort : kCoapPlainPort;
}

void begin_connect() noexcept
{
    if (g_iot.online || g_iot.connecting || !g_k || !g_k->config || !g_k->net) return;
    if (!g_k->net->is_up || !g_k->net->is_up()) return;

    const char* host    = g_k->config->iot_host();
    const uint16_t port = g_iot.use_coap ? coap_port() : kMqttPort;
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

    log_debug("connecting...");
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

//--- Transport selection (runtime) ---
//
// Exactly one of the coap / mqtt applets is attached while iot runs. The choice is
// persisted in cfg/iot.json: iot starts on the saved transport (loading it when it is
// not running) and stops the other one; when the saved image is missing it falls back
// to the running transport. When the attached applet is stopped, iot drops it, attaches
// the other one and saves that choice. Stopping a transport therefore starts and
// persists the other; starting or stopping the idle one changes nothing.

bool applet_running(const char* name) noexcept
{
    return g_k && g_k->applet && g_k->applet->state &&
           g_k->applet->state(name) == KERNEL_APP_RUNNING;
}

const char* tx_name(uint8_t kind) noexcept
{
    return kind == kTxCoap ? "coap" : "mqtt";
}

uint8_t pick_transport() noexcept
{
    if (g_iot.excluded_tx != kTxNone) {
        return g_iot.excluded_tx == kTxCoap ? kTxMqtt : kTxCoap;
    }
    const uint8_t pref  = g_iot.prefer_coap ? kTxCoap : kTxMqtt;
    const uint8_t other = (pref == kTxCoap) ? kTxMqtt : kTxCoap;
    if (applet_running(tx_name(pref)))  return pref;
    if (applet_running(tx_name(other))) return other;
    return pref;
}

/// Load the transport applet if it is not running and bind its API.
bool attach_transport(uint8_t kind) noexcept
{
    if (!g_k || !g_k->applet || !g_k->applet->load || !g_k->applet->get_function) return false;
    const char* name = tx_name(kind);
    char err[48] = {};
    if (!g_k->applet->load(name, err, sizeof err)) {
        log_msg(KERNEL_LOG_WARN, "transport applet failed to load");
        return false;
    }
    if (kind == kTxCoap) {
        g_coap = static_cast<const CoapApiV1*>(g_k->applet->get_function(name, COAP_API_V1_NAME));
        if (!g_coap || g_coap->version < 1u) { g_coap = nullptr; return false; }
    } else {
        g_mqtt = static_cast<const MqttApiV1*>(g_k->applet->get_function(name, MQTT_API_V1_NAME));
        if (!g_mqtt || g_mqtt->version < 1u) { g_mqtt = nullptr; return false; }
    }
    g_iot.tx            = kind;
    g_iot.use_coap      = (kind == kTxCoap);
    g_iot.excluded_tx   = kTxNone;
    g_iot.tx_load_fails = 0;
    return true;
}

/// True when the kernel runs in safe mode (sticky: a reboot would not leave it).
bool in_safe_mode() noexcept
{
    if (!g_k || !g_k->console || !g_k->console->boot_command) return false;
    char out[64] = {};
    if (!g_k->console->boot_command("", out, sizeof out)) return false;
    return std::strncmp(out, "running=safe", 12) == 0;
}

void on_tx_load_failed() noexcept
{
    if (++g_iot.tx_load_fails >= 3u) {
        g_iot.tx_load_fails = 0;
        // Safe mode is sticky: rebooting would only repeat the failure, so keep retrying.
        if (!in_safe_mode() && g_k && g_k->sys && g_k->sys->reboot) {
            log_msg(KERNEL_LOG_ERROR, "transport load failed 3x, rebooting");
            g_k->sys->reboot(500u);
            return;
        }
        log_msg(KERNEL_LOG_WARN, "transport load failed 3x, retrying");
    }
    schedule_reconnect();
}

/// Forget the attached transport without calling into it: its applet may already be gone.
void detach_transport() noexcept
{
    stop_active_timers();
    g_coap = nullptr;
    g_mqtt = nullptr;
    g_iot.tx         = kTxNone;
    g_iot.online     = false;
    g_iot.connecting = false;
}

void on_reconnect_timer(void*) noexcept
{
    g_iot.reconnect_tid = 0;
    if (g_iot.tx == kTxNone && !attach_transport(pick_transport())) {
        on_tx_load_failed();
        return;
    }
    begin_connect();
}

void schedule_connect_in(uint32_t ms) noexcept
{
    if (!g_k || !g_k->loop || !g_k->loop->timer_add) return;
    if (g_iot.reconnect_tid > 0 && g_k->loop->timer_cancel) g_k->loop->timer_cancel(g_iot.reconnect_tid);
    g_iot.reconnect_tid = g_k->loop->timer_add(ms, 0, on_reconnect_timer, nullptr);
}

void schedule_reconnect() noexcept
{
    if (!g_k || !g_k->loop || !g_k->loop->timer_add) return;
    if (g_iot.reconnect_tid > 0) return;
    g_iot.reconnect_tid = g_k->loop->timer_add(kReconnectMs, 0, on_reconnect_timer, nullptr);
}

void on_net_up(KernelEvent, const void*, void*) noexcept
{
    if (g_iot.online || g_iot.connecting) return;
    if (g_iot.tx == kTxNone && !attach_transport(pick_transport())) {
        on_tx_load_failed();
        return;
    }
    begin_connect();
}

/// APP_CHG from the module loader, raised after an applet changed state. Only the stop
/// of the attached transport matters. Called from inside unload(), so it must not call
/// into the stopped applet; it only drops the pointers and schedules the switch.
void on_app_chg(KernelEvent, const void* arg, void*) noexcept
{
    const char* name = static_cast<const char*>(arg);
    if (!name || g_iot.tx == kTxNone) return;
    if (std::strcmp(name, tx_name(g_iot.tx)) != 0) return;
    if (applet_running(name)) return;

    log_msg(KERNEL_LOG_WARN, "transport stopped: switching to the other one");
    g_iot.excluded_tx = g_iot.tx;
    detach_transport();
    g_iot.prefer_coap = (g_iot.excluded_tx != kTxCoap);
    save_iot_cfg();
    schedule_connect_in(50u);
}

/// Deferred transport.set: unload the other transport and attach the requested one.
void on_tx_action(void*) noexcept
{
    g_iot.tx_action_tid = 0;
    const uint8_t want = g_iot.tx_action_kind;
    if (want == kTxNone || !g_k || !g_k->applet) return;

    g_iot.prefer_coap = (want == kTxCoap);
    char err[48] = {};

    // Drop the current session first so the RPC reply has left the wire.
    if (g_iot.tx != kTxNone && g_iot.tx != want) {
        g_iot.excluded_tx = g_iot.tx;
        const char* old_name = tx_name(g_iot.tx);
        detach_transport();
        if (applet_running(old_name)) (void)g_k->applet->unload(old_name, err, sizeof err);
    } else if (g_iot.tx == want) {
        return;
    }

    if (attach_transport(want)) {
        save_iot_cfg();
        schedule_connect_in(50u);
        report_apps();
    } else {
        on_tx_load_failed();
    }
}

void schedule_tx_action(uint8_t kind, bool restart) noexcept
{
    // Kept for call sites that still pass restart; transport.set uses schedule_transport_set.
    (void)restart;
    schedule_transport_set(kind);
}

void schedule_transport_set(uint8_t kind) noexcept
{
    if (!g_k || !g_k->loop || !g_k->loop->timer_add) return;
    g_iot.tx_action_kind    = kind;
    g_iot.tx_action_restart = false;
    if (g_iot.tx_action_tid > 0 && g_k->loop->timer_cancel) g_k->loop->timer_cancel(g_iot.tx_action_tid);
    // Long enough for the RPC reply to leave through the transport that is about to stop.
    g_iot.tx_action_tid = g_k->loop->timer_add(400u, 0, on_tx_action, nullptr);
}

//--- AppletModule lifecycle ---

int iot_init(const KernelApi* kernel) noexcept
{
    g_k    = kernel;
    g_coap = nullptr;
    g_mqtt = nullptr;
    g_iot  = IotState{};

    if (!g_k || !g_k->config || !g_k->applet || !g_k->loop) return -1;

    load_iot_cfg();

    // The transport saved in cfg/iot.json wins over what autostart started;
    // without a saved choice the running transport is used, as before.
    const uint8_t want = g_iot.tx_from_cfg
                             ? (g_iot.prefer_coap ? kTxCoap : kTxMqtt)
                             : pick_transport();
    if (!attach_transport(want)) {
        const uint8_t other = (want == kTxCoap) ? kTxMqtt : kTxCoap;
        if (!attach_transport(other)) return -2;
    }
    g_iot.prefer_coap = (g_iot.tx == kTxCoap);

    // One transport at a time: stop the idle one so autostart keeps the choice.
    const char* idle = tx_name(g_iot.tx == kTxCoap ? kTxMqtt : kTxCoap);
    if (applet_running(idle)) {
        char err[48] = {};
        (void)g_k->applet->unload(idle, err, sizeof err);
    }

    if (g_k->log && g_k->log->set_sink) {
        g_k->log->set_sink(on_kernel_log, g_iot.log_level, nullptr);
    }

    g_iot.net_up_lid  = g_k->loop->on_event(KERNEL_EVT_NET_UP, on_net_up, nullptr);
    g_iot.app_chg_lid = g_k->loop->on_event(KERNEL_EVT_APP_CHG, on_app_chg, nullptr);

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
        if (g_iot.app_chg_lid > 0 && g_k->loop->off_event) g_k->loop->off_event(g_iot.app_chg_lid);
        if (g_iot.reconnect_tid > 0 && g_k->loop->timer_cancel) g_k->loop->timer_cancel(g_iot.reconnect_tid);
        if (g_iot.reboot_tid > 0 && g_k->loop->timer_cancel) g_k->loop->timer_cancel(g_iot.reboot_tid);
        if (g_iot.tx_action_tid > 0 && g_k->loop->timer_cancel) g_k->loop->timer_cancel(g_iot.tx_action_tid);
        g_iot.app_chg_lid = 0;
        g_iot.tx_action_tid = 0;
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
