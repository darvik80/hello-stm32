#include "kernel/uart_loader.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "applet/applet_format.h"
#include "applet_util.h"

namespace kernel {

namespace {

int b64_val(char c) noexcept
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return 26 + (c - 'a');
    if (c >= '0' && c <= '9') return 52 + (c - '0');
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

/// Decode standard base64 into @p dst. Returns decoded byte count, or -1 on error.
int b64_decode(const char* src, uint8_t* dst, size_t cap) noexcept
{
    const size_t len = std::strlen(src);
    if (len == 0 || (len % 4u) != 0) return -1;

    size_t out = 0;
    for (size_t i = 0; i < len; i += 4u) {
        const int a = b64_val(src[i]);
        const int b = b64_val(src[i + 1]);
        const bool pad_c = (src[i + 2] == '=');
        const bool pad_d = (src[i + 3] == '=');
        const int c = pad_c ? 0 : b64_val(src[i + 2]);
        const int d = pad_d ? 0 : b64_val(src[i + 3]);

        if (a < 0 || b < 0 || c < 0 || d < 0) return -1;
        if (pad_c && !pad_d) return -1;
        if ((pad_c || pad_d) && i + 4u != len) return -1;

        const uint32_t triple = (static_cast<uint32_t>(a) << 18)
                              | (static_cast<uint32_t>(b) << 12)
                              | (static_cast<uint32_t>(c) << 6)
                              | static_cast<uint32_t>(d);

        if (out >= cap) return -1;
        dst[out++] = static_cast<uint8_t>((triple >> 16) & 0xFFu);
        if (!pad_c) {
            if (out >= cap) return -1;
            dst[out++] = static_cast<uint8_t>((triple >> 8) & 0xFFu);
        }
        if (!pad_d) {
            if (out >= cap) return -1;
            dst[out++] = static_cast<uint8_t>(triple & 0xFFu);
        }
    }
    return static_cast<int>(out);
}

char* next_tok(char*& p) noexcept
{
    while (*p == ' ' || *p == '\t') ++p;
    if (*p == '\0') return nullptr;
    char* start = p;
    while (*p != '\0' && *p != ' ' && *p != '\t') ++p;
    if (*p != '\0') *p++ = '\0';
    return start;
}

bool parse_vol(const char* s, KernelVolume& out) noexcept
{
    if (!s) return false;
    if (std::strcmp(s, "flash") == 0) { out = KERNEL_VOL_FLASH; return true; }
    if (std::strcmp(s, "sd") == 0)    { out = KERNEL_VOL_CARD;  return true; }
    return false;
}

/// Strict unsigned parse (base 10 or 16). No libc: the loader is linked into uart.app.
bool parse_u32(const char* s, int base, uint32_t& out) noexcept
{
    if (!s || *s == '\0') return false;
    uint64_t v = 0;
    for (const char* p = s; *p != '\0'; ++p) {
        const char c = *p;
        unsigned d = 0;
        if (c >= '0' && c <= '9')      d = static_cast<unsigned>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<unsigned>(c - 'a') + 10u;
        else if (c >= 'A' && c <= 'F') d = static_cast<unsigned>(c - 'A') + 10u;
        else return false;
        if (d >= static_cast<unsigned>(base)) return false;
        v = v * static_cast<unsigned>(base) + d;
        if (v > 0xFFFFFFFFu) return false;
    }
    out = static_cast<uint32_t>(v);
    return true;
}

const char* state_str(KernelAppletState st) noexcept
{
    switch (st) {
    case KERNEL_APP_STOPPED: return "stopped";
    case KERNEL_APP_RUNNING: return "running";
    case KERNEL_APP_FAILED:  return "failed";
    case KERNEL_APP_MISSING: return "missing";
    }
    return "unknown";
}

struct LsCtx {
    char*  buf;
    size_t cap;
    size_t len;
};

int ls_cb(const char* name, uint32_t size, int is_dir, void* raw)
{
    auto* c = static_cast<LsCtx*>(raw);
    if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0) return 1;

