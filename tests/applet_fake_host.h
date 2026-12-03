#ifndef TESTS_APPLET_FAKE_HOST_H
#define TESTS_APPLET_FAKE_HOST_H

/**
 * @file applet_fake_host.h
 * @brief A scripted AppletHost for the applet tests.
 *
 * The applets are plain functions over the AppletHost table, which has no context
 * pointer, so the fake keeps its state in one inline object. Each test calls reset()
 * first. The applet sources are compiled into the test that uses them.
 */

#include <cstdint>
#include <cstring>

#include "applet/applet_abi.h"

namespace fake_host {

/// One response the applet sent.
struct Reply {
    int      conn = -1;
    char     status[40] = {};
    char     ctype[64] = {};
    char     enc[16] = {};        ///< Content-Encoding, "" when none.
    uint32_t len = 0;             ///< Announced body length.
    bool     streamed = false;    ///< Sent through respond_file().
    char     body[1024] = {};     ///< Body as it arrived (truncated at capacity).
    uint32_t body_len = 0;        ///< Body bytes actually pulled from the source.
};

/// A file on the fake flash volume.
struct File {
    const char* path;
    const char* data;
    uint32_t    size;
};

struct State {
    // Transport.
    Reply replies[8];
    int   reply_count = 0;
    bool  respond_ok  = true;

    // Inbound request body.
    const uint8_t* in = nullptr;
    uint32_t in_len   = 0;        ///< Bytes the body really holds.
    uint32_t in_pos   = 0;
    int      body_reads = 0;

    // On-board flash files (read side).
    File       files[8] = {};
    int        file_count = 0;
    int        file_opens = 0;
    int        file_closes = 0;
    bool       file_open_now = false;
    const File* open_file = nullptr;

    // Storage writes.
    char     write_name[80] = {};
    int      write_vol = -1;
    uint8_t  written[2048] = {};
    uint32_t written_len = 0;
    int      begins = 0;
    int      commits = 0;
    int      aborts = 0;
    int      formats = 0;
    int      format_vol = -1;
    bool     begin_ok  = true;
    bool     write_ok  = true;
    bool     commit_ok = true;
    bool     format_ok = true;

    // Configuration the core passes in.
    char upload_token[64] = {};

    // Device log lines.
    char logs[8][160] = {};
    int  log_count = 0;

