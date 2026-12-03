#include "applet/applet_loader.h"

#include <cstdio>
#include <cstring>

#include "applet/applet_format.h"
#include "applet/applet_host.h"
#include "log.h"
#include "storage/flash_fs.h"

// Applet images built into the firmware (applet/builtin_apps.S).
extern "C" const uint8_t builtin_store_app[];
extern "C" const uint8_t builtin_store_app_end[];

namespace applet {
namespace {

/// One applet slot in SRAM. Addresses match ld/STM32F407VE.ld (APPLET_RAM).
struct SlotDef {
    const char* name;
    uint32_t    load_addr;
    uint32_t    capacity;
};

constexpr SlotDef kSlotDefs[Loader::kSlots] = {
    {"site",  0x20018000u, 16u * 1024u},
    {"store", 0x2001C000u, 16u * 1024u},
};

constexpr char kAppDir[]        = "apps/";
constexpr char kAppSuffix[]     = ".app";
constexpr char kAutostartPath[] = "apps/autostart.txt";
constexpr uint32_t kChunk       = 256;   ///< Bytes copied per step from flash.

/// Read @p n bytes at @p off of the image. False when the source cannot deliver them.
bool read_image(const ImageSource& src, uint32_t off, void* dst, uint32_t n)
{
    if (off + n > src.size) return false;
    if (!src.flash) {
        std::memcpy(dst, src.mem + off, n);
        return true;
    }
    return flashfs::volume().read_at(off, dst, n) == static_cast<int>(n);
}

/// Copy @p s into @p err, NUL-terminated, truncated to @p cap.
void set_text(char* err, size_t cap, const char* s) noexcept
{
    if (!err || cap == 0) return;
    std::snprintf(err, cap, "%s", s);
}

/// True when @p addr (a Thumb function address, bit 0 set) lies inside [base, base+size).
bool in_range(uintptr_t addr, uint32_t base, uint32_t size) noexcept
{
    const uintptr_t a = addr & ~static_cast<uintptr_t>(1);
    return a >= base && a < static_cast<uintptr_t>(base) + size;
}

/// Separators in autostart.txt.
bool is_sep(char c) noexcept
{
    return c == '\n' || c == '\r' || c == ' ' || c == ',' || c == '\t';
}

/// Fill @p out with the built-in copy of applet @p name. False when the firmware carries none.
bool builtin_image(const char* name, ImageSource& out) noexcept
{
    if (std::strcmp(name, "store") != 0) return false;
    out.flash = false;
    out.mem   = builtin_store_app;
    out.size  = static_cast<uint32_t>(builtin_store_app_end - builtin_store_app);
    return true;
}

} // namespace

Loader::Loader() noexcept
{
    for (uint8_t i = 0; i < kSlots; ++i) {
        Slot& s = slots_[i];
        s.name       = kSlotDefs[i].name;
        s.load_addr  = kSlotDefs[i].load_addr;
        s.capacity   = kSlotDefs[i].capacity;
        s.state      = SlotState::Stopped;
        s.info       = nullptr;
        s.busy       = 0;
        s.error[0]   = '\0';
    }
}

Loader::Slot* Loader::find(const char* name) noexcept
{
    if (!name) return nullptr;
    for (Slot& s : slots_)
        if (std::strcmp(s.name, name) == 0) return &s;
    return nullptr;
}

const Loader::Slot* Loader::find(const char* name) const noexcept
{
    if (!name) return nullptr;
    for (const Slot& s : slots_)
        if (std::strcmp(s.name, name) == 0) return &s;
    return nullptr;
}

bool Loader::known(const char* name) const noexcept
{
    return find(name) != nullptr;
}

SlotState Loader::state(const char* name) const noexcept
{
    const Slot* s = find(name);
    if (!s) return SlotState::Stopped;
    mutex_.lock();
    const SlotState st = s->state;
    mutex_.unlock();
    return st;
}

const char* Loader::error(const char* name) const noexcept
{
    const Slot* s = find(name);
    return s ? s->error : "";
}

const char* Loader::state_name(SlotState s) noexcept
{
    switch (s) {
    case SlotState::Stopped: return "stopped";
    case SlotState::Running: return "running";
    case SlotState::Failed:  return "failed";
    case SlotState::Missing: return "missing";
    }
    return "stopped";
}

bool Loader::start(const char* name, char* err, size_t err_cap)
{
    Slot* s = find(name);
    if (!s) {
        set_text(err, err_cap, "unknown applet");
        return false;
    }

    mutex_.lock();
    const bool running = s->state == SlotState::Running;
    mutex_.unlock();
    if (running) {
        set_text(err, err_cap, "");
        return true;
    }

    // The slot is written only while it is not Running, so no request can reach it.
    return load_image(*s, err, err_cap);
}

bool Loader::check_and_copy(Slot& s, const ImageSource& src, char* why, size_t why_cap)
{
    AppletHeader h{};
    if (src.size < sizeof h || !read_image(src, 0, &h, sizeof h)) {
        set_text(why, why_cap, "image too short");
        return false;
    }

    const Check hc = check_header(h, s.load_addr, s.capacity, s.name);
    if (hc != Check::Ok) {
        set_text(why, why_cap, check_text(hc));
        return false;
    }
    if (src.size != sizeof h + h.image_size) {
        set_text(why, why_cap, check_text(Check::BadSize));
        return false;
    }

    // Copy the image into the slot, computing its CRC on the way.
    auto* dst = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(s.load_addr));
    uint32_t crc_state = 0xFFFFFFFFu;
    for (uint32_t off = 0; off < h.image_size;) {
        uint32_t n = h.image_size - off;
        if (n > kChunk) n = kChunk;
        if (!read_image(src, sizeof h + off, dst + off, n)) {
            set_text(why, why_cap, "flash read failed");
            return false;
        }
        crc_state = crc32_update(crc_state, dst + off, n);
        off += n;
    }

