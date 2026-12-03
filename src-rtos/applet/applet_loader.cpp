#include "applet/applet_loader.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "applet/applet_format.h"
#include "applet/applet_host.h"
#include "applet/applet_link.h"
#include "cJSON.h"
#include "log.h"
#include "storage/flash_fs.h"

// Applet images built into the firmware (applet/builtin_apps.S).
extern "C" const uint8_t builtin_store_app[];
extern "C" const uint8_t builtin_store_app_end[];
extern "C" const uint8_t builtin_http_app[];
extern "C" const uint8_t builtin_http_app_end[];

namespace applet {
namespace {

constexpr char     kAppDir[]        = "apps/";
constexpr char     kAppSuffix[]     = ".app";
constexpr char     kAutostartPath[] = "apps/autostart.txt";
constexpr uint32_t kChunk           = 256;   ///< Image bytes copied per step from flash.
constexpr uint32_t kRelocChunk      = 32;    ///< Relocation offsets read per step.

/// Started when autostart.txt does not exist yet (a fresh board).
const char* const kDefaultApps[] = {applet::Loader::kWebApplet, "store", "site"};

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

/// Separators in autostart.txt.
bool is_sep(char c) noexcept
{
    return c == '\n' || c == '\r' || c == ' ' || c == ',' || c == '\t';
}

/// Fill @p out with the built-in copy of applet @p name. False when the firmware carries none.
bool builtin_image(const char* name, ImageSource& out) noexcept
{
    const uint8_t* begin = nullptr;
    const uint8_t* end   = nullptr;
    if (std::strcmp(name, "store") == 0) {
        begin = builtin_store_app;
        end   = builtin_store_app_end;
    } else if (std::strcmp(name, "http") == 0) {
        begin = builtin_http_app;
        end   = builtin_http_app_end;
    } else {
        return false;
    }
    out.flash = false;
    out.mem   = begin;
    out.size  = static_cast<uint32_t>(end - begin);
    return true;
}

} // namespace

Loader::Loader() noexcept
{
    for (Slot& s : slots_) {
        s.name[0]  = '\0';
        s.state    = SlotState::Stopped;
        s.loading  = false;
        s.base     = 0;
        s.info     = nullptr;
        s.deps     = 0;
        s.busy     = 0;
        s.error[0] = '\0';
    }
}

bool Loader::valid_name(const char* name) noexcept
{
    return valid_applet_name(name);
}

int Loader::find(const char* name) const noexcept
{
    if (!name) return -1;
    for (uint8_t i = 0; i < kMaxApps; ++i) {
        if (slots_[i].name[0] != '\0' && std::strcmp(slots_[i].name, name) == 0) return i;
    }
    return -1;
}

int Loader::claim(const char* name) noexcept
{
    int pick = -1;
    for (uint8_t i = 0; i < kMaxApps && pick < 0; ++i) {
        if (slots_[i].name[0] == '\0') pick = i;
    }
    // No unused entry: take one that is not running. A running applet's entry is never
    // reused, and neither is one being loaded.
    for (uint8_t i = 0; i < kMaxApps && pick < 0; ++i) {
        if (slots_[i].state != SlotState::Running && !slots_[i].loading) pick = i;
    }
    if (pick < 0) return -1;

    Slot& s = slots_[pick];
    mutex_.lock();
    std::snprintf(s.name, sizeof s.name, "%s", name);
    s.state    = SlotState::Stopped;
    s.base     = 0;
    s.info     = nullptr;
    s.deps     = 0;
    s.busy     = 0;
    s.error[0] = '\0';
    mutex_.unlock();
    return pick;
}

int Loader::ensure(const char* name, uint8_t depth, char* why, size_t cap)
{
    int idx = find(name);
    if (idx < 0) idx = claim(name);
    if (idx < 0) {
        set_text(why, cap, "too many applets");
        return -1;
    }

    // State changes only under load_mutex_, which the caller holds, so this read is safe.
    Slot& s = slots_[idx];
    if (s.state == SlotState::Running) return idx;
    if (s.loading) {
        set_text(why, cap, "import cycle");
        return -1;
    }
    if (!load(idx, depth, why, cap)) return -1;
    return idx;
}

bool Loader::start(const char* name, char* err, size_t err_cap)
{
    if (!valid_name(name)) {
        set_text(err, err_cap, "invalid applet name");
        return false;
    }

    char why[40] = "";
    load_mutex_.lock();
    const int idx = ensure(name, 0, why, sizeof why);
    load_mutex_.unlock();

    set_text(err, err_cap, idx < 0 ? why : "");
    return idx >= 0;
}

bool Loader::load(int idx, uint8_t depth, char* why, size_t cap)
{
    Slot& s = slots_[idx];
    if (depth >= kMaxApps) {
        set_text(why, cap, "imports nest too deep");
        return false;
    }

    s.loading = true;
    uintptr_t block = 0;
    uint32_t  mem   = 0;
    uint8_t   deps  = 0;
    SlotState failure = SlotState::Missing;   // what a refusal leaves in the table

    bool ok = fetch(s, block, mem, why, cap, failure);
    if (ok) {
        ok = link(idx, depth, block, mem, deps, why, cap);
        if (!ok) failure = SlotState::Failed;
    }
    s.loading = false;

    mutex_.lock();
    if (ok) {
        s.state = SlotState::Running;
        s.base  = block;
        s.info  = reinterpret_cast<const AppletInfo*>(block);
        s.deps  = deps;
        s.error[0] = '\0';
    } else {
        s.state = failure;
        s.base  = 0;
        s.info  = nullptr;
        s.deps  = 0;
        set_text(s.error, sizeof s.error, why);
    }
    mutex_.unlock();

    if (!ok) {
        std::free(reinterpret_cast<void*>(block));
        LOG_WARN("app", "%s: %s", s.name, why);
        return false;
    }
    LOG_INFO("app", "%s started (block 0x%08lX, %lu bytes)", s.name,
             static_cast<unsigned long>(block), static_cast<unsigned long>(mem));
    return true;
}

bool Loader::fetch(Slot& s, uintptr_t& block, uint32_t& mem, char* why, size_t cap,
                   SlotState& failure)
{
    char path[sizeof kAppDir + APPLET_NAME_CAP + sizeof kAppSuffix];
    std::snprintf(path, sizeof path, "%s%s%s", kAppDir, s.name, kAppSuffix);

    set_text(why, cap, "no image on flash");
    failure = SlotState::Missing;
    char flash_why[40] = "";
    bool flash_refused = false;

    // 1. The image on flash. The volume lock spans the open, the copy and the close:
    //    the flash volume has a single reader.
    applet_host::volume_lock().lock();
    if (flashfs::mounted()) {
        LfsVolume& vol = flashfs::volume();
        uint32_t size = 0;
        if (vol.open_read(path, size)) {
            const ImageSource src{true, nullptr, size};
            const bool ok = copy_image(s, src, block, mem, why, cap);
            vol.close_read();
            if (ok) {
                applet_host::volume_lock().unlock();
                return true;
            }
            failure = SlotState::Failed;
            set_text(flash_why, sizeof flash_why, why);
            flash_refused = true;
        }
    } else {
        set_text(why, cap, "flash is not mounted");
    }
    applet_host::volume_lock().unlock();

    // 2. The copy built into the firmware, when the flash one is absent or refused.
    ImageSource builtin{};
    if (builtin_image(s.name, builtin)) {
        if (copy_image(s, builtin, block, mem, why, cap)) {
            if (flash_refused)
                LOG_WARN("app", "%s: flash image refused (%s), built-in copy used", s.name, flash_why);
            return true;
        }
        failure = SlotState::Failed;
    }
    return false;
}

bool Loader::copy_image(Slot& s, const ImageSource& src, uintptr_t& block, uint32_t& mem,
                        char* why, size_t cap)
{
    AppletHeader h{};
    if (src.size < sizeof h || !read_image(src, 0, &h, sizeof h)) {
        set_text(why, cap, "image too short");
        return false;
    }
    const Check hc = check_header(h, s.name, kMaxImageMem);
    if (hc != Check::Ok) {
        set_text(why, cap, check_text(hc));
        return false;
    }
    if (check_layout(h, src.size) != Check::Ok) {
        set_text(why, cap, check_text(Check::BadSize));
        return false;
    }

    auto* dst = static_cast<uint8_t*>(std::malloc(h.mem_size));
    if (!dst) {
        set_text(why, cap, "out of RAM for this image");
        return false;
    }
    const uintptr_t at = reinterpret_cast<uintptr_t>(dst);

    // The image, its CRC computed on the way.
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t off = 0; off < h.image_size;) {
        uint32_t n = h.image_size - off;
        if (n > kChunk) n = kChunk;
        if (!read_image(src, sizeof h + off, dst + off, n)) {
            std::free(dst);
            set_text(why, cap, "flash read failed");
            return false;
        }
        crc = crc32_update(crc, dst + off, n);
        off += n;
    }
    // Zero .bss, the part of the block the image does not store.
    std::memset(dst + h.image_size, 0, h.mem_size - h.image_size);