    char item[128];
    applet_util::Text t(item, sizeof item);
    if (c->len > 0) t.add(",");
    t.add(name);
    if (is_dir) t.add("/");
    else        t.add(":").add_uint(size);
    if (!t.ok()) return 0;

    const size_t n = t.size();
    if (c->len + n >= c->cap - 2) return 0;
    std::memcpy(c->buf + c->len, item, n);
    c->len += n;
    c->buf[c->len] = '\0';
    return 1;
}

} // namespace

UartLoader::UartLoader(const Hooks& hooks) noexcept
    : hooks_(hooks)
{
}

void UartLoader::reply(const char* text) noexcept
{
    if (!hooks_.tx || !text) return;
    hooks_.tx(text, std::strlen(text), hooks_.ctx);
}

void UartLoader::reply_err(const char* reason) noexcept
{
    char buf[96];
    applet_util::Text t(buf, sizeof buf);
    t.add("!ERR ").add(reason ? reason : "error").add("\n");
    reply(t.c_str());
}

void UartLoader::feed(const uint8_t* data, size_t len) noexcept
{
    for (size_t i = 0; i < len; ++i) {
        feed_char(static_cast<char>(data[i]));
    }
}

void UartLoader::feed_char(char c) noexcept
{
    if (c == '\r') return;
    if (c == '\n') {
        if (line_overflow_) {
            line_overflow_ = false;
            line_len_ = 0;
            reply_err("line too long");
            return;
        }
        line_[line_len_] = '\0';
        line_len_ = 0;
        if (line_[0] == '!') {
            handle_line(line_);
        }
        return;
    }

    if (line_overflow_) return;
    if (line_len_ + 1 >= kLineCap) {
        line_overflow_ = true;
        return;
    }
    line_[line_len_++] = c;
}

void UartLoader::handle_line(char* line) noexcept
{
    char* p = line;
    char* cmd = next_tok(p);
    if (!cmd) return;
    // Command names are case-insensitive: "!ping" is "!PING". Arguments keep their case
    // because paths on the volume are case-sensitive.
    for (char* c = cmd; *c; ++c) {
        if (*c >= 'a' && *c <= 'z') *c = static_cast<char>(*c - 'a' + 'A');
    }

    if (std::strcmp(cmd, "!PING") == 0) {
        reply("!OK PONG\n");
    } else if (std::strcmp(cmd, "!PUT") == 0) {
        cmd_put(p);
    } else if (std::strcmp(cmd, "!D") == 0) {
        cmd_data(p);
    } else if (std::strcmp(cmd, "!END") == 0) {
        cmd_end();
    } else if (std::strcmp(cmd, "!ABORT") == 0) {
        cmd_abort(true);
    } else if (std::strcmp(cmd, "!RM") == 0) {
        cmd_rm(p);
    } else if (std::strcmp(cmd, "!LS") == 0) {
        cmd_ls(p);
    } else if (std::strcmp(cmd, "!APPS") == 0) {
        cmd_apps();
    } else if (std::strcmp(cmd, "!START") == 0) {
        cmd_start(p);
    } else if (std::strcmp(cmd, "!STOP") == 0) {
        cmd_stop(p);
    } else if (std::strcmp(cmd, "!BOOT") == 0) {
        cmd_boot(p);
    } else if (std::strcmp(cmd, "!WIFI") == 0) {
        cmd_wifi(p);
    } else if (std::strcmp(cmd, "!REBOOT") == 0) {
        reply("!OK\n");
        if (hooks_.reboot) hooks_.reboot(hooks_.ctx);
    } else {
        reply_err("unknown command");
    }
}

