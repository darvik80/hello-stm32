/**
 * @file store_applet.cpp
 * @brief Applet "store" (ABI 4): streams uploads (PUT) and volume formats (POST) into LittleFS.
 *
 * Depends on the `http` applet (`http.v1`), `kernel.fs`, and `kernel.config` (upload token).
 *
 *   PUT  /flash/<name>   -> atomic write to on-board SPI flash
 *   PUT  /fs/<name>      -> atomic write to microSD
 *   POST /format/flash   -> erase and format on-board flash
 *   POST /format/fs      -> erase and format microSD
 */

#include <cstdint>
#include <cstring>

#include "applet_util.h"
#include "http/http_api.h"
#include "kernel/kernel_api.h"
#include "web/file_name.h"

namespace {

constexpr uint32_t kMaxUploadBytes = 512u * 1024u;
constexpr size_t   kNameCap        = 64u;

const KernelApi* g_k    = nullptr;
const HttpApi*   g_http = nullptr;

HttpHandlerId g_h_put_flash = 0;
HttpHandlerId g_h_put_card  = 0;
HttpHandlerId g_h_fmt_flash = 0;
HttpHandlerId g_h_fmt_card  = 0;

// One upload in flight at a time (matches LittleFS single write stream per volume).
struct ActiveUpload {
    bool         active   = false;
    HttpConnId   conn     = -1;
    KernelVolume vol      = KERNEL_VOL_FLASH;
    uint32_t     written  = 0;
    char         name[kNameCap]{};
} g_up{};

void log_line(KernelLogLevel lvl, const char* msg) noexcept
{
    if (g_k && g_k->log && g_k->log->write) {
        g_k->log->write(lvl, "store", msg);
    }
}

void reply_text(HttpConnId conn, const char* status, const char* text) noexcept
{
    g_http->respond(conn, status, "text/plain; charset=utf-8", nullptr,
                    text, static_cast<uint32_t>(std::strlen(text)));
}

bool check_token(const HttpRequest* req) noexcept
{
    const char* expect = (g_k && g_k->config && g_k->config->upload_token)
                         ? g_k->config->upload_token() : "";
    if (!expect || expect[0] == '\0') {
        reply_text(req->conn, "503 Service Unavailable", "uploads disabled\n");
        return false;
    }
    if (!req->upload_token || !applet_util::same_token(req->upload_token, expect)) {
        reply_text(req->conn, "401 Unauthorized", "unauthorized\n");
        return false;
    }
    return true;
}

HttpHeaderAction on_put_headers(const HttpRequest* req, void* raw_vol)
{
    if (!check_token(req)) return HTTP_HANDLED;

    const KernelVolume vol = (raw_vol != nullptr) ? KERNEL_VOL_FLASH : KERNEL_VOL_CARD;
    const char* prefix     = (vol == KERNEL_VOL_FLASH) ? "/flash/" : "/fs/";
    const size_t plen      = std::strlen(prefix);
    const char* rel        = req->path + plen;

    if (!valid_file_name(rel) || std::strlen(rel) >= kNameCap) {
        reply_text(req->conn, "400 Bad Request", "bad file name\n");
        return HTTP_HANDLED;
    }
    if (req->content_length > kMaxUploadBytes) {
        reply_text(req->conn, "413 Payload Too Large", "file too large\n");
        return HTTP_HANDLED;
    }
    if (g_up.active) {
        reply_text(req->conn, "503 Service Unavailable", "another upload is in progress\n");
        return HTTP_HANDLED;
    }
    if (!g_k->fs->write_begin(vol, rel)) {
        reply_text(req->conn, "500 Internal Server Error", "write_begin failed\n");
        return HTTP_HANDLED;
    }

    g_up.active  = true;
    g_up.conn    = req->conn;
    g_up.vol     = vol;
    g_up.written = 0;
    std::memcpy(g_up.name, rel, std::strlen(rel) + 1);
    return HTTP_READ_BODY;
}

int on_put_body(HttpConnId conn, const uint8_t* data, uint32_t len, void*)
{
    if (!g_up.active || g_up.conn != conn) return 0;
    if (!g_k->fs->write_chunk(g_up.vol, data, len)) {
        g_k->fs->write_abort(g_up.vol);
        g_up.active = false;
        reply_text(conn, "500 Internal Server Error", "write_chunk failed\n");
        return 0;
    }
    g_up.written += len;
    return 1;
}

void on_put_complete(HttpConnId conn, void*)
{
    if (!g_up.active || g_up.conn != conn) return;
    g_up.active = false;

    if (!g_k->fs->write_end(g_up.vol)) {
        g_k->fs->write_abort(g_up.vol);
        reply_text(conn, "500 Internal Server Error", "write_end failed\n");
        return;
    }

    char msg[128];
    applet_util::Text t(msg, sizeof msg);
    t.add("stored ").add(g_up.name).add(" (").add_uint(g_up.written).add(" bytes)\n");
    reply_text(conn, "201 Created", msg);
    log_line(KERNEL_LOG_INFO, msg);
}

void on_put_abort(HttpConnId conn, void*)
{
    if (!g_up.active || g_up.conn != conn) return;
    g_k->fs->write_abort(g_up.vol);
    g_up.active = false;
    log_line(KERNEL_LOG_WARN, "upload aborted (client disconnected)");
}

HttpHeaderAction on_format_headers(const HttpRequest* req, void* raw_vol)
{
    if (!check_token(req)) return HTTP_HANDLED;
    if (g_up.active) {
        reply_text(req->conn, "503 Service Unavailable", "upload in progress\n");
        return HTTP_HANDLED;
    }
    const KernelVolume vol = (raw_vol != nullptr) ? KERNEL_VOL_FLASH : KERNEL_VOL_CARD;
    if (!g_k->fs->format(vol)) {
        reply_text(req->conn, "500 Internal Server Error", "format failed\n");
        return HTTP_HANDLED;
    }
    reply_text(req->conn, "200 OK", "formatted\n");
    log_line(KERNEL_LOG_WARN, vol == KERNEL_VOL_FLASH ? "flash formatted" : "card formatted");
    return HTTP_HANDLED;
}

const char* const kDeps[] = {"http"};

int mod_init(const KernelApi* k)
{
    if (!k || !k->fs || !k->config || !k->applet) return -1;
    g_http = static_cast<const HttpApi*>(k->applet->get_function("http", HTTP_API_NAME));
    if (!g_http) return -2;
    g_k = k;
    g_up = ActiveUpload{};

    HttpHandler put_flash{on_put_headers, on_put_body, on_put_complete, on_put_abort, reinterpret_cast<void*>(1)};
    HttpHandler put_card{on_put_headers, on_put_body, on_put_complete, on_put_abort, nullptr};
    HttpHandler fmt_flash{on_format_headers, nullptr, nullptr, nullptr, reinterpret_cast<void*>(1)};
    HttpHandler fmt_card{on_format_headers, nullptr, nullptr, nullptr, nullptr};

    g_h_put_flash = g_http->register_handler("PUT",  "/flash/",      &put_flash);
    g_h_put_card  = g_http->register_handler("PUT",  "/fs/",         &put_card);
    g_h_fmt_flash = g_http->register_handler("POST", "/format/flash",&fmt_flash);
    g_h_fmt_card  = g_http->register_handler("POST", "/format/fs",   &fmt_card);

    if (!g_h_put_flash || !g_h_put_card || !g_h_fmt_flash || !g_h_fmt_card) {
        return -3;
    }
    return 0;
}

void mod_deinit()
{
    if (g_up.active && g_k && g_k->fs) {
        g_k->fs->write_abort(g_up.vol);
        g_up.active = false;
    }
    if (g_http) {
        if (g_h_put_flash > 0) g_http->unregister_handler(g_h_put_flash);
        if (g_h_put_card  > 0) g_http->unregister_handler(g_h_put_card);
        if (g_h_fmt_flash > 0) g_http->unregister_handler(g_h_fmt_flash);
        if (g_h_fmt_card  > 0) g_http->unregister_handler(g_h_fmt_card);
    }
    g_h_put_flash = g_h_put_card = g_h_fmt_flash = g_h_fmt_card = 0;
    g_http = nullptr;
    g_k    = nullptr;
}

} // namespace

#ifndef APPLET_MODULE_SYMBOL
#define APPLET_MODULE_SYMBOL applet_info
#endif

extern const AppletModule APPLET_MODULE_SYMBOL;
__attribute__((used, section(".applet_info")))
const AppletModule APPLET_MODULE_SYMBOL = {
    KERNEL_ABI,
    "store",
    KERNEL_VERSION(1, 0, 0),
    kDeps,
    1,
    mod_init,
    mod_deinit,
    nullptr,
};