    // The relocation table: every word that holds an absolute address gets the block base.
    // Offsets must be ascending, so no word is relocated twice.
    uint32_t offs[kRelocChunk];
    bool     have_prev = false;
    uint32_t prev      = 0;
    for (uint32_t r = 0; r < h.reloc_count;) {
        uint32_t n = h.reloc_count - r;
        if (n > kRelocChunk) n = kRelocChunk;
        if (!read_image(src, sizeof h + h.image_size + 4u * r, offs, 4u * n)) {
            std::free(dst);
            set_text(why, cap, "flash read failed");
            return false;
        }
        crc = crc32_update(crc, reinterpret_cast<const uint8_t*>(offs), 4u * n);
        for (uint32_t k = 0; k < n; ++k) {
            const uint32_t o = offs[k];
            if ((have_prev && o <= prev) || !apply_reloc(dst, h.image_size, o, static_cast<uint32_t>(at))) {
                std::free(dst);
                set_text(why, cap, check_text(Check::BadReloc));
                return false;
            }
            prev      = o;
            have_prev = true;
        }
        r += n;
    }

    if (check_crc(h, ~crc) != Check::Ok) {
        std::free(dst);
        set_text(why, cap, check_text(Check::BadCrc));
        return false;
    }
    block = at;
    mem   = h.mem_size;
    return true;
}