    // Web server side: inbound requests, indicator, link and the applet dispatcher.
    struct Inbound {
        const char*       path = "";
        int               conn = 0;
        AppletRequestInfo info{};
    };
    Inbound  inbound[8] = {};
    int      inbound_count = 0;
    int      inbound_pos   = 0;
    bool     led_on    = false;
    int      led_sets  = 0;
    uint32_t speed     = 460800;
    const char* ssid_text = "";
    const char* ip_text   = "192.168.1.21";
    int      dispatch_calls   = 0;
    bool     dispatch_answers = false;   ///< Whether the dispatcher's applets answer what they are offered.
    struct Offer {
        int      conn = -1;
        char     method[8] = {};
        char     path[64] = {};
        char     token[64] = {};
        char     forwarded_host[64] = {};
        char     real_ip[64] = {};
        uint32_t content_length = 0;
        int      body_accepted = 0;
    };
    Offer offer{};              ///< The last request the dispatcher was offered.
};

inline State s;

inline void reset()
{
    s = State{};
}

inline void add_file(const char* path, const char* data, uint32_t size)
{
    s.files[s.file_count++] = File{path, data, size};
}

/// Body the next request carries: @p len bytes the transport really holds.
inline void set_body(const uint8_t* data, uint32_t len)
{
    s.in     = data;
    s.in_len = len;
    s.in_pos = 0;
}

inline const char* last_log()
{
    return s.log_count > 0 ? s.logs[s.log_count - 1] : "";
}

inline const Reply& reply(int i)
{
    return s.replies[i];
}

// ---- AppletHost functions -----------------------------------------------------

inline int h_respond(int conn, const char* status, const char* ctype, const char* enc,
                     const char* body, uint32_t len)
{
    Reply& r = s.replies[s.reply_count++];
    r.conn = conn;
    std::strncpy(r.status, status, sizeof r.status - 1);
    std::strncpy(r.ctype, ctype, sizeof r.ctype - 1);
    std::strncpy(r.enc, enc ? enc : "", sizeof r.enc - 1);
    r.len = len;
    const uint32_t n = len < sizeof r.body ? len : static_cast<uint32_t>(sizeof r.body);
    std::memcpy(r.body, body, n);
    r.body_len = n;
    return s.respond_ok ? 1 : 0;
}

inline int h_respond_file(int conn, const char* status, const char* ctype, const char* enc,
                          uint32_t len, const AppletFileSource* src)
{
    Reply& r = s.replies[s.reply_count++];
    r.conn = conn;
    r.streamed = true;
    std::strncpy(r.status, status, sizeof r.status - 1);
    std::strncpy(r.ctype, ctype, sizeof r.ctype - 1);
    std::strncpy(r.enc, enc ? enc : "", sizeof r.enc - 1);
    r.len = len;

    // Pull the body the way the transport does: one bounded chunk at a time.
    uint8_t chunk[7];
    uint32_t off = 0;
    while (off < len) {
        const int n = src->read(src->ctx, off, chunk, sizeof chunk);
        if (n <= 0) break;
        for (int i = 0; i < n && off + static_cast<uint32_t>(i) < sizeof r.body; ++i)
            r.body[off + i] = static_cast<char>(chunk[i]);
        off += static_cast<uint32_t>(n);
    }
    r.body_len = off;
    return (s.respond_ok && off == len) ? 1 : 0;
}

inline int h_read_body(int, uint8_t* dst, uint32_t cap, uint32_t)
{
    ++s.body_reads;
    if (s.in_pos >= s.in_len) return 0;
    uint32_t n = s.in_len - s.in_pos;
    if (n > 7) n = 7;                       // hand the body out in small slices
    if (n > cap) n = cap;
    std::memcpy(dst, s.in + s.in_pos, n);
    s.in_pos += n;
    return static_cast<int>(n);
}

inline int h_file_open(AppletVolume vol, const char* path, uint32_t* size)
{
    if (vol != APPLET_VOL_FLASH || s.file_open_now) return 0;
    ++s.file_opens;
    for (int i = 0; i < s.file_count; ++i) {
        if (std::strcmp(s.files[i].path, path) != 0) continue;
        s.open_file = &s.files[i];
        s.file_open_now = true;
        *size = s.files[i].size;
        return 1;
    }
    return 0;
}

inline int h_file_read(AppletVolume vol, uint32_t off, uint8_t* dst, uint32_t cap)
{
    if (vol != APPLET_VOL_FLASH || !s.file_open_now) return -1;
    const File* f = s.open_file;
    if (off >= f->size) return 0;
    uint32_t n = f->size - off;
    if (n > cap) n = cap;
    std::memcpy(dst, f->data + off, n);
    return static_cast<int>(n);
}

inline void h_file_close(AppletVolume)
{
    if (!s.file_open_now) return;
    s.file_open_now = false;
    s.open_file = nullptr;
    ++s.file_closes;
}

inline int h_write_begin(AppletVolume vol, const char* name)
{
    ++s.begins;
    s.write_vol = static_cast<int>(vol);
    std::strncpy(s.write_name, name, sizeof s.write_name - 1);
    s.written_len = 0;
    return s.begin_ok ? 1 : 0;
}

inline int h_write_chunk(AppletVolume, const uint8_t* data, uint32_t len)
{
    if (!s.write_ok || s.written_len + len > sizeof s.written) return 0;
    std::memcpy(s.written + s.written_len, data, len);
    s.written_len += len;
    return 1;
}

inline int h_write_end(AppletVolume)
{
    ++s.commits;
    return s.commit_ok ? 1 : 0;
}

inline void h_write_abort(AppletVolume)
{
    ++s.aborts;
}

inline int h_format(AppletVolume vol)
{
    ++s.formats;
    s.format_vol = static_cast<int>(vol);
    return s.format_ok ? 1 : 0;
}

inline void h_log(const char* msg)
{
    if (s.log_count < 8) {
        std::strncpy(s.logs[s.log_count], msg, sizeof s.logs[0] - 1);
        s.logs[s.log_count][sizeof s.logs[0] - 1] = '\0';
        ++s.log_count;
    }
}

inline uint32_t h_now_ms()
{
    return 0;
}

inline int h_receive(int* conn, char* path, uint32_t cap, AppletRequestInfo* info)
{
    if (s.inbound_pos >= s.inbound_count) return 0;
    const State::Inbound& in = s.inbound[s.inbound_pos++];
    *conn = in.conn;
    std::strncpy(path, in.path, cap - 1);
    path[cap - 1] = '\0';
    *info = in.info;
    return 1;
}

inline int h_led_get()
{
    return s.led_on ? 1 : 0;
}

inline void h_led_set(int on)
{
    s.led_on = on != 0;
    ++s.led_sets;
}

inline uint32_t h_link_speed()
{
    return s.speed;
}

inline const char* h_ssid()
{
    return s.ssid_text;
}

inline const char* h_ip()
{
    return s.ip_text;
}

/// Records the request, then answers it as a site-like applet would, when asked to.
inline int h_dispatch(const AppletRequest* req)
{
    ++s.dispatch_calls;
    s.offer.conn = req->conn_id;
    std::strncpy(s.offer.method, req->method, sizeof s.offer.method - 1);
    std::strncpy(s.offer.path, req->path, sizeof s.offer.path - 1);
    std::strncpy(s.offer.token, req->upload_token, sizeof s.offer.token - 1);
    std::strncpy(s.offer.forwarded_host, req->forwarded_host, sizeof s.offer.forwarded_host - 1);
    std::strncpy(s.offer.real_ip, req->real_ip, sizeof s.offer.real_ip - 1);
    s.offer.content_length = req->content_length;
    s.offer.body_accepted  = req->body_accepted;
    if (!s.dispatch_answers) return 0;
    h_respond(req->conn_id, "200 OK", "text/plain; charset=utf-8", nullptr, "applet", 6);
    return 1;
}

/// The table the core would pass to the applet. The token field follows the fake state.
inline const AppletHost* host()
{
    static AppletHost h{};
    h.abi           = APPLET_ABI;
    h.upload_token  = s.upload_token;
    h.respond       = h_respond;
    h.respond_file  = h_respond_file;
    h.read_body     = h_read_body;
    h.file_open     = h_file_open;
    h.file_read     = h_file_read;
    h.file_close    = h_file_close;
    h.write_begin   = h_write_begin;
    h.write_chunk   = h_write_chunk;
    h.write_end     = h_write_end;
    h.write_abort   = h_write_abort;
    h.format        = h_format;
    h.log           = h_log;
    h.now_ms        = h_now_ms;
    h.receive       = h_receive;
    h.led_get       = h_led_get;
    h.led_set       = h_led_set;
    h.link_speed    = h_link_speed;
    h.ssid          = h_ssid;
    h.ip            = h_ip;
    h.dispatch      = h_dispatch;
    return &h;
}

} // namespace fake_host

#endif // TESTS_APPLET_FAKE_HOST_H
