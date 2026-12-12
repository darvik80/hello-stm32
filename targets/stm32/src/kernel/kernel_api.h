#ifndef KERNEL_KERNEL_API_H
#define KERNEL_KERNEL_API_H

/**
 * @file kernel_api.h
 * @brief Binary interface (ABI 4) between the firmware microkernel and DLL-style applets.
 *
 * The microkernel owns hardware drivers, filesystems, the network adapter, crypto/TLS,
 * configuration, the cooperative event loop and the module loader. It knows nothing about
 * HTTP, websites, CoAP, MQTT or IoT protocols.
 *
 * Each applet is a relocatable image linked at address 0 whose entry point in section
 * `.applet_info` is an AppletModule:
 *   - `init(const KernelApi*)` binds to kernel services and any dependent applets;
 *   - `deinit()` unregisters callbacks/handlers/timers before unload;
 *   - `get_function(name)` exposes the applet's own extended API (DLL-style) to other applets.
 *
 * All types are plain C with fixed-width integers so the kernel and applets compiled by
 * the same toolchain agree on ABI layout without linking against each other.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Microkernel / DLL applet ABI version. */
#define KERNEL_ABI 4u

/** @brief Pack semantic version into uint32_t. */
#define KERNEL_VERSION(maj, min, pat) \
    ((((uint32_t)(maj) & 0xFFu) << 16) | (((uint32_t)(min) & 0xFFu) << 8) | ((uint32_t)(pat) & 0xFFu))

struct KernelApi;

//==============================================================================
// 1. System & memory (KernelSysApi)
//==============================================================================

typedef struct KernelMetrics {
    uint32_t uptime_s;
    uint32_t cpu_permille;        ///< CPU busy time in 0.1 % units (0..1000).
    uint32_t free_ram_bytes;
    uint32_t min_free_ram_bytes;
    uint32_t total_ram_bytes;
    uint32_t flash_used_bytes;
    uint32_t flash_total_bytes;
} KernelMetrics;

typedef struct KernelCcmMetrics {
    uint32_t ccm_used_bytes;      ///< Static CCMRAM usage (_eccmram - _sccmram), includes crypto pool.
    uint32_t ccm_total_bytes;     ///< Total CCMRAM capacity (64 KiB on STM32F407).
    uint32_t crypto_pool_bytes;   ///< Static mbedTLS allocator pool size in CCMRAM.
} KernelCcmMetrics;

typedef struct KernelSysApi {
    uint32_t (*now_ms)(void);
    uint32_t (*uptime_s)(void);
    void     (*reboot)(uint32_t delay_ms);
    void*    (*alloc)(size_t size);
    void     (*free)(void* ptr);
    void     (*metrics)(KernelMetrics* out);
    void     (*ccm_metrics)(KernelCcmMetrics* out);
} KernelSysApi;

//==============================================================================
// 2. Cooperative event loop (KernelLoopApi)
//==============================================================================

typedef int32_t KernelTimerId;      ///< >0 valid id, <=0 error.
typedef int32_t KernelEventSubId;   ///< >0 valid id, <=0 error.

typedef enum KernelEvent {
    KERNEL_EVT_NET_UP   = 1,        ///< Network adapter gained connectivity (arg = ip string).
    KERNEL_EVT_NET_DOWN = 2,        ///< Network adapter lost connectivity.
    KERNEL_EVT_APP_CHG  = 3,        ///< An applet changed state (arg = applet name).
} KernelEvent;

typedef void (*KernelCallback)(void* ctx);
typedef void (*KernelEventFn)(KernelEvent evt, const void* arg, void* ctx);

