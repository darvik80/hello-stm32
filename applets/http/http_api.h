#ifndef APPLET_HTTP_API_H
#define APPLET_HTTP_API_H

/**
 * @file http_api.h
 * @brief Extended DLL API ("http.v1") exported by the `http` applet.
 *
 * Dependent applets (`site`, `store`, custom REST endpoints) resolve this table via:
 *
 *   const HttpApi* http = (const HttpApi*)kernel->applet->get_function("http", HTTP_API_NAME);
 *
 * and register event-driven request handlers in their `init()`, unregistering them in `deinit()`.
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HTTP_API_NAME "http.v1"

typedef int32_t HttpConnId;
typedef int32_t HttpHandlerId;    ///< >0 valid id, <=0 error.

/** @brief Parsed HTTP/1.1 request metadata passed to a handler's `on_headers`. */
typedef struct HttpRequest {
    HttpConnId  conn;
    const char* method;           ///< "GET", "PUT", "POST", ...
    const char* path;             ///< Request target without query string, e.g. "/flash/apps/site.app".
    uint32_t    content_length;   ///< Content-Length header value (0 when absent).
    const char* upload_token;     ///< X-Upload-Token header ("" when absent). Secret: do not log.
    const char* forwarded_host;   ///< X-Forwarded-Host header ("" when absent).
    const char* real_ip;          ///< X-Real-IP header ("" when absent).
} HttpRequest;

/** @brief Pull-based body source for streamed responses (e.g. files on flash). */
typedef struct HttpStreamSource {
    void* ctx;
    /** @brief Read up to @p cap bytes at offset @p off. >0 bytes, 0 EOF, <0 error. */
    int (*read)(void* ctx, uint32_t off, uint8_t* dst, uint32_t cap);
} HttpStreamSource;

/** @brief Return codes from HttpHandler::on_headers(). */
typedef enum HttpHeaderAction {
    HTTP_DECLINE   = 0,  ///< Handler does not want this request; try next handler / 404.
    HTTP_HANDLED   = 1,  ///< Handler already sent a complete response; close connection.
    HTTP_READ_BODY = 2,  ///< Handler accepted the request and wants on_body() + on_complete().
} HttpHeaderAction;

/** @brief Event-driven HTTP route handler registered by a dependent applet. */
typedef struct HttpHandler {
    HttpHeaderAction (*on_headers)(const HttpRequest* req, void* ctx);
    /** @brief Called for each body chunk when on_headers returned HTTP_READ_BODY. 1 to continue, 0 to abort. */
    int              (*on_body)(HttpConnId conn, const uint8_t* data, uint32_t len, void* ctx);
    /** @brief Called once all `content_length` body bytes arrived. Handler must send response. */
    void             (*on_complete)(HttpConnId conn, void* ctx);
    /** @brief Called if the client disconnected or errored mid-body. Clean up state (no respond needed). */
    void             (*on_abort)(HttpConnId conn, void* ctx);
    void*            ctx;
} HttpHandler;

/** @brief DLL interface table returned by `http` applet's `get_function("http.v1")`. */
typedef struct HttpApi {
    /**
     * @brief Register a route handler matching @p method (or "*" for any) and path @p prefix.
     * Longest matching prefix wins; handlers registered later break ties.
     */
    HttpHandlerId (*register_handler)(const char* method, const char* prefix,
                                      const HttpHandler* handler);

    /** @brief Unregister a previously registered handler. */
    void          (*unregister_handler)(HttpHandlerId id);

    /** @brief Send a complete HTTP/1.1 response and close @p conn. 1 when delivered. */
    int           (*respond)(HttpConnId conn, const char* status, const char* ctype,
                             const char* content_encoding, const char* body, uint32_t len);

    /** @brief Send a response whose body is streamed from @p src and close @p conn. 1 when delivered. */
    int           (*respond_stream)(HttpConnId conn, const char* status, const char* ctype,
                                    const char* content_encoding, uint32_t len,
                                    const HttpStreamSource* src);
} HttpApi;

#ifdef __cplusplus
}
#endif

#endif
