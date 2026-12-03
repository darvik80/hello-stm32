/**
 * @file store_applet.cpp
 * @brief Applet "store": file upload and volume format over HTTP.
 *
 *   PUT  /fs/<path>, /flash/<path>                  upload a file (X-Upload-Token)
 *   POST /fs/format?confirm=ERASE, /flash/format?confirm=ERASE   format a volume
 *
 * The body is streamed through a small buffer in the applet's own memory, so a file
 * of up to 1 MiB never needs to fit in RAM. The core owns the volumes; this applet
 * only drives them through the AppletHost calls.
 */

#include <cstdint>
#include <cstring>

#include "applet/applet_abi.h"
#include "applet_util.h"
#include "web/file_name.h"

namespace {

constexpr uint32_t kMaxUploadBytes = 1024u * 1024u;  ///< Refused before touching storage.
constexpr uint32_t kBodyWaitMs     = 3000;           ///< Longest wait for the next body bytes.
constexpr size_t   kPathCap        = 64;             ///< Request path buffer, NUL included.
constexpr char     kConfirm[]      = "format?confirm=ERASE";
constexpr char     kTextType[]     = "text/plain; charset=utf-8";

/// Body chunk between the transport and the volume. Lives in the applet's .bss.
uint8_t g_chunk[512];

struct Area {
    AppletVolume vol;
    const char*  rest;   ///< Path after the area prefix.
};

/// Split "/fs/<rest>" or "/flash/<rest>". False for any other path.
bool split_area(const char* path, Area& out) noexcept
{
    if (std::strncmp(path, "/fs/", 4) == 0) {
        out = {APPLET_VOL_CARD, path + 4};
        return true;
    }
    if (std::strncmp(path, "/flash/", 7) == 0) {
        out = {APPLET_VOL_FLASH, path + 7};
        return true;
    }
    return false;
}

bool is(const char* a, const char* b) noexcept
{
    return a && b && std::strcmp(a, b) == 0;
}

/// Send a plain-text answer and log its status line.
void answer(const AppletHost* host, const AppletRequest* req, const char* status,
            const char* text)
{
    host->respond(req->conn_id, status, kTextType, nullptr, text,
                  static_cast<uint32_t>(std::strlen(text)));

    char line[128];
    applet_util::Text t(line, sizeof line);
    t.add(req->method).add(" ").add(req->path).add(" -> ").add(status);
    host->log(line);
}

/// Authorise a request; answers 403/401 and returns false when it is refused.
bool authorise(const AppletHost* host, const AppletRequest* req)
{
    if (!host->upload_token || host->upload_token[0] == '\0') {
        answer(host, req, "403 Forbidden", "uploads are disabled\n");
        return false;
    }
    if (!applet_util::same_token(req->upload_token ? req->upload_token : "", host->upload_token)) {
        answer(host, req, "401 Unauthorized", "missing or wrong X-Upload-Token\n");
        return false;
    }
    return true;
}

void put_file(const AppletHost* host, const AppletRequest* req, const Area& area)
{
    if (!authorise(host, req))
        return;
    if (std::strlen(req->path) >= kPathCap - 1) {
        answer(host, req, "400 Bad Request", "path is too long\n");
        return;
    }
    if (!valid_file_name(area.rest)) {
        answer(host, req, "400 Bad Request",
               "file name: segments of [A-Za-z0-9._-], no '.', '..' or empty parts\n");
        return;
    }
    if (req->content_length == 0) {
        answer(host, req, "411 Length Required", "Content-Length is required\n");
        return;
    }
    if (req->content_length > kMaxUploadBytes) {
        answer(host, req, "413 Payload Too Large", "file is larger than 1 MiB\n");
        return;
    }
    if (!req->body_accepted) {
        answer(host, req, "503 Service Unavailable", "another upload is in progress, retry\n");
        return;
    }
    if (!host->write_begin(area.vol, area.rest)) {
        answer(host, req, "500 Internal Server Error", "cannot create the file\n");
        return;
    }

    const uint32_t total = req->content_length;
    uint32_t       got   = 0;
    bool           read_ok  = true;
    bool           write_ok = true;
    while (read_ok && write_ok && got < total) {
        uint32_t want = total - got;
        if (want > sizeof g_chunk) want = static_cast<uint32_t>(sizeof g_chunk);
        const int n = host->read_body(req->conn_id, g_chunk, want, kBodyWaitMs);
        if (n <= 0) {
            read_ok = false;
            break;
        }
        if (!host->write_chunk(area.vol, g_chunk, static_cast<uint32_t>(n))) {
            write_ok = false;
            break;
        }
        got += static_cast<uint32_t>(n);
    }

    if (read_ok && write_ok && host->write_end(area.vol)) {
        char msg[96];
        applet_util::Text t(msg, sizeof msg);
        t.add("stored ").add(area.rest).add(" (").add_uint(got).add(" bytes)\n");
        answer(host, req, "201 Created", msg);
        return;
    }

    host->write_abort(area.vol);
    if (!read_ok)
        answer(host, req, "408 Request Timeout", "body ended early or timed out\n");
    else
        answer(host, req, "500 Internal Server Error", "storage error\n");
}

void post_format(const AppletHost* host, const AppletRequest* req, const Area& area)
{
    if (!authorise(host, req))
        return;
    if (!is(area.rest, kConfirm)) {
        answer(host, req, "400 Bad Request",
               "formatting erases the volume: add ?confirm=ERASE\n");
        return;
    }
    if (!host->format(area.vol)) {
        answer(host, req, "500 Internal Server Error", "format failed\n");
        return;
    }
    answer(host, req, "200 OK", "formatted, volume is empty\n");
}

int claims(const AppletRequest* req)
{
    Area area{};
    if (!req->method || !req->path || !split_area(req->path, area))
        return 0;
    return (is(req->method, "PUT") || is(req->method, "POST")) ? 1 : 0;
}

int handle(const AppletHost* host, const AppletRequest* req)
{
    Area area{};
    if (!split_area(req->path, area))
        return 0;

    if (is(req->method, "PUT")) {
        put_file(host, req, area);
        return 1;
    }
    if (is(req->method, "POST") && std::strncmp(area.rest, "format", 6) == 0) {
        post_format(host, req, area);
        return 1;
    }
    return 0;
}

} // namespace

// The core finds the entry table at the start of the image (section .applet_info).
__attribute__((used, section(".applet_info")))
const AppletInfo applet_info = {APPLET_ABI, "store", claims, handle, nullptr, 0, nullptr, 0, nullptr};