void UartLoader::cmd_ls(char* args) noexcept
{
    if (!hooks_.fs || !hooks_.fs->list_dir) {
        reply_err("fs unavailable");
        return;
    }
    KernelVolume vol = KERNEL_VOL_FLASH;
    if (!parse_vol(next_tok(args), vol)) {
        reply_err("bad volume");
        return;
    }
    const char* dir = next_tok(args);
    if (!dir) dir = "";

    char buf[256];
    LsCtx ctx{buf, sizeof buf, 0};
    buf[0] = '\0';
    if (!hooks_.fs->list_dir(vol, dir, ls_cb, &ctx)) {
        reply_err("list failed");
        return;
    }
    char out[272];
    applet_util::Text t(out, sizeof out);
    t.add("!OK ").add(buf).add("\n");
    reply(t.c_str());
}

void UartLoader::cmd_put(char* args) noexcept
{
    if (!hooks_.fs || !hooks_.fs->write_begin) {
        reply_err("fs unavailable");
        return;
    }
    if (tx_active_) {
        cmd_abort(false);
    }

    KernelVolume vol = KERNEL_VOL_FLASH;
    const char* vol_s  = next_tok(args);
    const char* path   = next_tok(args);
    const char* size_s = next_tok(args);
    const char* crc_s  = next_tok(args);

    uint32_t size = 0;
    uint32_t crc  = 0;
    if (!parse_vol(vol_s, vol) || !path || !parse_u32(size_s, 10, size) ||
        !parse_u32(crc_s, 16, crc)) {
        reply_err("usage: !PUT <flash|sd> <path> <size> <crc32>");
        return;
    }

    if (!hooks_.fs->write_begin(vol, path)) {
        reply_err("write_begin failed");
        return;
    }

    tx_active_     = true;
    tx_vol_        = vol;
    tx_expected_   = size;
    tx_received_   = 0;
    tx_expect_crc_ = crc;
    tx_crc_state_  = 0xFFFFFFFFu;
    tx_next_seq_   = 0;
    if (hooks_.set_quiet) hooks_.set_quiet(true, hooks_.ctx);
    reply("!OK READY\n");
}

void UartLoader::cmd_data(char* args) noexcept
{
    if (!tx_active_) {
        reply_err("no active transfer");
        return;
    }

    const char* seq_s = next_tok(args);
    const char* crc_s = next_tok(args);
    const char* b64   = next_tok(args);

    uint32_t seq = 0;
    uint32_t chunk_crc = 0;
    if (!parse_u32(seq_s, 10, seq) || !parse_u32(crc_s, 16, chunk_crc) || !b64) {
        reply_err("bad data frame");
        return;
    }
    if (seq != tx_next_seq_) {
        reply_err("unexpected sequence");
        return;
    }

    uint8_t raw[kChunkMax];
    const int n = b64_decode(b64, raw, sizeof raw);
    if (n <= 0) {
        reply_err("bad base64");
        return;
    }
    if (applet::crc32(raw, static_cast<size_t>(n)) != chunk_crc) {
        reply_err("chunk crc mismatch");
        return;
    }
    if (tx_received_ + static_cast<uint32_t>(n) > tx_expected_) {
        reply_err("size overflow");
        return;
    }
    if (!hooks_.fs->write_chunk(tx_vol_, raw, static_cast<uint32_t>(n))) {
        cmd_abort(false);
        reply_err("write_chunk failed");
        return;
    }

    tx_crc_state_ = applet::crc32_update(tx_crc_state_, raw, static_cast<size_t>(n));
    tx_received_ += static_cast<uint32_t>(n);
    ++tx_next_seq_;

    char out[32];
    applet_util::Text t(out, sizeof out);
    t.add("!OK ").add_uint(seq).add("\n");
    reply(t.c_str());
}

void UartLoader::cmd_end() noexcept
{
    if (!tx_active_) {
        reply_err("no active transfer");
        return;
    }

    const uint32_t actual_crc = ~tx_crc_state_;
    const bool size_ok = (tx_received_ == tx_expected_);
    const bool crc_ok  = (actual_crc == tx_expect_crc_);

    tx_active_ = false;
    if (hooks_.set_quiet) hooks_.set_quiet(false, hooks_.ctx);

    if (!size_ok || !crc_ok) {
        hooks_.fs->write_abort(tx_vol_);
        reply_err(!size_ok ? "size mismatch" : "file crc mismatch");
        return;
    }

    if (!hooks_.fs->write_end(tx_vol_)) {
        hooks_.fs->write_abort(tx_vol_);
        reply_err("write_end failed");
        return;
    }

    char out[48];
    applet_util::Text t(out, sizeof out);
    t.add("!OK STORED ").add_uint(tx_received_).add("\n");
    reply(t.c_str());
}

