#ifndef ESP_AT_H
#define ESP_AT_H

#include <cstddef>
#include <cstdint>

/**
 * @brief Hardware-free ESP-AT protocol codec.
 *
 * Owns a fixed-capacity line assembler and exposes the pure helpers for framing
 * commands, classifying result lines, parsing +IPD packets and extracting an HTTP
 * request path. Free of registers, the OS and the heap, so the exact same code
 * runs in the host unit tests; the USART transport lives in esp_uart.*.
 */
class EspAt {
public:
    /** @brief Result categories produced by classify(). */
    enum class Kind : uint8_t {
        Other,          ///< Anything not matched below.
        Ok,             ///< "OK"
        Error,          ///< "ERROR"
        Fail,           ///< "FAIL" (e.g. a failed AT+CWJAP)
        Prompt,         ///< "> " data-send prompt
        WifiConnected,  ///< "WIFI CONNECTED"
        WifiGotIP,      ///< "WIFI GOT IP"
        CwJap,          ///< "+CWJAP:<n>" (n == 0 means success)
        CipStart,       ///< "+CIPSTART:<...>"
        Ipd,            ///< "+IPD,<...>:<data>"
        Connect,        ///< "CONNECT,<id>" - a server connection opened
        Closed,         ///< "CLOSED,<id>" - a server connection closed
    };

    /** @brief One completed response line, a view into this codec's buffer. */
    struct Line {
        const char* data;  ///< First byte of the line.
        uint16_t    len;   ///< Length in bytes, excluding the CRLF terminator.
    };

    /** @brief One parsed "+IPD,<id>,<len>:<payload...>" header. */
    struct Ipd {
        int         conn_id;      ///< Connection id (mux mode); 0 when absent.
        uint16_t    len;          ///< Total payload length the module will send.
        const char* payload;      ///< Payload bytes present on this line.
        uint16_t    payload_len;  ///< How many payload bytes this line holds.
    };

    static constexpr uint16_t kCapacity = 160;  ///< Maximum stored line length.

    /** @brief Drop any partially assembled line. */
    void reset();

    /** @brief Bytes buffered for the line currently in progress. */
    uint16_t pending() const;

    /**
     * @brief Consume one byte from the response stream.
     *
     * ESP-AT terminates every result line with CRLF and separates them with blank
     * lines, which are skipped.
     *
     * @param[in]  c    Byte to feed.
     * @param[out] out  Populated when a non-empty line is ready.
     * @return true when a line is ready in @p out; the referenced storage stays
     *         valid only until the next feed()/reset().
     */
    bool feed(char c, Line& out);

    /**
     * @brief Classify a completed line.
     * @param[in]  line  Line to inspect.
     * @param[out] arg   Optional: numeric value of +CWJAP:<n>, otherwise -1.
     * @return The line's category.
     */
    static Kind classify(const Line& line, int* arg = nullptr);

    /**
     * @brief Frame a command as "<cmd>\r\n" into @p dst.
     * @param[in]  cmd      Command text.
     * @param[out] dst      Destination buffer.
     * @param[in]  dst_cap  Capacity of @p dst.
     * @return Framed byte count, or 0 when the command does not fit.
     */
    static uint16_t frame(const char* cmd, char* dst, uint16_t dst_cap);

    /**
     * @brief Test whether a line begins with an ASCII prefix.
     * @param[in] line    Line to inspect.
     * @param[in] prefix  Bytes the line must start with.
     * @return true when the first strlen(prefix) bytes match.
     */
    static bool starts_with(const Line& line, const char* prefix);

    /**
     * @brief Parse a "+IPD," line into its header and the payload on this line.
     *
     * Accepts both the mux form "+IPD,<id>,<len>:..." and the single-connection
     * form "+IPD,<len>:...". The payload view may be shorter than @c len when the
     * data is spread over more lines; the request line that matters arrives on
     * this one.
     *
     * @param[in]  line  A line classified as Kind::Ipd.
     * @param[out] out   Filled on success.
     * @return true when the line is a well-formed +IPD header.
     */
    static bool parse_ipd(const Line& line, Ipd& out);

    /**
     * @brief Frame the send request announcing @p len payload bytes.
     *
     * Produces "AT+CIPSEND=<id>,<len>" in mux mode, the command the module answers
     * with its data prompt.
     *
     * @param[in]  conn_id  Connection to send on.
     * @param[in]  len      Payload bytes that will follow.
     * @param[out] dst      Destination buffer.
     * @param[in]  dst_cap  Capacity of @p dst.
     * @return Command length, or 0 when it does not fit.
     */
    static uint16_t cip_send_cmd(int conn_id, uint16_t len, char* dst, uint16_t dst_cap);

    /**
     * @brief Build the HTTP/1.1 response headers for one reply.
     *
     * The transport-side framing ends with the blank line separating headers from
     * the body; the body itself is sent separately.
     *
     * @param[in]  status     HTTP status line, e.g. "200 OK".
     * @param[in]  ctype      Content-Type value.
     * @param[in]  body_len   Body length announced in Content-Length.
     * @param[out] dst        Destination buffer.
     * @param[in]  dst_cap    Capacity of @p dst.
     * @param[in]  content_encoding  Content-Encoding value, or nullptr to omit the header.
     * @return Header length, or 0 when they do not fit.
     */
    static uint16_t http_head(const char* status, const char* ctype, uint32_t body_len,
                              char* dst, uint16_t dst_cap,
                              const char* content_encoding = nullptr);

    /**
     * @brief Extract the method and target path from an HTTP request line.
     *
     * Recognises "GET", "PUT" and "POST" followed by "<path> HTTP/..."; other methods
     * fail. The method is copied NUL-terminated (needs 5 bytes for "POST").
     * The path is copied NUL-terminated, truncated to fit, without query-string
     * stripping.
     *
     * @param[in]  data        Bytes of the request line.
     * @param[in]  len         Number of valid bytes at @p data.
     * @param[out] method      Destination for the method.
     * @param[in]  method_cap  Capacity of @p method.
     * @param[out] out         Destination for the path.
     * @param[in]  out_cap     Capacity of @p out.
     * @return true when the line is a served method and a path was extracted.
     */
    static bool http_request_target(const char* data, uint16_t len,
                                    char* method, uint16_t method_cap,
                                    char* out, uint16_t out_cap);

    /**
     * @brief Extract the target path from a GET request line.
     *
     * Same as http_request_target() but accepts only GET.
     *
     * @return true when the line is a GET and a path was extracted.
     */
    static bool http_get_path(const char* data, uint16_t len, char* out, uint16_t out_cap);

private:
    char     buf_[kCapacity];
    uint16_t n_ = 0;
};

#endif
