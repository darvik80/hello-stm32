#ifndef KERNEL_MODULE_LOADER_H
#define KERNEL_MODULE_LOADER_H

/**
 * @file module_loader.h
 * @brief DLL-style applet loader for ABI 4 (AppletModule + KernelApi).
 *
 * Loads relocatable `.app` images on demand into heap memory, checks CRC-32 and
 * header invariants, applies R_ARM_ABS32 relocations, recursively loads declared
 * dependencies with cycle detection and refcounting, and invokes `init(kernel)`.
 *
 * Zero applets are baked into the firmware. Image bytes are pulled through an
 * abstract `ImageStore` (on-board LittleFS on MCU; in-memory map in host tests).
 */

#include <cstddef>
#include <cstdint>

#include "applet/applet_abi.h"
#include "kernel/kernel_api.h"

namespace kernel {

class EventLoop;

/** @brief Abstract source of `.app` binary images (e.g. /flash/apps/<name>.app). */
class ImageStore {
public:
    virtual ~ImageStore() = default;
    virtual bool open(const char* name, uint32_t& total_size) = 0;
    virtual bool read_at(uint32_t off, void* dst, uint32_t len) = 0;
    virtual void close() = 0;
};

/**
 * @brief Optional hook for host-native testing without ARM machine code.
 *
 * When set, instead of executing relocated ARM bytes from the `.app` image, the
 * loader asks this callback for a host-compiled `const AppletModule*` by name.
 */
using NativeModuleFn = const AppletModule* (*)(const char* name, void* ctx);

class ModuleLoader {
public:
    static constexpr uint32_t kMaxSlots    = 12;
    static constexpr uint32_t kMaxImageMem = 32u * 1024u;
    static constexpr uint8_t  kMaxDepth    = 6;

    struct Config {
        ImageStore*       store      = nullptr;
        const KernelApi*  kernel_api = nullptr;
        EventLoop*        loop       = nullptr;
        void*           (*alloc_fn)(size_t) = nullptr;
        void            (*free_fn)(void*)   = nullptr;
        NativeModuleFn    native_fn  = nullptr;   ///< Host-test override; nullptr on MCU.
        void*             native_ctx = nullptr;
    };

    ModuleLoader() noexcept = default;
    explicit ModuleLoader(const Config& cfg) noexcept;
    ~ModuleLoader();

    ModuleLoader(const ModuleLoader&) = delete;
    ModuleLoader& operator=(const ModuleLoader&) = delete;

    void configure(const Config& cfg) noexcept { cfg_ = cfg; }

    /** @brief Load and start @p name (and its declared dependencies). */
    bool load(const char* name, char* err, uint32_t err_cap) noexcept;

    /** @brief Stop and unload @p name. Refused while other running applets depend on it. */
    bool unload(const char* name, char* err, uint32_t err_cap) noexcept;

    /** @brief Current state of applet @p name. */
    KernelAppletState state(const char* name) const noexcept;

    /** @brief Last error text recorded for @p name ("" when none). */
    const char* error(const char* name) const noexcept;

    /** @brief DLL GetProcAddress: resolve an exported symbol from a running applet. */
    void* get_function(const char* applet_name, const char* func_name) const noexcept;

    /** @brief Number of populated applet slots. */
    uint32_t count() const noexcept { return slot_count_; }

    /** @brief Inspect slot @p index. */
    bool info(uint32_t index, KernelAppletStatus* out) const noexcept;

    /**
     * @brief Give an installed applet a stopped slot before its first load, so info/list/status
     *        show it. Without this an applet appears only after it has been loaded since boot.
     *        False when the name is invalid or the table is full.
     */
    bool register_stopped(const char* name) noexcept;

    /** @brief Stop every running applet (in dependency-safe order) and free memory. */
    void unload_all() noexcept;

private:
    struct Slot {
        char                name[APPLET_NAME_CAP]{};
        KernelAppletState   state     = KERNEL_APP_STOPPED;
        bool                loading   = false;
        void*               block     = nullptr;   ///< Heap allocation (nullptr in native test mode).
        uint32_t            mem_bytes = 0;
        const AppletModule* mod       = nullptr;
        uint32_t            deps_mask = 0;         ///< Bitmask of slots this applet holds a ref on.
        uint32_t            refcount  = 0;         ///< Number of running applets depending on this slot.
        char                error[48]{};
    };

    int  find_slot(const char* name) const noexcept;
    int  ensure_slot(const char* name) noexcept;
    bool ensure_loaded(const char* name, uint8_t depth, int& out_idx,
                       char* err, uint32_t err_cap) noexcept;
    bool load_binary(Slot& s, void*& out_block, uint32_t& out_mem,
                     const AppletModule*& out_mod, KernelAppletState& failure,
                     char* err, uint32_t err_cap) noexcept;
    void release_deps(uint32_t deps_mask) noexcept;
    void free_block(void* ptr) noexcept;
    void notify(const char* name) noexcept;

    Config   cfg_{};
    Slot     slots_[kMaxSlots]{};
    uint32_t slot_count_ = 0;
};

} // namespace kernel

#endif