    // Zero .bss, the part of the slot the image does not store.
    std::memset(dst + h.image_size, 0, h.mem_size - h.image_size);

    if (check_crc(h, ~crc_state) != Check::Ok) {
        set_text(why, why_cap, check_text(Check::BadCrc));
        return false;
    }

    // The entry table is the first thing in the image: check it points into the slot.
    const auto* info = reinterpret_cast<const AppletInfo*>(static_cast<uintptr_t>(s.load_addr));
    if (info->abi != APPLET_ABI || !info->claims || !info->handle) {
        set_text(why, why_cap, check_text(Check::BadInfo));
        return false;
    }
    if (!in_range(reinterpret_cast<uintptr_t>(info->claims), s.load_addr, h.mem_size) ||
        !in_range(reinterpret_cast<uintptr_t>(info->handle), s.load_addr, h.mem_size) ||
        !in_range(reinterpret_cast<uintptr_t>(info->name), s.load_addr, h.mem_size) ||
        std::strcmp(info->name, s.name) != 0) {
        set_text(why, why_cap, check_text(Check::BadInfo));
        return false;
    }

    mutex_.lock();
    s.info     = info;
    s.state    = SlotState::Running;
    s.error[0] = '\0';
    mutex_.unlock();
    return true;
}

bool Loader::load_image(Slot& s, char* err, size_t err_cap)
{
    char path[sizeof kAppDir + 16 + sizeof kAppSuffix];
    std::snprintf(path, sizeof path, "%s%s%s", kAppDir, s.name, kAppSuffix);

    char why[40] = "no image on flash";
    SlotState failure = SlotState::Missing;   // what a refusal of the flash image leaves

    // 1. The image on flash. The volume lock spans the open, the copy and the close:
    //    the flash volume has a single reader.
    applet_host::volume_lock().lock();
    bool loaded = false;
    if (flashfs::mounted()) {
        LfsVolume& vol = flashfs::volume();
        uint32_t size = 0;
        if (vol.open_read(path, size)) {
            const ImageSource src{true, nullptr, size};
            loaded = check_and_copy(s, src, why, sizeof why);
            if (!loaded) failure = SlotState::Failed;
            vol.close_read();
        }
    } else {
        set_text(why, sizeof why, "flash is not mounted");
    }
    applet_host::volume_lock().unlock();

    // 2. The copy built into the firmware, when the flash one is absent or refused.
    if (!loaded) {
        ImageSource builtin{};
        if (builtin_image(s.name, builtin)) {
            char flash_why[40];
            std::snprintf(flash_why, sizeof flash_why, "%s", why);
            if (check_and_copy(s, builtin, why, sizeof why)) {
                loaded = true;
                if (failure == SlotState::Failed)
                    LOG_WARN("app", "%s: flash image refused (%s), built-in copy used",
                             s.name, flash_why);
            } else {
                failure = SlotState::Failed;
            }
        }
    }

    if (!loaded) {
        mutex_.lock();
        s.state = failure;
        s.info  = nullptr;
        set_text(s.error, sizeof s.error, why);
        mutex_.unlock();
        set_text(err, err_cap, why);
        LOG_WARN("app", "%s: %s", s.name, why);
        return false;
    }

    LOG_INFO("app", "%s started (slot 0x%08lX)", s.name,
             static_cast<unsigned long>(s.load_addr));
    set_text(err, err_cap, "");
    return true;
}