void UartLoader::cmd_abort(bool send_reply) noexcept
{
    if (tx_active_) {
        tx_active_ = false;
        if (hooks_.fs && hooks_.fs->write_abort) hooks_.fs->write_abort(tx_vol_);
        if (hooks_.set_quiet) hooks_.set_quiet(false, hooks_.ctx);
    }
    if (send_reply) reply("!OK ABORTED\n");
}

void UartLoader::cmd_rm(char* args) noexcept
{
    if (!hooks_.fs || !hooks_.fs->remove) {
        reply_err("fs unavailable");
        return;
    }
    KernelVolume vol = KERNEL_VOL_FLASH;
    const char* vol_s = next_tok(args);
    const char* path  = next_tok(args);
    if (!parse_vol(vol_s, vol) || !path) {
        reply_err("usage: !RM <flash|sd> <path>");
        return;
    }
    if (!hooks_.fs->remove(vol, path)) {
        reply_err("remove failed");
        return;
    }
    reply("!OK\n");
}

void UartLoader::cmd_apps() noexcept
{
    if (!hooks_.applet || !hooks_.applet->count || !hooks_.applet->info) {
        reply_err("applet api unavailable");
        return;
    }
    char out[272];
    applet_util::Text t(out, sizeof out);
    t.add("!OK ");
    bool first = true;
    const uint32_t count = hooks_.applet->count();
    for (uint32_t i = 0; i < count; ++i) {
        KernelAppletStatus st{};
        if (!hooks_.applet->info(i, &st)) continue;
        if (!first) t.add(",");
        first = false;
        t.add(st.name).add("=").add(state_str(st.state));
    }
    t.add("\n");
    reply(t.c_str());
}

void UartLoader::cmd_start(char* args) noexcept
{
    if (!hooks_.applet || !hooks_.applet->load) {
        reply_err("applet api unavailable");
        return;
    }
    const char* name = next_tok(args);
    if (!name) { reply_err("usage: !START <name>"); return; }
    char err[64] = "";
    if (!hooks_.applet->load(name, err, sizeof err)) {
        reply_err(err[0] ? err : "load failed");
        return;
    }
    reply("!OK\n");
}

void UartLoader::cmd_stop(char* args) noexcept
{
    if (!hooks_.applet || !hooks_.applet->unload) {
        reply_err("applet api unavailable");
        return;
    }
    const char* name = next_tok(args);
    if (!name) { reply_err("usage: !STOP <name>"); return; }
    char err[64] = "";
    if (!hooks_.applet->unload(name, err, sizeof err)) {
        reply_err(err[0] ? err : "unload failed");
        return;
    }
    reply("!OK\n");
}

void UartLoader::cmd_boot(char* args) noexcept
{
    if (!hooks_.boot) {
        reply_err("boot control unavailable");
        return;
    }
    const char* arg = next_tok(args);
    char out[96] = "";
    if (!hooks_.boot(arg ? arg : "", out, sizeof out, hooks_.ctx)) {
        reply_err(out[0] ? out : "boot command failed");
        return;
    }
    char line[128];
    applet_util::Text t(line, sizeof line);
    t.add("!OK ").add(out).add("\n");
    reply(t.c_str());
}

void UartLoader::cmd_wifi(char* args) noexcept
{
    if (!hooks_.wifi) {
        reply_err("wifi control unavailable");
        return;
    }
    const char* arg = next_tok(args);
    char out[256] = "";
    if (!hooks_.wifi(arg ? arg : "", out, sizeof out, hooks_.ctx)) {
        reply_err(out[0] ? out : "wifi command failed");
        return;
    }
    reply(out);
}

} // namespace kernel
