#ifndef COAP_API_H
#define COAP_API_H

/**
 * @file coap_api.h
 * @brief Extended C API ("coap.v1") exported by the `coap` applet.
 *
 * Pure RFC 7252 CoAP + RFC 7641 Observe + RFC 7959 Block-Wise client built on
 * KernelNetApi (UDP), KernelCryptoApi (optional DTLS 1.2 PSK), and KernelLoopApi.
 * Zero IoT or application-specific logic lives here.
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define COAP_API_V1_NAME "coap.v1"

typedef enum {
    COAP_M_GET    = 1,
    COAP_M_POST   = 2,
    COAP_M_PUT    = 3,
    COAP_M_DELETE = 4,
} CoapApiMethod;

typedef enum {
    COAP_FMT_NONE       = 0xFFFFu,
    COAP_FMT_TEXT_PLAIN = 0u,
    COAP_FMT_OCTET      = 42u,
    COAP_FMT_JSON       = 50u,
} CoapApiFormat;

typedef struct {
    const char*    host;
    uint16_t       port;
    int            use_dtls;
    const char*    psk_identity;   /* required if use_dtls != 0 */
    const uint8_t* psk_key;        /* required if use_dtls != 0 */
    uint32_t       psk_key_len;
    void         (*on_connected)(void* ctx);
    void         (*on_disconnected)(int reason, void* ctx);
    void*          ctx;
} CoapConnectConfig;

/**
 * @brief Called when a CoAP request completes or times out.
 * @param code     CoAP response code (e.g. 0x45 = 2.05 Content, 0x44 = 2.04 Changed),
 *                 or 0 on timeout / transport error.
 */
typedef void (*CoapResponseFn)(uint8_t code, const uint8_t* payload, uint32_t len, void* ctx);

/**
 * @brief Called on each RFC 7641 Observe notification.
 */
typedef void (*CoapObserveFn)(const char* uri_path, uint8_t code, uint32_t seq,
                              const uint8_t* payload, uint32_t len, void* ctx);

typedef struct {
    uint32_t version;   /* 1 */

    /** @brief Open UDP (+ optional DTLS 1.2 PSK) session. Non-blocking; calls on_connected(). */
    int  (*connect)(const CoapConnectConfig* cfg);

    /** @brief Close the active session and cancel all queued requests & observers. */
    void (*disconnect)(void);

    /** @brief 1 when transport + DTLS handshake are complete and ready for requests. */
    int  (*connected)(void);

    /**
     * @brief Enqueue a CoAP request (RFC 7252 NSTART=1 pipelined automatically).
     * @param confirmable     1 = CON (retransmitted on timeout), 0 = NON (fire-and-forget).
     * @param content_format  COAP_FMT_NONE to omit Content-Format option.
     * @return 1 if accepted/queued, 0 if disconnected or queue full.
     */
    int  (*request)(CoapApiMethod method, int confirmable,
                    const char* uri_path, const char* uri_query,
                    uint16_t content_format,
                    const uint8_t* payload, uint32_t len,
                    CoapResponseFn on_resp, void* ctx);

    /**
     * @brief Register an RFC 7641 Observe subscription (sends CON GET + Observe=0).
     * @return 1 if accepted, 0 if disconnected or observer table full.
     */
    int  (*observe)(const char* uri_path, const char* uri_query,
                    CoapObserveFn on_notify, void* ctx);

    /** @brief Clear all registered observers locally. */
    void (*clear_observers)(void);
} CoapApiV1;

#ifdef __cplusplus
}
#endif

#endif /* COAP_API_H */
