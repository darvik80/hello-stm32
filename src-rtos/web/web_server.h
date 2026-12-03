#ifndef WEB_SERVER_H
#define WEB_SERVER_H

#include <cstdint>

#include "applet/applet_dispatch.h"
#include "led.h"
#include "web_transport.h"

/**
 * @brief Mini HTTP server: hands requests to the applets, then to the built-in router.
 *
 * The server owns the request loop, the transport bring-up and the indicator. Routes
 * of its own (API, LED, IP, the 404 page) live in WebRouter. Everything else — the
 * site, file upload, volume format — is an applet loaded from flash; see
 * applet/applet_loader.h.
 *
 * Order for each request:
 *   1. GET of a path WebRouter owns: the router answers.
 *   2. Otherwise: the running applets are offered the request in slot order.
 *   3. Still unanswered: GET goes to the router (404 page); other methods get a 404.
 */
class WebServer {
public:
    /**
     * @param[in] transport  Link the server runs on.
     * @param[in] led        Indicator the web controls.
     */
    WebServer(WebTransport& transport, Led& led);

    /**
     * @brief Where requests that are not the router's go. Must outlive the server.
     *        nullptr disables applets: every such request is answered by the router.
     */
    void set_dispatch(applet::Dispatch* dispatch) noexcept;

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

    /** @brief Answer a request no applet and no route took: plain 404. */
    void answer_unhandled(int id, const char* method, const char* path);

    WebTransport&      transport_;
    Led&               led_;
    applet::Dispatch*  dispatch_ = nullptr;
    const char*       ssid_ = "";
    char              json_[96];   ///< Scratch for generated bodies; sized for the longest status.
    RequestInfo       info_;       ///< Proxy headers of the request being served (kept off the stack).
};

#endif
