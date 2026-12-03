#include "applet/applet_host.h"

#include "applet/applet_abi.h"
#include "log.h"
#include "storage/card_fs.h"
#include "storage/flash_fs.h"

#ifndef WEB_UPLOAD_TOKEN
#define WEB_UPLOAD_TOKEN ""
#endif

namespace {

WebTransport* s_transport = nullptr;
OS::TMutex    g_volume_mutex;

/**
 * True while an applet holds a file open on the on-board flash. The flash volume
 * has one read handle, so the lock stays taken from file_open() to file_close().
 * Only the HTTP process opens files, so this flag needs no further guard.
 */
bool s_session = false;

/// Takes the volume lock for one operation, unless a file session already holds it.
class VolumeGuard {
public:
    VolumeGuard() noexcept : held_(!s_session)
    {
        if (held_) g_volume_mutex.lock();
    }
    ~VolumeGuard()
    {
        if (held_) g_volume_mutex.unlock();
    }
    VolumeGuard(const VolumeGuard&) = delete;
    VolumeGuard& operator=(const VolumeGuard&) = delete;

private:
    bool held_;
};

/// Adapts an applet's file source to the transport's BodyReader.
class FileSourceReader final : public BodyReader {
public:
    explicit FileSourceReader(const AppletFileSource& src) noexcept : src_(src) {}
    int read(uint32_t off, uint8_t* dst, uint32_t cap) override
    {
        return src_.read(src_.ctx, off, dst, cap);
    }

private:
    const AppletFileSource& src_;
};

// ---- transport ----------------------------------------------------------------

int h_respond(int conn, const char* status, const char* ctype, const char* enc,
              const char* body, uint32_t len)
{
    if (!s_transport) return 0;
    return s_transport->respond(conn, status, ctype, enc, body, len) ? 1 : 0;
}

int h_respond_file(int conn, const char* status, const char* ctype, const char* enc,
                   uint32_t len, const AppletFileSource* src)
{
    if (!s_transport || !src || !src->read) return 0;
    FileSourceReader reader(*src);
    return s_transport->respond_stream(conn, status, ctype, enc, len, reader) ? 1 : 0;
}

int h_read_body(int conn, uint8_t* dst, uint32_t cap, uint32_t timeout_ms)
{
    if (!s_transport) return -1;
    return s_transport->read_body(conn, dst, cap, timeout_ms);
}

// ---- volumes ------------------------------------------------------------------
// Applets read files from the on-board flash only (the site). Writes go to either
// volume through the streamed-write calls.

int h_file_open(AppletVolume vol, const char* path, uint32_t* size)
{
    if (vol != APPLET_VOL_FLASH || !path || !size || s_session) return 0;
    g_volume_mutex.lock();
    uint32_t s = 0;
    if (!flashfs::volume().open_read(path, s)) {
        g_volume_mutex.unlock();
        return 0;
    }
    s_session = true;
    *size = s;
    return 1;
}

int h_file_read(AppletVolume vol, uint32_t off, uint8_t* dst, uint32_t cap)
{
    if (vol != APPLET_VOL_FLASH || !s_session) return -1;
    return flashfs::volume().read_at(off, dst, cap);
}

void h_file_close(AppletVolume vol)
{
    if (vol != APPLET_VOL_FLASH || !s_session) return;
    flashfs::volume().close_read();
    s_session = false;
    g_volume_mutex.unlock();
}

int h_write_begin(AppletVolume vol, const char* name)
{
    VolumeGuard g;
    const bool ok = (vol == APPLET_VOL_CARD) ? cardfs::write_begin(name)
                                             : flashfs::write_begin(name);
    return ok ? 1 : 0;
}

int h_write_chunk(AppletVolume vol, const uint8_t* data, uint32_t len)
{
    VolumeGuard g;
    const bool ok = (vol == APPLET_VOL_CARD) ? cardfs::write_chunk(data, len)
                                             : flashfs::write_chunk(data, len);
    return ok ? 1 : 0;
}

int h_write_end(AppletVolume vol)
{
    VolumeGuard g;
    const bool ok = (vol == APPLET_VOL_CARD) ? cardfs::write_end() : flashfs::write_end();
    return ok ? 1 : 0;
}

void h_write_abort(AppletVolume vol)
{
    VolumeGuard g;
    if (vol == APPLET_VOL_CARD) cardfs::write_abort();
    else                        flashfs::write_abort();
}

int h_format(AppletVolume vol)
{
    VolumeGuard g;
    const bool ok = (vol == APPLET_VOL_CARD) ? cardfs::format() : flashfs::format();
    return ok ? 1 : 0;
}

// ---- misc ---------------------------------------------------------------------

void h_log(const char* msg)
{
    LOG_INFO("applet", "%s", msg ? msg : "");
}

uint32_t h_now_ms()
{
    return static_cast<uint32_t>(OS::get_tick_count());
}

const AppletHost kHost = {
    APPLET_ABI,
    WEB_UPLOAD_TOKEN,
    h_respond,
    h_respond_file,
    h_read_body,
    h_file_open,
    h_file_read,
    h_file_close,
    h_write_begin,
    h_write_chunk,
    h_write_end,
    h_write_abort,
    h_format,
    h_log,
    h_now_ms,
};

} // namespace

namespace applet_host {

void bind(WebTransport& transport) noexcept
{
    s_transport = &transport;
}

const AppletHost* api() noexcept
{
    return &kHost;
}

OS::TMutex& volume_lock() noexcept
{
    return g_volume_mutex;
}

void end_request() noexcept
{
    h_file_close(APPLET_VOL_FLASH);
}

} // namespace applet_host
