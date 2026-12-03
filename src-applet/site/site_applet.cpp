/**
 * @file site_applet.cpp
 * @brief Applet "site": serves the web site from /flash/site/.
 *
 * GET /          -> site/index.html
 * GET /<name>    -> site/<name>, else site/<name>.gz (sent with Content-Encoding: gzip)
 *
 * Anything it does not find is left to the core, which answers the 404 page.
 */

#include <cstdint>
#include <cstring>

#include "applet/applet_abi.h"
#include "applet_util.h"
#include "web/file_name.h"
#include "web/static_files.h"

namespace {

constexpr char   kSiteDir[] = "site/";
constexpr char   kGzSuffix[] = ".gz";
constexpr char   kHomePage[] = "index.html";
constexpr size_t kPathCap    = 64;   ///< Same limit as the on-board volume's path buffer.

/// File source callback: pulls bytes from the file the core has open.
int read_site_file(void* ctx, uint32_t off, uint8_t* dst, uint32_t cap)
{
    const AppletHost* host = static_cast<const AppletHost*>(ctx);
    return host->file_read(APPLET_VOL_FLASH, off, dst, cap);
}

bool is_get(const AppletRequest* req) noexcept
{
    return req->method && std::strcmp(req->method, "GET") == 0;
}

int claims(const AppletRequest* req)
{
    return (is_get(req) && req->path && req->path[0] == '/') ? 1 : 0;
}

int handle(const AppletHost* host, const AppletRequest* req)
{
    const char* url = req->path;
    const char* rel = (url[1] == '\0') ? kHomePage : url + 1;
    if (!valid_file_name(rel))
        return 0;

    const size_t rel_len = std::strlen(rel);
    const size_t dir_len = sizeof kSiteDir - 1;
    if (dir_len + rel_len + sizeof kGzSuffix >= kPathCap)
        return 0;

    char raw[kPathCap];
    std::memcpy(raw, kSiteDir, dir_len);
    std::memcpy(raw + dir_len, rel, rel_len + 1);

    char gz[kPathCap];
    std::memcpy(gz, raw, dir_len + rel_len);
    std::memcpy(gz + dir_len + rel_len, kGzSuffix, sizeof kGzSuffix);

    uint32_t    size     = 0;
    const char* encoding = nullptr;
    if (host->file_open(APPLET_VOL_FLASH, raw, &size)) {
        // A file stored as "<name>.gz" is gzip bytes, whatever its URL says.
        encoding = static_files::has_gz_suffix(rel) ? "gzip" : nullptr;
    } else if (host->file_open(APPLET_VOL_FLASH, gz, &size)) {
        encoding = "gzip";
    } else {
        return 0;
    }

    AppletFileSource src{};
    src.ctx  = const_cast<AppletHost*>(host);
    src.read = read_site_file;

    const int sent = host->respond_file(req->conn_id, "200 OK",
                                        static_files::content_type_for(rel), encoding,
                                        size, &src);
    host->file_close(APPLET_VOL_FLASH);

    if (!sent) {
        char msg[96];
        applet_util::Text t(msg, sizeof msg);
        t.add("send failed: ").add(req->path);
        host->log(msg);
    }
    return 1;
}

} // namespace

// The core finds the entry table at the start of the image (section .applet_info).
__attribute__((used, section(".applet_info")))
const AppletInfo applet_info = {APPLET_ABI, "site", claims, handle, nullptr, 0, nullptr, 0, nullptr};
