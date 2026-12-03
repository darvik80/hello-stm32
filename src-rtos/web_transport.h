#ifndef WEB_TRANSPORT_H
#define WEB_TRANSPORT_H

#include <cstddef>
#include <cstdint>

/**
 * @brief Proxy-supplied details of one request, for logging.
 *
 * Every field is NUL-terminated and empty when the client did not send the header.
 * Values are truncated to the capacity of the field.
 */
struct RequestInfo {
    char     method[8]        = {};   ///< "GET", "PUT" or "POST".
    char     forwarded_host[64] = {}; ///< X-Forwarded-Host (set by a reverse proxy).
    char     real_ip[64]      = {};   ///< X-Real-IP (set by a reverse proxy).
    char     upload_token[64] = {};   ///< X-Upload-Token. A secret: never logged.
    uint32_t content_length   = 0;    ///< Content-Length; 0 when absent.
    bool     body_accepted    = false; ///< The request body is held for read_body().
};

/**
 * @brief Source of a response body that is read piecewise, e.g. a file on flash.
 *
 * Lets the transport send a body larger than RAM: it asks for one chunk at a time.
 */
class BodyReader {
public:
    virtual ~BodyReader() = default;

    /**
     * @brief Copy the bytes at @p off, at most @p cap of them.
     * @return Bytes copied (> 0); 0 at the end of the body; -1 on error.
     */
    virtual int read(uint32_t off, uint8_t* dst, uint32_t cap) = 0;
};

/**
 * @brief Transport the HTTP server runs on.
 *
 * Abstracts where requests come from and how responses leave, so the HTTP applet stays
 * independent of the underlying link. A concrete adapter maps these calls onto a
 * specific protocol (ESP-AT over USART3: esp-at/esp_at_stream.h) and is the only
 * place that knows its framing, flow control and command syntax.
 */
class WebTransport {
public:
    virtual ~WebTransport() = default;

    /**
     * @brief Bring the link and the listening server up.
     *
     * Called again after a failure, so it may retry the whole bring-up.
     *
     * @param[in]  ssid     Network SSID.
     * @param[in]  pass     Network password.
     * @param[in]  port     TCP port to listen on.
     * @param[out] ip       Receives the station IP as text; NUL-terminated.
     * @param[in]  ip_cap   Capacity of @p ip.
     * @return true when the server is listening and @p ip is filled.
     */
    virtual bool open(const char* ssid, const char* pass, int port,
                      char* ip, uint16_t ip_cap) = 0;

    /**
     * @brief Block until one servable HTTP request line arrives.
     *
     * @param[out] conn_id   Connection identifier to reply on.
     * @param[out] path      Request target path, NUL-terminated.
     * @param[in]  path_cap  Capacity of @p path.
     * @param[out] info      Optional; receives the request's proxy headers.
     * @return true when a request was received and @p path is filled.
     */
    virtual bool receive(int& conn_id, char* path, uint16_t path_cap, RequestInfo* info) = 0;

    /**
     * @brief Read the next bytes of the body of the request just received on @p conn_id.
     *
     * Only meaningful when RequestInfo::body_accepted was set. Waits up to @p timeout_ms
     * for at least one byte while the body is incomplete.
     *
     * @return bytes copied (> 0); 0 when the body is complete; -1 on timeout or error.
     */
    virtual int read_body(int conn_id, uint8_t* dst, size_t cap, uint32_t timeout_ms) = 0;

    /**
     * @brief Send one complete HTTP/1.1 response on a connection.
     *
     * The adapter owns the wire framing (status line, headers, Content-Length and
     * any transport-side chunking); the server supplies only the semantics.
     *
     * @param[in] conn_id  Connection identifier from receive().
     * @param[in] status   HTTP status line, e.g. "200 OK".
     * @param[in] ctype    Content-Type value, e.g. "text/html; charset=utf-8".
     * @param[in] content_encoding  Content-Encoding value (e.g. "gzip"), or nullptr.
     * @param[in] body     Response body bytes.
     * @param[in] len      Body length.
     * @return true when the whole response was delivered.
     */
    virtual bool respond(int conn_id, const char* status, const char* ctype,
                         const char* content_encoding, const char* body, uint32_t len) = 0;

    /**
     * @brief Send one HTTP/1.1 response whose body is pulled from @p body in pieces.
     *
     * Same framing as respond(), but the body never has to fit in RAM. The reader
     * is asked for exactly @p len bytes; a short or failed read ends the response.
     *
     * @param[in] conn_id  Connection identifier from receive().
     * @param[in] status   HTTP status line, e.g. "200 OK".
     * @param[in] ctype    Content-Type value.
     * @param[in] content_encoding  Content-Encoding value, or nullptr.
     * @param[in] len      Body length the response announces.
     * @param[in] body     Source of the body bytes.
     * @return true when the whole response was delivered.
     */
    virtual bool respond_stream(int conn_id, const char* status, const char* ctype,
                                const char* content_encoding, uint32_t len,
                                BodyReader& body) = 0;

    /**
     * @brief Line rate the link currently runs at, in bit/s.
     *
     * Reported on the status page. 0 when the link has no notion of a rate.
     *
     * @return Rate in bit/s.
     */
    virtual uint32_t link_speed() const = 0;
};

#endif