typedef struct KernelLoopApi {
    /** @brief Schedule a callback after @p delay_ms. If @p repeat != 0, fires periodically. */
    KernelTimerId    (*timer_add)(uint32_t delay_ms, int repeat, KernelCallback cb, void* ctx);
    /** @brief Cancel an active timer. Safe to call with an expired or invalid id. */
    void             (*timer_cancel)(KernelTimerId id);
    /** @brief Queue a callback to run on the event loop thread. Thread/ISR-safe. 1 on success. */
    int              (*post)(KernelCallback cb, void* ctx);
    /** @brief Subscribe to a kernel event. Returns >0 subscription id, or 0 on failure. */
    KernelEventSubId (*on_event)(KernelEvent evt, KernelEventFn cb, void* ctx);
    /** @brief Unsubscribe a listener registered with on_event(). */
    void             (*off_event)(KernelEventSubId id);
} KernelLoopApi;

//==============================================================================
// 3. Logging (KernelLogApi)
//==============================================================================

typedef enum KernelLogLevel {
    KERNEL_LOG_DEBUG = 0,
    KERNEL_LOG_INFO  = 1,
    KERNEL_LOG_WARN  = 2,
    KERNEL_LOG_ERROR = 3,
} KernelLogLevel;

typedef void (*KernelLogSink)(uint32_t ts_ms, KernelLogLevel level,
                              const char* tag, const char* msg, void* ctx);

typedef struct KernelLogApi {
    void           (*write)(KernelLogLevel level, const char* tag, const char* msg);
    void           (*set_sink)(KernelLogSink sink, KernelLogLevel min_level, void* ctx);
    KernelLogLevel (*level)(void);
    void           (*set_level)(KernelLogLevel level);
} KernelLogApi;

//==============================================================================
// 4. Hardware / Board (KernelHwApi)
//==============================================================================

typedef struct KernelBoardInfo {
    const char* app_name;
    const char* version;
    const char* vendor;
    const char* model;
    const char* chip;
} KernelBoardInfo;

typedef struct KernelHwApi {
    int  (*led_get)(uint8_t index);
    void (*led_set)(uint8_t index, int on);
    void (*board_info)(KernelBoardInfo* out);
} KernelHwApi;

//==============================================================================
// 5. Configuration / Secrets (KernelConfigApi)
//==============================================================================

typedef enum KernelIotTransport {
    KERNEL_IOT_MQTT = 0,
    KERNEL_IOT_COAP = 1,
} KernelIotTransport;

typedef struct KernelConfigApi {
    const char*        (*wifi_ssid)(void);
    const char*        (*wifi_pass)(void);
    const char*        (*upload_token)(void);
    const char*        (*iot_host)(void);
    uint16_t           (*iot_port)(void);        /* reserved (ABI 4): NULL, iot.app picks the port */
    const char*        (*iot_product)(void);
    const char*        (*iot_device)(void);
    const char*        (*iot_token)(void);
    KernelIotTransport (*iot_transport)(void);  /* reserved (ABI 4): NULL, transport is chosen at run time */
    int                (*iot_dtls)(void);
} KernelConfigApi;

//==============================================================================
// 6. Filesystem (KernelFsApi)
//==============================================================================

typedef enum KernelVolume {
    KERNEL_VOL_CARD  = 0,           ///< microSD card (/fs/).
    KERNEL_VOL_FLASH = 1,           ///< On-board SPI flash (/flash/).
} KernelVolume;

typedef struct KernelFileStat {
    uint32_t size;
    int      is_dir;
} KernelFileStat;

/** @brief Directory listing callback. Return 0 to stop iteration, non-zero to continue. */
typedef int (*KernelDirCb)(const char* name, uint32_t size, int is_dir, void* ctx);

typedef struct KernelFsApi {
    int  (*mounted)(KernelVolume vol);
    int  (*usage)(KernelVolume vol, uint32_t* used_blocks, uint32_t* total_blocks,
                  uint32_t* block_size);
    int  (*stat)(KernelVolume vol, const char* path, KernelFileStat* out);
    int  (*list_dir)(KernelVolume vol, const char* path, KernelDirCb cb, void* ctx);
    int  (*remove)(KernelVolume vol, const char* path);

    int  (*open_read)(KernelVolume vol, const char* path, uint32_t* size);
    int  (*read_at)(KernelVolume vol, uint32_t off, uint8_t* dst, uint32_t cap);
    void (*close_read)(KernelVolume vol);

    int  (*write_begin)(KernelVolume vol, const char* path);
    int  (*write_chunk)(KernelVolume vol, const uint8_t* data, uint32_t len);
    int  (*write_end)(KernelVolume vol);
    void (*write_abort)(KernelVolume vol);

    int  (*format)(KernelVolume vol);
} KernelFsApi;

