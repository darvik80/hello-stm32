#ifndef APPLET_APPLET_LOADER_H
#define APPLET_APPLET_LOADER_H

/**
 * @file applet_loader.h
 * @brief Loads applet images from the on-board flash, links them and runs them.
 *
 * An applet is named by its file: /flash/apps/<name>.app. Starting a name copies the
 * image into a free block of applet RAM (applet_arena.h), relocates it to that block,
 * and resolves its imports. An import names another applet, which is started first
 * when it is not running. Stopping an applet is refused while another running applet
 * imports from it, and while the applet is answering a request.
 *
 * Running applets are offered every request that the http applet does not answer itself.
 * The http applet is the board's web server: it always runs and cannot be stopped.
 * Which applets run is kept in /flash/apps/autostart.txt, so they come back after a
 * reboot. Firmware only (RTOS mutex, volumes).
 */

#include <cstddef>
#include <cstdint>

#include <scmRTOS.h>

#include "applet/applet_abi.h"
#include "applet/applet_dispatch.h"

namespace applet {

/** @brief Where an image's bytes come from: the flash volume, or the copy built into the firmware. */
struct ImageSource {
    bool           flash;   ///< true: read through the flash volume (its lock is held by the caller).
    const uint8_t* mem;     ///< Built-in bytes when !flash.
    uint32_t       size;    ///< Bytes available.
};

/** @brief State of one applet. */
enum class SlotState : uint8_t {
    Stopped,   ///< Not running; its image may or may not be on flash.
    Running,   ///< Relocated, linked, and offered requests (or offering symbols).
    Failed,    ///< Load refused; see Loader::error().
    Missing,   ///< No image file for this name on flash.
};

/** @brief Loads, links, runs and stops applets. Thread-safe between the RTOS processes that use it. */
class Loader final : public Dispatch {
public:
    /** @brief Applets the loader keeps track of at once, running or not. */
    static constexpr uint8_t  kMaxApps     = 6;
    /** @brief Largest memory footprint accepted for a single applet image. */
    static constexpr uint32_t kMaxImageMem = 32u * 1024u;

    Loader() noexcept;

    /**
     * @brief Load apps/<name>.app, link it and run it. Starts the applets it imports from.
     * @param[out] err  Receives a short reason on failure (NUL-terminated).
     * @return true when the applet is running.
     */
    bool start(const char* name, char* err, size_t err_cap);

    /** @brief Stop a running applet. Refused while it is answering or another applet imports it. */
    bool stop(const char* name, char* err, size_t err_cap);

    /** @brief State of the named applet; Stopped for an unknown name. */
    SlotState state(const char* name) const noexcept;

    /** @brief True when @p name is a legal applet name (see applet::valid_applet_name). */
    static bool valid_name(const char* name) noexcept;

    /** @brief Name of table entry @p i, "" when the entry is unused (0 <= i < kMaxApps). */
    const char* name_at(uint8_t i) const noexcept { return slots_[i].name; }

    /** @brief Reason of the last failure for @p name ("" when none). */
    const char* error(const char* name) const noexcept;

    /** @brief Lower-case state name: "stopped", "running", "failed" or "missing". */
    static const char* state_name(SlotState s) noexcept;

    /** @brief Offer a request to the running applets. See applet::Dispatch. */
    bool dispatch(const AppletRequest& req) override;

    /**
     * @brief Let the web server applet take one request off the transport.
     * @return true when a request was handled; false when none came in or the applet is not running.
     */
    bool serve() noexcept;

    /** @brief The applet that serves HTTP. It is never stopped: the board would go unreachable. */
    static constexpr char kWebApplet[] = "http";

    /** @brief Start the applets listed in autostart.txt (the default pair when the file is absent). */
    void load_autostart();

    /** @brief Write the names of the running applets to autostart.txt. */
    bool save_autostart();

    /**
     * @brief Status as JSON: {"apps":{"site":"running","store":"stopped"}}.
     * @return false when @p buf is too small.
     */
    bool status_json(char* buf, size_t cap) const noexcept;

private:
    struct Slot {
        char              name[APPLET_NAME_CAP];   ///< Applet name; "" when the entry is unused.
        SlotState         state;
        bool              loading;   ///< Being loaded now (import cycle check).
        uintptr_t         base;      ///< Arena block holding the image, 0 when none.
        const AppletInfo* info;      ///< Entry table at base, when running.
        uint8_t           deps;      ///< Bit i set: this applet imports from table entry i.
        uint8_t           busy;      ///< Requests being answered right now.
        char              error[40]; ///< Reason of the last failure.
    };

    /** @brief Table index of @p name, or -1. */
    int find(const char* name) const noexcept;

    /** @brief Table index for @p name, reusing an entry that is not running. -1 when full. */
    int claim(const char* name) noexcept;

    /** @brief Index of @p name, loading it first when it is not running. -1 on failure. */
    int ensure(const char* name, uint8_t depth, char* why, size_t cap);

    /** @brief Load, relocate and link entry @p idx. The caller holds load_mutex_. */
    bool load(int idx, uint8_t depth, char* why, size_t cap);

    /** @brief Get the image bytes for entry @p idx: flash first, then the built-in copy. */
    bool fetch(Slot& s, uintptr_t& block, uint32_t& mem, char* why, size_t cap, SlotState& failure);

    /** @brief Copy, relocate and CRC-check one image into a new arena block. */
    bool copy_image(Slot& s, const ImageSource& src, uintptr_t& block, uint32_t& mem,
                    char* why, size_t cap);

    /** @brief Check the entry table at @p base and resolve its imports. */
    bool link(int idx, uint8_t depth, uintptr_t base, uint32_t mem, uint8_t& deps,
              char* why, size_t cap);

    Slot        slots_[kMaxApps];
    mutable OS::TMutex mutex_;        ///< Guards fields that dispatch() and status_json() read.
    OS::TMutex  load_mutex_;          ///< Serialises start/stop; held across nested loads.
};

} // namespace applet

#endif // APPLET_APPLET_LOADER_H
