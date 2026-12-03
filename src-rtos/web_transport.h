#ifndef WEB_TRANSPORT_H
#define WEB_TRANSPORT_H

#include <cstdint>

/**
 * @brief Client-side details of one request, for logging and diagnostics.
 *
 * Every field is NUL-terminated and empty when the client did not send the header.
 * Values are truncated to the capacity of the field.
 */
struct RequestInfo {
    char host[64]           = {};   ///< Host header as sent by the client.
    char forwarded_host[64] = {};   ///< X-Forwarded-Host (set by a reverse proxy).
    char real_ip[64]        = {};   ///< X-Real-IP (set by a reverse proxy).
};

/**
 * @brief Transport the HTTP server runs on.
 *
 * Abstracts where requests come from and how responses leave, so WebServer stays
 * independent of the underlying link. A concrete adapter maps these calls onto a
 * specific protocol (today ESP-AT over USART3; a different link tomorrow) and is
 * the only place that knows its framing, flow control and command syntax - see
 * esp_at_bridge.*.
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
     * @param[out] info      Optional; receives the request's host and proxy headers.
     * @return true when a request was received and @p path is filled.
     */
    virtual bool receive(int& conn_id, char* path, uint16_t path_cap, RequestInfo* info) = 0;

    /**
     * @brief Send one complete HTTP/1.1 response on a connection.
     *
     * The adapter owns the wire framing (status line, headers, Content-Length and
     * any transport-side chunking); the server supplies only the semantics.
     *
     * @param[in] conn_id  Connection identifier from receive().
     * @param[in] status   HTTP status line, e.g. "200 OK".
     * @param[in] ctype    Content-Type value, e.g. "text/html; charset=utf-8".
     * @param[in] body     Response body bytes.
     * @param[in] len      Body length.
     * @return true when the whole response was delivered.
     */
    virtual bool respond(int conn_id, const char* status, const char* ctype,
                         const char* body, uint32_t len) = 0;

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