//==============================================================================
// 7. Event-driven Network Adapter (KernelNetApi)
//==============================================================================

typedef int32_t KernelSocket;       ///< >=0 valid socket handle, <0 error.
#define KERNEL_INVALID_SOCKET ((KernelSocket)-1)

typedef enum KernelSockProto {
    KERNEL_PROTO_TCP = 0,
    KERNEL_PROTO_UDP = 1,
} KernelSockProto;

typedef struct KernelNetCallbacks {
    void (*on_accept)(KernelSocket listener, KernelSocket client, void* ctx);
    void (*on_recv)(KernelSocket sock, const uint8_t* data, uint32_t len, void* ctx);
    void (*on_close)(KernelSocket sock, int reason, void* ctx);
} KernelNetCallbacks;

typedef struct KernelNetApi {
    int          (*is_up)(void);
    const char*  (*ip)(void);
    uint32_t     (*link_speed)(void);
    uint8_t      (*max_sockets)(void);

    /** @brief Start a TCP server on @p port. Incoming clients invoke cb->on_accept. */
    KernelSocket (*listen)(uint16_t port, const KernelNetCallbacks* cb, void* ctx);
    /** @brief Open an outbound TCP or UDP socket. */
    KernelSocket (*connect)(KernelSockProto proto, const char* host, uint16_t port,
                            const KernelNetCallbacks* cb, void* ctx);
    /** @brief Replace callbacks/ctx for a socket (e.g. an accepted client socket). 1 on ok. */
    int          (*set_callbacks)(KernelSocket sock, const KernelNetCallbacks* cb, void* ctx);
    /** @brief Send bytes on a socket. Returns bytes sent (>=0) or <0 on error. */
    int32_t      (*send)(KernelSocket sock, const uint8_t* data, uint32_t len);
    /** @brief Close a socket or listener. */
    void         (*close)(KernelSocket sock);
} KernelNetApi;

//==============================================================================
// 8. Crypto & TLS/DTLS (KernelCryptoApi)
//==============================================================================

typedef struct KernelTlsSession KernelTlsSession;

typedef struct KernelTlsConfig {
    int            is_dtls;         ///< 0 = TLS over TCP, 1 = DTLS over UDP.
    const char*    psk_identity;
    const uint8_t* psk_key;
    uint32_t       psk_key_len;
    const char*    server_name;     ///< Optional SNI for TLS; NULL for DTLS-PSK.
} KernelTlsConfig;

typedef struct KernelTlsCallbacks {
    void (*on_connected)(KernelTlsSession* sess, void* ctx);
    void (*on_recv)(KernelTlsSession* sess, const uint8_t* data, uint32_t len, void* ctx);
    void (*on_close)(KernelTlsSession* sess, int reason, void* ctx);
} KernelTlsCallbacks;