bool Loader::link(int idx, uint8_t depth, uintptr_t base, uint32_t mem, uint8_t& deps,
                  char* why, size_t cap)
{
    Slot& s = slots_[idx];
    const auto* info = reinterpret_cast<const AppletInfo*>(base);
    auto bad = [&]() {
        set_text(why, cap, check_text(Check::BadInfo));
        return false;
    };

    // Every pointer below was relocated, so it is an absolute address; check that it
    // points into this block before reading through it.
    if (info->abi != APPLET_ABI || !cstr_in_block(info->name, base, mem) ||
        std::strcmp(info->name, s.name) != 0) {
        return bad();
    }
    if ((info->claims == nullptr) != (info->handle == nullptr)) return bad();
    if (info->claims && (!in_block(reinterpret_cast<uintptr_t>(info->claims), base, mem, 2) ||
                         !in_block(reinterpret_cast<uintptr_t>(info->handle), base, mem, 2))) {
        return bad();
    }

    if (info->n_exports > mem / sizeof(AppletExport)) return bad();
    if (info->n_exports &&
        !in_block(reinterpret_cast<uintptr_t>(info->exports), base, mem,
                  info->n_exports * sizeof(AppletExport))) {
        return bad();
    }
    for (uint32_t i = 0; i < info->n_exports; ++i) {
        const AppletExport& e = info->exports[i];
        if (!cstr_in_block(e.name, base, mem) ||
            !in_block(reinterpret_cast<uintptr_t>(e.addr), base, mem, 1)) {
            return bad();
        }
    }

    if (info->n_imports > mem / sizeof(AppletImport)) return bad();
    if (info->n_imports &&
        !in_block(reinterpret_cast<uintptr_t>(info->imports), base, mem,
                  info->n_imports * sizeof(AppletImport))) {
        return bad();
    }
    for (uint32_t i = 0; i < info->n_imports; ++i) {
        const AppletImport& imp = info->imports[i];
        if (!cstr_in_block(imp.module, base, mem) || !cstr_in_block(imp.name, base, mem) ||
            !in_block(reinterpret_cast<uintptr_t>(imp.slot), base, mem, sizeof(void*)) ||
            (reinterpret_cast<uintptr_t>(imp.slot) & 3u) != 0) {
            return bad();
        }
    }

    // Resolve each import: start its module if needed, then store the symbol's address.
    for (uint32_t i = 0; i < info->n_imports; ++i) {
        const AppletImport& imp = info->imports[i];
        char dep_why[40] = "";
        const int dep = ensure(imp.module, static_cast<uint8_t>(depth + 1), dep_why, sizeof dep_why);
        if (dep < 0) {
            std::snprintf(why, cap, "needs %s: %s", imp.module, dep_why);
            return false;
        }
        const AppletInfo* di = slots_[dep].info;
        const void* addr = find_export(di->exports, di->n_exports, imp.name);
        if (!addr) {
            std::snprintf(why, cap, "%s has no symbol %s", imp.module, imp.name);
            return false;
        }
        *imp.slot = const_cast<void*>(addr);
        deps = static_cast<uint8_t>(deps | (1u << dep));
    }
    return true;
}

