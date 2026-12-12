#ifndef KERNEL_UART_LOADER_H
#define KERNEL_UART_LOADER_H

/**
 * @file uart_loader.h
 * @brief Line-based operator loader. Lives in the uart applet (applets/uart), not in
 *        the kernel: the kernel only provides the console bytes (KernelConsoleApi).
 *
 * Runs over the console (USART2, 115200 8N1, and the SWD bridge). Lines starting with '!'
 * are handled as commands; any other input is ignored so stray terminal bytes never interfere.
 *
 * Commands:
 *   !PING                                   -> !OK PONG
 *   !LS <flash|sd> [dir]                    -> !OK <name:size,...>
 *   !PUT <flash|sd> <path> <size> <crc32>   -> !OK READY   (silences console logs)
 *   !D <seq> <crc32> <base64>               -> !OK <seq>   (1..192 raw bytes per chunk)
 *   !END                                    -> !OK STORED <size>
 *   !ABORT                                  -> !OK ABORTED
 *   !RM <flash|sd> <path>                   -> !OK
 *   !APPS                                   -> !OK <name=state,...>
 *   !START <name>                           -> !OK
 *   !STOP <name>                            -> !OK
 *   !BOOT [normal|safe]                     -> !OK <mode status>
 *   !WIFI [status|connect|disconnect]       -> !OK <link and Wi-Fi state>
 *   !REBOOT                                 -> !OK
 *
 * Errors always reply "!ERR <reason>\n".
 *
 * Hardware-independent: interacts through `Hooks` so the protocol is 100% tested on host.
 */

#include <cstddef>
#include <cstdint>

#include "kernel/kernel_api.h"

namespace kernel {

class UartLoader {
public:
    static constexpr size_t kLineCap  = 320;   ///< Fits !D + seq + crc + 256 base64 chars.
    static constexpr size_t kChunkMax = 192;   ///< Decoded bytes per !D chunk.

    struct Hooks {
        void (*tx)(const char* data, size_t len, void* ctx) = nullptr;
        void (*set_quiet)(bool quiet, void* ctx)            = nullptr; ///< Mute console logs during PUT.
        void (*reboot)(void* ctx)                           = nullptr;
        /// Boot-mode control for !BOOT. Writes a reply into @p out; false = error.
        bool (*boot)(const char* arg, char* out, size_t cap, void* ctx) = nullptr;
        /// Peer link control for !WIFI. Writes a complete reply line into @p out.
        bool (*wifi)(const char* arg, char* out, size_t cap, void* ctx) = nullptr;
        const KernelFsApi*     fs     = nullptr;
        const KernelAppletApi* applet = nullptr;
        void*                  ctx    = nullptr;
    };

    UartLoader() noexcept = default;
    explicit UartLoader(const Hooks& hooks) noexcept;

    void set_hooks(const Hooks& hooks) noexcept { hooks_ = hooks; }

    /** @brief Feed raw bytes received from UART. Complete lines trigger command handling. */
    void feed(const uint8_t* data, size_t len) noexcept;

    /** @brief Feed one received character. */
    void feed_char(char c) noexcept;

    /** @brief True while a !PUT file transfer is in progress. */
    bool transfer_active() const noexcept { return tx_active_; }

private:
    void handle_line(char* line) noexcept;
    void cmd_ls(char* args) noexcept;
    void cmd_put(char* args) noexcept;
    void cmd_data(char* args) noexcept;
    void cmd_end() noexcept;
    void cmd_abort(bool send_reply) noexcept;
    void cmd_rm(char* args) noexcept;
    void cmd_apps() noexcept;
    void cmd_start(char* args) noexcept;
    void cmd_stop(char* args) noexcept;
    void cmd_boot(char* args) noexcept;
    void cmd_wifi(char* args) noexcept;

    void reply(const char* text) noexcept;
    void reply_err(const char* reason) noexcept;

    Hooks        hooks_{};
    char         line_[kLineCap]{};
    size_t       line_len_ = 0;
    bool         line_overflow_ = false;

    bool         tx_active_   = false;
    KernelVolume tx_vol_      = KERNEL_VOL_FLASH;
    uint32_t     tx_expected_ = 0;
    uint32_t     tx_received_ = 0;
    uint32_t     tx_expect_crc_ = 0;
    uint32_t     tx_crc_state_  = 0xFFFFFFFFu;
    uint32_t     tx_next_seq_   = 0;
};

} // namespace kernel

#endif
