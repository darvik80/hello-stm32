#ifndef APPLET_APPLET_ABI_H
#define APPLET_APPLET_ABI_H

/**
 * @file applet_abi.h
 * @brief Binary interface between the firmware core and an applet loaded from flash.
 *
 * An applet is a separate program linked for one fixed SRAM slot. The core copies
 * the image from /flash/apps/<name>.app into that slot, checks it, and then calls
 * into it. The applet calls back into the core only through AppletHost, so the
 * applet needs no libc, no RTOS and no symbols from the firmware.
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
#define APPLET_ABI       1u
/** @brief Capacity of the name field in AppletHeader, NUL included. */
#define APPLET_NAME_CAP  16u

/**
 * @brief Header of a .app file. Stored little-endian, 48 bytes, followed by the image.
 *
 * The image is the linked applet, byte for byte, starting at @p load_addr. Its first
 * bytes are an AppletInfo. Its zero-initialised data (.bss) is not stored: the core
 * clears [image_size, mem_size) after the copy.
 */
typedef struct AppletHeader {
    uint32_t magic;                    ///< APPLET_MAGIC.
    uint16_t abi;                      ///< APPLET_ABI.
    uint16_t header_size;              ///< sizeof(AppletHeader), so a future header can grow.
    uint32_t load_addr;                ///< SRAM address the image is linked for.
    uint32_t image_size;               ///< Bytes of image stored after the header.
    uint32_t mem_size;                 ///< Image plus zeroed .bss, from load_addr.
    uint32_t image_crc32;              ///< CRC-32 (IEEE, as zlib) of the image bytes.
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
} AppletHost;

/**
 * @brief Entry points of an applet. Stored at the start of the image (section .applet_info).
 */
typedef struct AppletInfo {
    uint32_t    abi;                    ///< APPLET_ABI the applet was built against.
    const char* name;                   ///< Same as the header name.
    /// True when this applet wants the request. Called before handle(); must not touch storage.
    int (*claims)(const AppletRequest* req);
    /// Answer the request. 1 when answered, 0 to let the core answer (e.g. 404).
    int (*handle)(const AppletHost* host, const AppletRequest* req);
} AppletInfo;

#ifdef __cplusplus
}
#endif

#endif // APPLET_APPLET_ABI_H