bool Loader::stop(const char* name, char* err, size_t err_cap)
{
    if (name && std::strcmp(name, kWebApplet) == 0) {
        set_text(err, err_cap, "http serves the board and always runs");
        return false;
    }
    load_mutex_.lock();
    const int idx = find(name);
    if (idx < 0) {
        load_mutex_.unlock();
        set_text(err, err_cap, "unknown applet");
        return false;
    }
    Slot& s = slots_[idx];
    if (s.state != SlotState::Running) {
        load_mutex_.unlock();
        set_text(err, err_cap, "");
        return true;
    }

    // Refuse while a running applet imports from this one: its slots point into our block.
    for (uint8_t j = 0; j < kMaxApps; ++j) {
        if (j == idx || slots_[j].state != SlotState::Running) continue;
        if ((slots_[j].deps & (1u << idx)) != 0) {
            char msg[48];
            std::snprintf(msg, sizeof msg, "in use by %s", slots_[j].name);
            load_mutex_.unlock();
            set_text(err, err_cap, msg);
            return false;
        }
    }

    // Busy check and state change in one section: a request that starts after the check
    // would otherwise run from memory that is about to be freed.
    mutex_.lock();
    if (s.busy != 0) {
        mutex_.unlock();
        load_mutex_.unlock();
        set_text(err, err_cap, "applet is answering a request, retry");
        return false;
    }
    const uintptr_t block = s.base;
    s.state = SlotState::Stopped;
    s.info  = nullptr;
    s.base  = 0;
    s.deps  = 0;
    mutex_.unlock();

    std::free(reinterpret_cast<void*>(block));
    LOG_INFO("app", "%s stopped", s.name);
    load_mutex_.unlock();
    set_text(err, err_cap, "");
    return true;
}

SlotState Loader::state(const char* name) const noexcept
{
    const int idx = find(name);
    if (idx < 0) return SlotState::Stopped;
    mutex_.lock();
    const SlotState st = slots_[idx].state;
    mutex_.unlock();
    return st;
}

const char* Loader::error(const char* name) const noexcept
{
    const int idx = find(name);
    return idx < 0 ? "" : slots_[idx].error;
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

bool Loader::dispatch(const AppletRequest& req)
{
    for (uint8_t i = 0; i < kMaxApps; ++i) {
        Slot& s = slots_[i];
        mutex_.lock();
        const AppletInfo* info = s.info;
        const bool serves = s.state == SlotState::Running && info && info->claims && info->handle;
        if (serves) ++s.busy;
        mutex_.unlock();
        if (!serves) continue;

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

bool Loader::serve() noexcept
{
    const int idx = find(kWebApplet);
    if (idx < 0) return false;

    Slot& s = slots_[idx];
    mutex_.lock();
    const AppletInfo* info = s.info;
    const bool ready = s.state == SlotState::Running && info && info->serve;
    if (ready) ++s.busy;
    mutex_.unlock();
    if (!ready) return false;

    const bool served = info->serve(applet_host::api()) == 1;
    applet_host::end_request();

    mutex_.lock();
    --s.busy;
    mutex_.unlock();
    return served;
}

void Loader::load_autostart()
{
    char list[96] = {};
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
        for (const char* name : kDefaultApps) {
            char err[48];
            if (!start(name, err, sizeof err))
                LOG_WARN("app", "autostart %s: %s", name, err);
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
    char list[128];
    size_t len = 0;
    for (uint8_t i = 0; i < kMaxApps; ++i) {
        const Slot& s = slots_[i];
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
    if (!buf || cap == 0) return false;
    cJSON* root = cJSON_CreateObject();
    if (!root) return false;
    cJSON* apps = cJSON_AddObjectToObject(root, "apps");
    if (!apps) {
        cJSON_Delete(root);
        return false;
    }

    for (uint8_t i = 0; i < kMaxApps; ++i) {
        const Slot& s = slots_[i];
        if (s.name[0] == '\0') continue;
        mutex_.lock();
        const SlotState st = s.state;
        mutex_.unlock();
        if (!cJSON_AddStringToObject(apps, s.name, state_name(st))) {
            cJSON_Delete(root);
            return false;
        }
    }

    const bool ok = cJSON_PrintPreallocated(root, buf, static_cast<int>(cap), 0) != 0;
    cJSON_Delete(root);
    return ok;
}

} // namespace applet
