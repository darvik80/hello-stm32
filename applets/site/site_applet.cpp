/**
 * @file site_applet.cpp
 * @brief Applet "site" (ABI 4): serves static web site files from /flash/site/.
 *
 * Depends on the `http` applet (via `http.v1`) and the kernel's `fs` API.
 *   GET /          -> site/index.html (or .gz)
 *   GET /<name>    -> site/<name> (or .gz)
 * Missing files return HTTP_DECLINE so `http` answers its 404 page.
 */

#include <cstdint>
#include <cstring>

#include "applet_util.h"
#include "http/http_api.h"
#include "kernel/kernel_api.h"
#include "web/file_name.h"
#include "web/static_files.h"
#include "web/assets/not_found_page.h"

namespace {

constexpr char   kSiteDir[]   = "site/";
constexpr char   kGzSuffix[]  = ".gz";
constexpr char   kHomePage[]  = "index.html";
constexpr char   k404Raw[]    = "site/404.html";
constexpr char   k404Gz[]     = "site/404.html.gz";
constexpr size_t kPathCap     = 64;

const KernelApi* g_k       = nullptr;
const HttpApi*   g_http    = nullptr;
HttpHandlerId    g_handler = 0;

int read_site_file(void*, uint32_t off, uint8_t* dst, uint32_t cap)
{
    return g_k->fs->read_at(KERNEL_VOL_FLASH, off, dst, cap);
}

HttpHeaderAction on_get(const HttpRequest* req, void*)
{
    if (!req || !req->path || req->path[0] != '/') return HTTP_DECLINE;

    const char* rel = (req->path[1] == '\0') ? kHomePage : req->path + 1;
    if (!valid_file_name(rel)) return HTTP_DECLINE;

    const size_t rel_len = std::strlen(rel);
    const size_t dir_len = sizeof(kSiteDir) - 1;
    if (dir_len + rel_len + sizeof(kGzSuffix) >= kPathCap) return HTTP_DECLINE;

    char raw[kPathCap];
    std::memcpy(raw, kSiteDir, dir_len);
    std::memcpy(raw + dir_len, rel, rel_len + 1);

    char gz[kPathCap];
    std::memcpy(gz, raw, dir_len + rel_len);
    std::memcpy(gz + dir_len + rel_len, kGzSuffix, sizeof kGzSuffix);

    uint32_t    size     = 0;
    const char* encoding = nullptr;
    if (g_k->fs->open_read(KERNEL_VOL_FLASH, raw, &size)) {
        encoding = static_files::has_gz_suffix(rel) ? "gzip" : nullptr;
    } else if (g_k->fs->open_read(KERNEL_VOL_FLASH, gz, &size)) {
        encoding = "gzip";
    } else {
        // Serve custom /flash/site/404.html(.gz) if present, else built-in HTML 404.
        if (g_k->fs->open_read(KERNEL_VOL_FLASH, k404Raw, &size)) {
            HttpStreamSource src{nullptr, read_site_file};
            g_http->respond_stream(req->conn, "404 Not Found", "text/html; charset=utf-8",
                                   nullptr, size, &src);
            g_k->fs->close_read(KERNEL_VOL_FLASH);
        } else if (g_k->fs->open_read(KERNEL_VOL_FLASH, k404Gz, &size)) {
            HttpStreamSource src{nullptr, read_site_file};
            g_http->respond_stream(req->conn, "404 Not Found", "text/html; charset=utf-8",
                                   "gzip", size, &src);
            g_k->fs->close_read(KERNEL_VOL_FLASH);
        } else {
            g_http->respond(req->conn, "404 Not Found", "text/html; charset=utf-8",
                            "gzip", reinterpret_cast<const char*>(not_found_page::data),
                            not_found_page::size);
        }
        return HTTP_HANDLED;
    }

    HttpStreamSource src{nullptr, read_site_file};
    const int sent = g_http->respond_stream(req->conn, "200 OK",
                                            static_files::content_type_for(rel), encoding,
                                            size, &src);
    g_k->fs->close_read(KERNEL_VOL_FLASH);

    if (!sent && g_k->log && g_k->log->write) {
        char msg[96];
        applet_util::Text t(msg, sizeof msg);
        t.add("send failed: ").add(req->path);
        g_k->log->write(KERNEL_LOG_WARN, "site", msg);
    }
    return HTTP_HANDLED;
}

const char* const kDeps[] = {"http"};

int mod_init(const KernelApi* k)
{
    if (!k || !k->fs || !k->applet) return -1;
    g_http = static_cast<const HttpApi*>(k->applet->get_function("http", HTTP_API_NAME));
    if (!g_http) return -2;
    g_k = k;

    HttpHandler h{};
    h.on_headers = on_get;
    g_handler = g_http->register_handler("GET", "/", &h);
    return g_handler > 0 ? 0 : -3;
}

void mod_deinit()
{
    if (g_http && g_handler > 0) {
        g_http->unregister_handler(g_handler);
        g_handler = 0;
    }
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
    "site",
    KERNEL_VERSION(1, 0, 0),
    kDeps,
    1,
    mod_init,
    mod_deinit,
    nullptr,
};
