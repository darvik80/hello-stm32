#include "kernel/module_loader.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "applet/applet_format.h"
#include "applet/applet_link.h"
#include "kernel/event_loop.h"

namespace kernel {

namespace {

constexpr uint32_t kChunk      = 256u;
constexpr uint32_t kRelocChunk = 32u;

void set_text(char* dst, uint32_t cap, const char* s) noexcept
{
    if (!dst || cap == 0) return;
    std::snprintf(dst, cap, "%s", s ? s : "");
}

bool check_v4_header(const AppletHeader& h, const char* expect_name,
                     uint32_t max_mem, const char*& err_out) noexcept
{
    if (h.magic != APPLET_MAGIC) {
        err_out = "not an applet image";
        return false;
    }
    if (h.abi != KERNEL_ABI) {
        err_out = "applet built for another ABI";
        return false;
    }
    if (h.header_size != sizeof(AppletHeader)) {
        err_out = "unexpected header size";
        return false;
    }

    size_t i = 0;
    while (i < APPLET_NAME_CAP && h.name[i] != '\0') ++i;
    if (i == APPLET_NAME_CAP || !expect_name || std::strcmp(h.name, expect_name) != 0) {
        err_out = "bad applet name";
        return false;
    }

    if (h.image_size < sizeof(AppletModule) || h.mem_size < h.image_size) {
        err_out = "image size inconsistent";
        return false;
    }
    if (h.mem_size > max_mem) {
        err_out = "image too large";
        return false;
    }
    if (h.reloc_count > applet::max_relocs(h.image_size)) {
        err_out = "relocation table invalid";
        return false;
    }
    return true;
}

} // namespace

ModuleLoader::ModuleLoader(const Config& cfg) noexcept
    : cfg_(cfg)
{
}

ModuleLoader::~ModuleLoader()
{
    unload_all();
}

void ModuleLoader::free_block(void* ptr) noexcept
{
    if (!ptr) return;
    if (cfg_.free_fn) cfg_.free_fn(ptr);
    else              std::free(ptr);
}

void ModuleLoader::notify(const char* name) noexcept
{
    if (cfg_.loop) cfg_.loop->emit(KERNEL_EVT_APP_CHG, name);
}

int ModuleLoader::find_slot(const char* name) const noexcept
{
    if (!name) return -1;
    for (uint32_t i = 0; i < slot_count_; ++i) {
        if (std::strcmp(slots_[i].name, name) == 0)
            return static_cast<int>(i);
    }
    return -1;
}

int ModuleLoader::ensure_slot(const char* name) noexcept
{
    const int idx = find_slot(name);
    if (idx >= 0) return idx;
    if (slot_count_ >= kMaxSlots) return -1;

    Slot& s = slots_[slot_count_];
    s = Slot{};
    std::snprintf(s.name, sizeof s.name, "%s", name);
    return static_cast<int>(slot_count_++);
}

void ModuleLoader::release_deps(uint32_t deps_mask) noexcept
{
    for (uint32_t i = 0; i < slot_count_; ++i) {
        if ((deps_mask & (1u << i)) != 0u && slots_[i].refcount > 0) {
            --slots_[i].refcount;
        }
    }
}

bool ModuleLoader::load_binary(Slot& s, void*& out_block, uint32_t& out_mem,
                               const AppletModule*& out_mod, KernelAppletState& failure,
                               char* err, uint32_t err_cap) noexcept
{
    out_block = nullptr;
    out_mem   = 0;
    out_mod   = nullptr;
    failure   = KERNEL_APP_MISSING;

    if (!cfg_.store) {
        set_text(err, err_cap, "no image store");
        return false;
    }

    uint32_t total_size = 0;
    if (!cfg_.store->open(s.name, total_size)) {
        set_text(err, err_cap, "no image on flash");
        return false;
    }

    failure = KERNEL_APP_FAILED;

    AppletHeader h{};
    if (total_size < sizeof h || !cfg_.store->read_at(0, &h, sizeof h)) {
        cfg_.store->close();
        set_text(err, err_cap, "image too short");
        return false;
    }

    const char* hdr_err = nullptr;
    if (!check_v4_header(h, s.name, kMaxImageMem, hdr_err)) {
        cfg_.store->close();
        set_text(err, err_cap, hdr_err);
        return false;
    }

    const uint32_t expected_total = static_cast<uint32_t>(sizeof h) + h.image_size + 4u * h.reloc_count;
    if (total_size < expected_total) {
        cfg_.store->close();
        set_text(err, err_cap, "image truncated");
        return false;
    }

    void* const mem = cfg_.alloc_fn ? cfg_.alloc_fn(h.mem_size) : std::malloc(h.mem_size);
    if (!mem) {
        cfg_.store->close();
        set_text(err, err_cap, "out of memory");
        return false;
    }

    uint8_t* const dst = static_cast<uint8_t*>(mem);
    uint32_t crc = 0xFFFFFFFFu;

    for (uint32_t off = 0; off < h.image_size; ) {
        uint32_t n = h.image_size - off;
        if (n > kChunk) n = kChunk;
        if (!cfg_.store->read_at(static_cast<uint32_t>(sizeof h) + off, dst + off, n)) {
            cfg_.store->close();
            free_block(mem);
            set_text(err, err_cap, "flash read failed");
            return false;
        }
        crc = applet::crc32_update(crc, dst + off, n);
        off += n;
    }

    if (h.mem_size > h.image_size) {
        std::memset(dst + h.image_size, 0, h.mem_size - h.image_size);
    }

    const uintptr_t base = reinterpret_cast<uintptr_t>(dst);
    uint32_t offs[kRelocChunk];
    for (uint32_t r = 0; r < h.reloc_count; ) {
        uint32_t n = h.reloc_count - r;
        if (n > kRelocChunk) n = kRelocChunk;
        if (!cfg_.store->read_at(static_cast<uint32_t>(sizeof h) + h.image_size + 4u * r,
                                 offs, 4u * n)) {
            cfg_.store->close();
            free_block(mem);
            set_text(err, err_cap, "flash read failed");
            return false;
        }
        crc = applet::crc32_update(crc, reinterpret_cast<const uint8_t*>(offs), 4u * n);
        for (uint32_t i = 0; i < n; ++i) {
            if (!applet::apply_reloc(dst, h.image_size, offs[i], base)) {
                cfg_.store->close();
                free_block(mem);
                set_text(err, err_cap, "relocation out of bounds");
                return false;
            }
        }
        r += n;
    }

    cfg_.store->close();

    if (~crc != h.image_crc32) {
        free_block(mem);
        set_text(err, err_cap, "CRC mismatch");
        return false;
    }

#if defined(__arm__)
    __asm__ volatile("dsb sy\nisb sy" ::: "memory");
#endif

    const auto* mod = reinterpret_cast<const AppletModule*>(dst);
    if (mod->abi != KERNEL_ABI ||
        !applet::in_block(reinterpret_cast<uintptr_t>(mod->name), base, h.mem_size, 1) ||
        std::strcmp(mod->name, s.name) != 0) {
        free_block(mem);
        set_text(err, err_cap, "invalid module descriptor");
        return false;
    }
    if (mod->dep_count > 0 &&
        !applet::in_block(reinterpret_cast<uintptr_t>(mod->deps), base, h.mem_size,
                          mod->dep_count * sizeof(const char*))) {
        free_block(mem);
        set_text(err, err_cap, "invalid dependency table");
        return false;
    }

    out_block = mem;
    out_mem   = h.mem_size;
    out_mod   = mod;
    return true;
}

bool ModuleLoader::ensure_loaded(const char* name, uint8_t depth, int& out_idx,
                                 char* err, uint32_t err_cap) noexcept
{
    out_idx = -1;
    if (!applet::valid_applet_name(name)) {
        set_text(err, err_cap, "bad applet name");
        return false;
    }
    if (depth >= kMaxDepth) {
        set_text(err, err_cap, "dependency chain too deep");
        return false;
    }

    const int idx = ensure_slot(name);
    if (idx < 0) {
        set_text(err, err_cap, "applet table full");
        return false;
    }
    Slot& s = slots_[idx];
    if (s.state == KERNEL_APP_RUNNING) {
        out_idx = idx;
        return true;
    }
    if (s.loading) {
        set_text(err, err_cap, "cyclic dependency");
        return false;
    }

    s.loading = true;

    void*               block   = nullptr;
    uint32_t            mem     = 0;
    const AppletModule* mod     = nullptr;
    KernelAppletState   failure = KERNEL_APP_MISSING;
    char                why[48] = "";

    bool ok = false;
    if (cfg_.native_fn) {
        mod = cfg_.native_fn(name, cfg_.native_ctx);
        if (!mod) {
            set_text(why, sizeof why, "no image on flash");
            failure = KERNEL_APP_MISSING;
        } else if (mod->abi != KERNEL_ABI || !mod->name || std::strcmp(mod->name, name) != 0) {
            set_text(why, sizeof why, "applet built for another ABI");
            failure = KERNEL_APP_FAILED;
            mod = nullptr;
        } else {
            ok = true;
        }
    } else {
        ok = load_binary(s, block, mem, mod, failure, why, sizeof why);
    }

    uint32_t deps_mask = 0;
    if (ok && mod->dep_count > 0 && mod->deps) {
        for (uint32_t d = 0; d < mod->dep_count; ++d) {
            const char* dep_name = mod->deps[d];
            int dep_idx = -1;
            if (!ensure_loaded(dep_name, static_cast<uint8_t>(depth + 1u),
                               dep_idx, why, sizeof why)) {
                ok = false;
                failure = KERNEL_APP_FAILED;
                break;
            }
            const uint32_t bit = 1u << static_cast<uint32_t>(dep_idx);
            if ((deps_mask & bit) == 0u) {
                deps_mask |= bit;
                ++slots_[dep_idx].refcount;
            }
        }
    }

    if (ok && mod->init) {
        const int rc = mod->init(cfg_.kernel_api);
        if (rc != 0) {
            std::snprintf(why, sizeof why, "init failed (%d)", rc);
            ok = false;
            failure = KERNEL_APP_FAILED;
        }
    }

    s.loading = false;

    if (!ok) {
        release_deps(deps_mask);
        free_block(block);
        s.block     = nullptr;
        s.mem_bytes = 0;
        s.mod       = nullptr;
        s.deps_mask = 0;
        s.state     = failure;
        set_text(s.error, sizeof s.error, why);
        set_text(err, err_cap, why);
        notify(s.name);
        return false;
    }

    s.block     = block;
    s.mem_bytes = mem;
    s.mod       = mod;
    s.deps_mask = deps_mask;
    s.state     = KERNEL_APP_RUNNING;
    s.error[0]  = '\0';
    out_idx     = idx;
    notify(s.name);
    return true;
}

bool ModuleLoader::load(const char* name, char* err, uint32_t err_cap) noexcept
{
    int idx = -1;
    return ensure_loaded(name, 0, idx, err, err_cap);
}

bool ModuleLoader::unload(const char* name, char* err, uint32_t err_cap) noexcept
{
    const int idx = find_slot(name);
    if (idx < 0 || slots_[idx].state != KERNEL_APP_RUNNING) {
        set_text(err, err_cap, "applet is not running");
        return false;
    }

    Slot& s = slots_[idx];
    if (s.refcount > 0) {
        set_text(err, err_cap, "applet is in use by a dependent");
        return false;
    }

    if (s.mod && s.mod->deinit) {
        s.mod->deinit();
    }

    release_deps(s.deps_mask);
    free_block(s.block);

    s.block     = nullptr;
    s.mem_bytes = 0;
    s.mod       = nullptr;
    s.deps_mask = 0;
    s.state     = KERNEL_APP_STOPPED;
    s.error[0]  = '\0';
    notify(s.name);
    return true;
}

KernelAppletState ModuleLoader::state(const char* name) const noexcept
{
    const int idx = find_slot(name);
    return idx < 0 ? KERNEL_APP_STOPPED : slots_[idx].state;
}

const char* ModuleLoader::error(const char* name) const noexcept
{
    const int idx = find_slot(name);
    return idx < 0 ? "" : slots_[idx].error;
}

void* ModuleLoader::get_function(const char* applet_name, const char* func_name) const noexcept
{
    if (!applet_name || !func_name) return nullptr;
    const int idx = find_slot(applet_name);
    if (idx < 0) return nullptr;
    const Slot& s = slots_[idx];
    if (s.state != KERNEL_APP_RUNNING || !s.mod || !s.mod->get_function)
        return nullptr;
    return s.mod->get_function(func_name);
}

bool ModuleLoader::register_stopped(const char* name) noexcept
{
    if (!applet::valid_applet_name(name)) return false;
    return ensure_slot(name) >= 0;
}

bool ModuleLoader::info(uint32_t index, KernelAppletStatus* out) const noexcept
{
    if (index >= slot_count_ || !out) return false;
    const Slot& s = slots_[index];
    out->name      = s.name;
    out->state     = s.state;
    out->version   = s.mod ? s.mod->version : 0u;
    out->mem_bytes = s.mem_bytes;
    out->refcount  = s.refcount;
    out->error     = s.error;
    return true;
}

void ModuleLoader::unload_all() noexcept
{
    // Unload in waves: dependents (refcount == 0) first until no running applets remain.
    bool progress = true;
    while (progress) {
        progress = false;
        for (uint32_t i = 0; i < slot_count_; ++i) {
            if (slots_[i].state == KERNEL_APP_RUNNING && slots_[i].refcount == 0) {
                char err[32];
                if (unload(slots_[i].name, err, sizeof err))
                    progress = true;
            }
        }
    }
}

} // namespace kernel