typedef struct KernelCryptoApi {
    /** @brief Fill @p out with hardware-seeded cryptographic random bytes. 1 on success. */
    int  (*rng)(uint8_t* out, uint32_t len);
    /** @brief SHA-256 digest (32 bytes). 1 on success. */
    int  (*sha256)(const uint8_t* data, uint32_t len, uint8_t out32[32]);
    /** @brief HMAC-SHA256 (32 bytes). 1 on success. */
    int  (*hmac_sha256)(const uint8_t* key, uint32_t key_len,
                        const uint8_t* data, uint32_t len, uint8_t out32[32]);
    /** @brief AES-128-CCM authenticated encryption. 1 on success. */
    int  (*aes_ccm_encrypt)(const uint8_t key16[16],
                            const uint8_t* iv, uint32_t iv_len,
                            const uint8_t* aad, uint32_t aad_len,
                            const uint8_t* plain, uint32_t len,
                            uint8_t* cipher, uint8_t* tag, uint32_t tag_len);
    /** @brief AES-128-CCM authenticated decryption. 1 when tag matches. */
    int  (*aes_ccm_decrypt)(const uint8_t key16[16],
                            const uint8_t* iv, uint32_t iv_len,
                            const uint8_t* aad, uint32_t aad_len,
                            const uint8_t* cipher, uint32_t len,
                            const uint8_t* tag, uint32_t tag_len,
                            uint8_t* plain);

    /** @brief Wrap an open KernelSocket in a TLS or DTLS session. NULL on failure. */
    KernelTlsSession* (*tls_wrap)(KernelSocket sock, const KernelTlsConfig* cfg,
                                  const KernelTlsCallbacks* cb, void* ctx);
    /** @brief Encrypt and send plaintext through a TLS/DTLS session. >=0 sent, <0 error. */
    int32_t           (*tls_send)(KernelTlsSession* sess, const uint8_t* data, uint32_t len);
    /** @brief Close and free a TLS/DTLS session (does not close the underlying socket if caller owns it). */
    void              (*tls_close)(KernelTlsSession* sess);
} KernelCryptoApi;

//==============================================================================
// 9. Applet / DLL Manager (KernelAppletApi)
//==============================================================================

typedef enum KernelAppletState {
    KERNEL_APP_STOPPED = 0,
    KERNEL_APP_RUNNING = 1,
    KERNEL_APP_FAILED  = 2,
    KERNEL_APP_MISSING = 3,
} KernelAppletState;

typedef struct KernelAppletStatus {
    const char*       name;
    KernelAppletState state;
    uint32_t          version;
    uint32_t          mem_bytes;
    uint32_t          refcount;
    const char*       error;
} KernelAppletStatus;

typedef struct KernelAppletApi {
    /** @brief Load and start applet @p name (and its declared dependencies). 1 on ok. */
    int               (*load)(const char* name, char* err, uint32_t err_cap);
    /** @brief Stop and unload applet @p name (fails if another running applet depends on it). 1 on ok. */
    int               (*unload)(const char* name, char* err, uint32_t err_cap);
    /** @brief Current state of applet @p name. */
    KernelAppletState (*state)(const char* name);
    /** @brief Resolve an exported function or API table from a running applet (DLL GetProcAddress). */
    void*             (*get_function)(const char* applet_name, const char* func_name);
    /** @brief Number of known applet slots. */
    uint32_t          (*count)(void);
    /** @brief Fill @p out for slot @p index. 1 when valid. */
    int               (*info)(uint32_t index, KernelAppletStatus* out);
} KernelAppletApi;

//==============================================================================
// 10. Operator console (KernelConsoleApi): USART2 and the SWD bridge
//==============================================================================

typedef struct KernelConsoleApi {
    /** @brief Write raw bytes to USART2 and to the SWD bridge. */
    void     (*write)(const char* data, uint32_t len);
    /** @brief Drain received bytes (USART2 first, then SWD bridge). Returns bytes copied. */
    uint32_t (*read)(uint8_t* dst, uint32_t cap);
    /** @brief Mute (1) or unmute (0) kernel log output on the console (during file uploads). */
    void     (*set_mute)(int mute);
    /** @brief `!BOOT` backend: empty arg = status, "normal" / "safe" = next-boot mode. 1 on ok. */
    int      (*boot_command)(const char* arg, char* out, uint32_t cap);
} KernelConsoleApi;

//==============================================================================
// 11. Network control (KernelNetCtlApi): peer link status, Wi-Fi and OTA
//==============================================================================

