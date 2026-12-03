#ifndef APPLET_APPLET_ABI_H
#define APPLET_APPLET_ABI_H

/**
 * @file applet_abi.h
 * @brief Binary interface between the firmware core and an applet loaded from flash.
 *
 * An applet is a relocatable program, like a shared library. It is linked at address 0
 * and the core places it at any free block of applet RAM (applet/applet_arena.h): the
 * core adds the block base to every absolute address in the image, listed in the
 * relocation table of the .app file. So no applet has a fixed address.
 *
 * Applets reach each other through symbols:
 *  - an applet offers functions or data in its export table (AppletExport);
 *  - an applet takes a symbol from another applet through its import table
 *    (AppletImport): the core starts that applet first, when it is not running, and
 *    stores the symbol's address in the importer's slot before the importer runs.
 *
 * The core calls into an applet through AppletInfo, and the applet calls back into the
 * core only through AppletHost, so it needs no libc, no RTOS and no firmware symbols.
 *
 * Everything here is plain C, with fixed-size integers, so the core and the applet
 * (both built by the same toolchain) agree on the layout.
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Magic at the start of every .app file: "APPL" as little-endian bytes. */
#define APPLET_MAGIC     0x4C505041u
/** @brief Version of this interface. The core refuses any other value. */
#define APPLET_ABI       3u
/** @brief Capacity of the name field in AppletHeader, NUL included. */
#define APPLET_NAME_CAP  16u

/**
 * @brief Header of a .app file. Stored little-endian, 48 bytes, followed by the image
 * and then the relocation table:
 *
 *   AppletHeader | image (image_size bytes) | reloc_count x uint32 offsets
 *
 * The image is the linked applet, byte for byte, linked at address 0. Its zero-initialised
 * data (.bss) is not stored: the core clears [image_size, mem_size) after the copy.
 * Each relocation offset names a word inside the image; the core adds the block base to it.
 */
typedef struct AppletHeader {
    uint32_t magic;                    ///< APPLET_MAGIC.
    uint16_t abi;                      ///< APPLET_ABI.
    uint16_t header_size;              ///< sizeof(AppletHeader), so a future header can grow.
    uint32_t reloc_count;              ///< Words of the image that hold absolute addresses.
    uint32_t image_size;               ///< Bytes of image stored after the header.
    uint32_t mem_size;                 ///< Image plus zeroed .bss, from the block base.
    uint32_t image_crc32;              ///< CRC-32 (IEEE, as zlib) of the image bytes, then of the relocation table bytes.
    char     name[APPLET_NAME_CAP];    ///< Applet name, NUL-terminated ("site", "store").
    uint32_t reserved[2];              ///< Zero.
} AppletHeader;

/**
 * @brief One HTTP request, as the core hands it to an applet.
 *
 * Strings point into the core's request buffers and stay valid for the call only.
 */
typedef struct AppletRequest {
    int         conn_id;           ///< Connection to answer on.
    const char* method;            ///< "GET", "PUT" or "POST".
    const char* path;              ///< Request target, e.g. "/fs/a.txt".
    uint32_t    content_length;    ///< Content-Length; 0 when absent.
    int         body_accepted;     ///< Non-zero when the body is held for read_body().
    const char* upload_token;      ///< X-Upload-Token as sent. A secret: do not log it.
    const char* forwarded_host;    ///< X-Forwarded-Host, "" when absent.
    const char* real_ip;           ///< X-Real-IP, "" when absent.
} AppletRequest;

/**
 * @brief Proxy headers and body facts of the request the transport just received.
 *
 * Filled by AppletHost::receive(). Every string is NUL-terminated and "" when absent.
 */
typedef struct AppletRequestInfo {
    char     method[8];            ///< "GET", "PUT" or "POST".
    char     forwarded_host[64];   ///< X-Forwarded-Host.
    char     real_ip[64];          ///< X-Real-IP.
    char     upload_token[64];     ///< X-Upload-Token. A secret: do not log it.
    uint32_t content_length;       ///< Content-Length; 0 when absent.
    int      body_accepted;        ///< Non-zero when the body is held for read_body().
} AppletRequestInfo;

/**
 * @brief Source of a response body the core pulls in pieces (a file on flash).
 */
typedef struct AppletFileSource {
    void* ctx;                                                  ///< Passed back to read().
    int (*read)(void* ctx, uint32_t off, uint8_t* dst, uint32_t cap); ///< >0 bytes, 0 end, <0 error.
} AppletFileSource;

/** @brief Storage volume an applet can address. */
typedef enum AppletVolume {
    APPLET_VOL_CARD  = 0,   ///< microSD card, /fs/.
    APPLET_VOL_FLASH = 1,   ///< On-board W25Q16, /flash/.
} AppletVolume;

/**
 * @brief Services the core offers to an applet. Passed to every AppletInfo::handle call.
 *
 * Return values: functions that report success return 1 or 0; reads return a byte
 * count, 0 at the end, or -1 on error. Each volume call is serialised by the core, so
 * an applet may call them freely from its request handler.
 */
