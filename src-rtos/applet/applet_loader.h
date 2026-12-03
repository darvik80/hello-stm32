#ifndef APPLET_APPLET_LOADER_H
#define APPLET_APPLET_LOADER_H

/**
 * @file applet_loader.h
 * @brief Loads applet images from the on-board flash into SRAM slots and runs them.
 *
 * Two slots, one per applet (see applet_loader.cpp for the table). An image is
 * /flash/apps/<name>.app: a header, then the linked program. The loader copies it
 * into its slot, checks the CRC and the entry table, and marks it running. Running
 * applets are offered every request that WebServer does not answer itself.
 *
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

/** @brief State of one applet slot. */
enum class SlotState : uint8_t {
    Stopped,   ///< Not running; its image may or may not be on flash.
    Running,   ///< Loaded, checked, and offered requests.
    Failed,    ///< Load refused; see Loader::error().
    Missing,   ///< No image file for this name on flash.
};

/** @brief Loads, runs and stops applets. Thread-safe between the RTOS processes that use it. */
class Loader final : public Dispatch {
public:
    /** @brief Number of applet slots (one per known applet name). */
    static constexpr uint8_t kSlots = 2;

    Loader() noexcept;

    /**
     * @brief Load <name>.app into its slot and run it.
     * @param[out] err  Receives a short reason on failure (NUL-terminated).
     * @return true when the applet is running.
     */
    bool start(const char* name, char* err, size_t err_cap);

    /** @brief Stop a running applet. Refused while it is answering a request. */
    bool stop(const char* name, char* err, size_t err_cap);

    /** @brief State of the named applet; Stopped for an unknown name. */
    SlotState state(const char* name) const noexcept;

    /** @brief True when @p name is one of the applet slots. */
    bool known(const char* name) const noexcept;

    /** @brief Name of slot @p i (0 <= i < kSlots). */
    const char* name_at(uint8_t i) const noexcept { return slots_[i].name; }

    /** @brief Reason of the last failure for @p name ("" when none). */
    const char* error(const char* name) const noexcept;

    /** @brief Lower-case state name: "stopped", "running", "failed" or "missing". */
    static const char* state_name(SlotState s) noexcept;

    /** @brief Offer a request to the running applets. See applet::Dispatch. */
    bool dispatch(const AppletRequest& req) override;

    /** @brief Start every applet listed in autostart.txt (all of them when the file is absent). */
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
        const char*       name;        ///< Applet name, also the file stem.
        uint32_t          load_addr;   ///< SRAM address the image is linked for.
        uint32_t          capacity;    ///< Bytes available at load_addr.
        SlotState         state;
        const AppletInfo* info;        ///< Entry table inside the slot, when running.
        uint8_t           busy;        ///< Requests being answered right now.
        char              error[40];   ///< Reason of the last failure.
    };

    Slot*       find(const char* name) noexcept;
    const Slot* find(const char* name) const noexcept;

    /** @brief Load the slot's image: the flash copy first, then the built-in one. */
    bool        load_image(Slot& s, char* err, size_t cap);

    /**
     * @brief Check an image against its slot, copy it in and verify its CRC and entry table.
     * On success the slot is Running; on failure @p why holds the reason.
     */
    bool        check_and_copy(Slot& s, const ImageSource& src, char* why, size_t why_cap);

    Slot        slots_[kSlots];
    mutable OS::TMutex mutex_;   ///< Guards slot fields. Never held across I/O or an applet call.
};

} // namespace applet

#endif // APPLET_APPLET_LOADER_H