/** @brief Netlink/Wi-Fi snapshot for !WIFI and diagnostics. */
typedef struct KernelNetCtlStatus {
    uint32_t baud;              ///< Negotiated line rate, bit/s.
    uint32_t peer_version;      ///< Packed C3 firmware version.
    uint32_t uptime_s;          ///< Board uptime.
    uint32_t rx_frames;         ///< Frames accepted from the C3.
    uint32_t tx_frames;         ///< Frames sent to the C3.
    uint32_t crc_errors;        ///< Link frames dropped on CRC/COBS.
    uint32_t oversize;          ///< Link frames dropped as oversize.
    int32_t  rssi;              ///< dBm, 0 when not associated.
    uint16_t tx_credit;         ///< Bytes the C3 currently accepts.
    uint8_t  ready;             ///< HELLO handshake completed.
    uint8_t  associated;        ///< Wi-Fi associated (L2 up).
    uint8_t  has_ip;            ///< DHCP lease bound on wl0.
    uint8_t  needs_provisioning;///< C3 has no stored credentials.
    uint8_t  channel;           ///< Wi-Fi channel.
    uint8_t  ip[16];            ///< NUL-terminated dotted quad of wl0.
    uint8_t  ssid[33];          ///< NUL-terminated SSID reported by the C3.
} KernelNetCtlStatus;

typedef struct KernelNetCtlApi {
    /** @brief Copy the current link/Wi-Fi snapshot. 1 on success. */
    int  (*status)(KernelNetCtlStatus* out);
    /** @brief Ask the C3 to reconnect with its stored credentials. 1 on ok. */
    int  (*wifi_connect)(void);
    /** @brief Ask the C3 to drop the association. 1 on ok. */
    int  (*wifi_disconnect)(void);
    /** @brief Start a C3 firmware update of @p size bytes with SHA-256 @p sha256. */
    int  (*ota_begin)(uint32_t size, const uint8_t sha256[32]);
    /** @brief Send the next image chunk; @p len <= 1520. 1 on ok. */
    int  (*ota_write)(const uint8_t* data, uint32_t len);
    /** @brief Finish and verify the image; the C3 restarts on success. */
    int  (*ota_end)(void);
    /** @brief Discard a partial image. */
    void (*ota_abort)(void);
} KernelNetCtlApi;

//==============================================================================
// Root KernelApi & AppletModule entry descriptor
//==============================================================================

/**
 * Field order is part of the ABI: new tables are only appended, so applets built
 * against an older header keep working. `console` was appended for uart.app; an
 * applet that needs it must be loaded by firmware that provides it.
 */
typedef struct KernelApi {
    uint32_t               abi;     ///< KERNEL_ABI
    const KernelSysApi*    sys;
    const KernelLoopApi*   loop;
    const KernelLogApi*    log;
    const KernelHwApi*     hw;
    const KernelConfigApi* config;
    const KernelFsApi*     fs;
    const KernelNetApi*    net;
    const KernelCryptoApi* crypto;
    const KernelAppletApi* applet;
    const KernelConsoleApi* console;   ///< Appended in ABI 4 (uart.app).
    const KernelNetCtlApi* netctl;     ///< Appended in ABI 4 (peer status, Wi-Fi, OTA).
} KernelApi;

/**
 * @brief Entry table at the start of every ABI 4 applet image (section `.applet_info`).
 */
typedef struct AppletModule {
    uint32_t           abi;         ///< Must equal KERNEL_ABI.
    const char*        name;        ///< Applet name, matching AppletHeader::name.
    uint32_t           version;     ///< Packed KERNEL_VERSION(maj, min, pat).
    const char* const* deps;        ///< Names of applets that must be loaded before init().
    uint32_t           dep_count;
    int              (*init)(const KernelApi* kernel);  ///< 0 on success, non-zero error code.
    void             (*deinit)(void);                   ///< Clean up handlers/timers/sockets.
    void*            (*get_function)(const char* name); ///< Exported functions / API tables.
} AppletModule;

#ifdef __cplusplus
}
#endif

#endif