typedef struct AppletHost {
    uint32_t abi;                       ///< APPLET_ABI of the core.
    const char* upload_token;           ///< Token the core expects; "" disables uploads.

    /// Send a whole response. 1 when delivered.
    int (*respond)(int conn, const char* status, const char* ctype,
                   const char* content_encoding, const char* body, uint32_t len);
    /// Send a response whose body is pulled through @p src. 1 when delivered.
    int (*respond_file)(int conn, const char* status, const char* ctype,
                        const char* content_encoding, uint32_t len,
                        const AppletFileSource* src);
    /// Read the next body bytes of a request. >0 bytes, 0 when complete, -1 on timeout.
    int (*read_body)(int conn, uint8_t* dst, uint32_t cap, uint32_t timeout_ms);

    /// Open a file for reading; its size goes to @p size. 1 when it opened.
    int (*file_open)(AppletVolume vol, const char* path, uint32_t* size);
    /// Read @p cap bytes at @p off of the open file. Same return as read_body.
    int (*file_read)(AppletVolume vol, uint32_t off, uint8_t* dst, uint32_t cap);
    /// Close the file opened by file_open().
    void (*file_close)(AppletVolume vol);

    /// Begin a streamed write of @p name (relative to the volume root). 1 on success.
    int (*write_begin)(AppletVolume vol, const char* name);
    /// Append bytes to the open write. 1 on success.
    int (*write_chunk)(AppletVolume vol, const uint8_t* data, uint32_t len);
    /// Commit the write under its final name. 1 on success.
    int (*write_end)(AppletVolume vol);
    /// Discard the open write. Safe after a failed write_end().
    void (*write_abort)(AppletVolume vol);
    /// Erase the volume and create an empty filesystem. Destroys its files. 1 on success.
    int (*format)(AppletVolume vol);

    /// Write one line to the device log, tagged with the applet's name.
    void (*log)(const char* msg);
    /// Milliseconds since boot.
    uint32_t (*now_ms)(void);

    /// Wait for the next HTTP request. 1 when one arrived (its path goes to @p path and
    /// its headers to @p info), 0 when none came in time. Only the http applet calls it.
    int (*receive)(int* conn, char* path, uint32_t path_cap, AppletRequestInfo* info);
    /// Indicator state: 1 when on.
    int (*led_get)(void);
    /// Drive the indicator; @p on is 0 or 1.
    void (*led_set)(int on);
    /// Current link rate in bit/s; 0 when unknown.
    uint32_t (*link_speed)(void);
    /// Access point name the board joined, "" before the link is up.
    const char* (*ssid)(void);
    /// Station IP the board holds, "" before the link is up.
    const char* (*ip)(void);
    /// Offer a request to the running applets, in table order. 1 when one answered it.
    int (*dispatch)(const AppletRequest* req);
} AppletHost;

/**
 * @brief A symbol an applet offers to others. Entries live in the applet's image.
 */
typedef struct AppletExport {
    const char* name;   ///< Symbol name, NUL-terminated. Unique within the applet.
    const void* addr;   ///< Function or data in this image (Thumb bit set for functions).
} AppletExport;

/**
 * @brief A symbol an applet takes from another applet. Entries live in the image.
 *
 * The core starts @p module when it is not running, finds @p name among its exports and
 * stores the address in @p slot. The importer calls through the slot, e.g.
 * `((int (*)(int))slot)(x)`, so the slot must be a word of the importer's own data.
 */
typedef struct AppletImport {
    const char* module; ///< Name of the applet that exports the symbol (its file stem).
    const char* name;   ///< Symbol name in that applet.
    void**      slot;   ///< Receives the symbol's address. Word-aligned, in the image.
} AppletImport;

/**
 * @brief Entry points and link tables of an applet. Stored at the start of the image
 * (section .applet_info), so the core finds them at the block base.
 *
 * claims/handle are both set for an applet that answers requests the core offers it.
 * serve is set only for the web server applet ("http"): the core calls it in a loop to
 * take the next request off the transport. A library applet (only exports) leaves
 * all three null. Tables not used are null with a count of 0.
 */
typedef struct AppletInfo {
    uint32_t    abi;                    ///< APPLET_ABI the applet was built against.
    const char* name;                   ///< Same as the header name.
    /// True when this applet wants the request. Called before handle(); must not touch storage.
    int (*claims)(const AppletRequest* req);
    /// Answer the request. 1 when answered, 0 to let the core answer (e.g. 404).
    int (*handle)(const AppletHost* host, const AppletRequest* req);
    const AppletExport* exports;        ///< Symbols offered to other applets.
    uint32_t            n_exports;
    const AppletImport* imports;        ///< Symbols taken from other applets.
    uint32_t            n_imports;
    /// Serve at most one HTTP request (the web server applet only). 1 when one was handled.
    int (*serve)(const AppletHost* host);
} AppletInfo;

#ifdef __cplusplus
}
#endif

#endif // APPLET_APPLET_ABI_H