bool Loader::stop(const char* name, char* err, size_t err_cap)
{
    Slot* s = find(name);
    if (!s) {
        set_text(err, err_cap, "unknown applet");
        return false;
    }

    mutex_.lock();
    if (s->state != SlotState::Running) {
        mutex_.unlock();
        set_text(err, err_cap, "");
        return true;
    }
    if (s->busy != 0) {
        mutex_.unlock();
        set_text(err, err_cap, "applet is answering a request, retry");
        return false;
    }
    s->state = SlotState::Stopped;
    s->info  = nullptr;
    mutex_.unlock();

    LOG_INFO("app", "%s stopped", s->name);
    set_text(err, err_cap, "");
    return true;
}

bool Loader::dispatch(const AppletRequest& req)
{
    for (Slot& s : slots_) {
        mutex_.lock();
        const bool running = s.state == SlotState::Running;
        const AppletInfo* info = s.info;
        if (running) ++s.busy;
        mutex_.unlock();
        if (!running) continue;

        const bool answered = info->claims(&req) != 0 &&
                              info->handle(applet_host::api(), &req) == 1;
        applet_host::end_request();

        mutex_.lock();
        --s.busy;
        mutex_.unlock();

        if (answered) return true;
    }
    return false;
}

void Loader::load_autostart()
{
    char list[64] = {};
    uint32_t size = 0;
    bool have = false;

    applet_host::volume_lock().lock();
    if (flashfs::mounted()) {
        LfsVolume& vol = flashfs::volume();
        if (vol.open_read(kAutostartPath, size)) {
            const uint32_t n = size < sizeof list - 1 ? size : sizeof list - 1;
            have = vol.read_at(0, list, n) == static_cast<int>(n);
            vol.close_read();
        }
    }
    applet_host::volume_lock().unlock();

    if (!have) {
        // No list yet: start every applet.
        for (const SlotDef& d : kSlotDefs) {
            char err[48];
            if (!start(d.name, err, sizeof err))
                LOG_WARN("app", "autostart %s: %s", d.name, err);
        }
        return;
    }

    // Start the names in the list, separated by any of " ,\r\n\t".
    char* p = list;
    while (*p) {
        while (*p && is_sep(*p)) *p++ = '\0';
        if (!*p) break;
        char* name = p;
        while (*p && !is_sep(*p)) ++p;
        const char saved = *p;
        *p = '\0';
        char err[48];
        if (!start(name, err, sizeof err))
            LOG_WARN("app", "autostart %s: %s", name, err);
        *p = saved;
    }
}

bool Loader::save_autostart()
{
    char list[64];
    size_t len = 0;
    for (const Slot& s : slots_) {
        mutex_.lock();
        const bool running = s.state == SlotState::Running;
        mutex_.unlock();
        if (!running) continue;
        const size_t n = std::strlen(s.name);
        if (len + n + 1 >= sizeof list) break;
        std::memcpy(list + len, s.name, n);
        len += n;
        list[len++] = '\n';
    }

    applet_host::volume_lock().lock();
    bool ok = flashfs::mounted() && flashfs::write_begin(kAutostartPath);
    if (ok) ok = len == 0 || flashfs::write_chunk(list, static_cast<uint32_t>(len));
    if (ok) ok = flashfs::write_end();
    else    flashfs::write_abort();
    applet_host::volume_lock().unlock();
    return ok;
}

bool Loader::status_json(char* buf, size_t cap) const noexcept
{
    int n = std::snprintf(buf, cap, "{\"apps\":{");
    if (n < 0 || static_cast<size_t>(n) >= cap) return false;
    size_t len = static_cast<size_t>(n);

    for (uint8_t i = 0; i < kSlots; ++i) {
        const Slot& s = slots_[i];
        mutex_.lock();
        const SlotState st = s.state;
        mutex_.unlock();
        n = std::snprintf(buf + len, cap - len, "%s\"%s\":\"%s\"", i ? "," : "",
                          s.name, state_name(st));
        if (n < 0 || static_cast<size_t>(n) >= cap - len) return false;
        len += static_cast<size_t>(n);
    }

    n = std::snprintf(buf + len, cap - len, "}}");
    return n >= 0 && static_cast<size_t>(n) < cap - len;
}

} // namespace applet
