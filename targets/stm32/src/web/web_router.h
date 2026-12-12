#ifndef WEB_ROUTER_H
#define WEB_ROUTER_H

#include <cstdint>

/**
 * @brief HTTP request routing, free of the transport, the OS and the hardware.
 *
 * Maps a request path plus the indicator state it observes to a complete
 * response and, when the path asks for it, an action on the indicator. The page
 * template, the JSON rendering and the state transition live here rather than in
 * the http applet so that every branch is reachable without a board.
 */
class WebRouter {
public:
    /** @brief What a request asks the indicator to do. */
    enum class Action : uint8_t {
        None,      ///< Read-only request.
        LedOn,     ///< Switch the indicator on.
        LedOff,    ///< Switch the indicator off.
        LedToggle, ///< Invert the indicator.
    };

    /** @brief One rendered response, ready for WebTransport::respond(). */
    struct Response {
        Action      action;  ///< Indicator change the request implies.
        const char* status;  ///< HTTP status line, e.g. "200 OK".
        const char* ctype;   ///< Content-Type value.
        const char* body;    ///< Body bytes; generated bodies point into the caller's scratch.
        uint32_t    len;     ///< Body length.
        const char* content_encoding = nullptr; ///< Content-Encoding value (e.g. "gzip"), or nullptr.
    };

    /**
     * @brief Indicator state an action leaves behind.
     * @param[in] action The action from a routed request.
     * @param[in] now    State before the request.
     * @return State after it.
     */
    static bool apply(Action action, bool now);

    /**
     * @brief True when @p path is one of the routes this class answers (API, LED, IP).
     *
     * Everything else is offered to the applets first (the site, uploads).
     */
    static bool is_dynamic(const char* path);

    /**
     * @brief Route one request and render its answer.
     *
     * Generated JSON describes the state AFTER the returned action, so the caller
     * applies the action to the same @p led_now value it passed in. A body that
     * does not fit @p scratch yields a 500 response instead of truncated JSON.
     *
     * @param[in] path        Request target from EspAt::http_get_path.
     * @param[in] led_now     Indicator state before the request.
     * @param[in] ssid        Access point name reported by the status JSON.
     * @param[in] ip          Station IP reported by the status JSON and /ip.
     * @param[in] uart_baud   Current ESP link rate in bit/s, reported by the status JSON.
     * @param[out] scratch    Buffer for generated bodies.
     * @param[in] scratch_cap Capacity of @p scratch.
     * @return The response; unknown paths give the HTML 404 page. The site itself
     *         (including "/") is not routed here: the site applet serves it.
     */
    static Response dispatch(const char* path, bool led_now, const char* ssid, const char* ip,
                             uint32_t uart_baud, char* scratch, uint16_t scratch_cap);
};

#endif
