#ifndef WEB_SERVER_H
#define WEB_SERVER_H

#include <cstdint>

#include "led.h"
#include "web_transport.h"

/**
 * @brief Mini HTTP server: asks the router what to answer, then moves bytes.
 *
 * Application-only. Routing, rendering and the indicator transition live in
 * WebRouter; how requests arrive and responses leave lives in WebTransport. What
 * remains here is the resident bring-up and request loop plus the single effect a
 * request has on hardware.
 */
class WebServer {
public:
    /**
     * @param[in] transport  Link the server runs on.
     * @param[in] led        Indicator the web controls.
     */
    WebServer(WebTransport& transport, Led& led);

    /**
     * @brief Bring the transport up and serve HTTP until power-on ends.
     *
     * Never returns on success: the request loop is the intent for a resident
     * server. Retries the transport bring-up while it keeps failing.
     *
     * @param[in] ssid  Access point SSID (reported on the status page).
     * @param[in] pass  Access point password.
     * @param[in] port  TCP port the transport listens on.
     */
    [[noreturn]] void run(const char* ssid, const char* pass, int port);

    /**
     * @brief Route and answer at most one request.
     *
     * A LED-changing route takes effect only after the response is built, so the
     * answer describes the state the request leaves behind.
     *
     * @param[in] ip  Station IP to report.
     * @return true when a request was handled, false when the transport had none.
     */
    bool serve_once(const char* ip);

private:
    /** @brief Serve requests forever; never returns. */
    void serve_loop(const char* ip);

    WebTransport& transport_;
    Led&          led_;
    const char*   ssid_ = "";
    char          json_[96];   ///< Scratch for generated bodies; sized for the longest status.
    RequestInfo   info_;       ///< Proxy headers of the request being served (kept off the stack).
};

#endif
