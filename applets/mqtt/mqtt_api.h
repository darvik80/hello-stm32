#ifndef MQTT_API_H
#define MQTT_API_H

/**
 * @file mqtt_api.h
 * @brief Extended C API ("mqtt.v1") exported by the `mqtt` applet.
 *
 * Pure event-driven MQTT 5.0 client over KernelNetApi (TCP), optional
 * KernelCryptoApi (TLS 1.2 PSK), and KernelLoopApi (keep-alive timers).
 * Zero IoT or application-specific logic lives here.
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MQTT_API_V1_NAME "mqtt.v1"

typedef struct {
    const char*    host;
    uint16_t       port;
    const char*    client_id;
    const char*    username;       /* optional (NULL to omit) */
    const char*    password;       /* optional (NULL to omit) */
    uint16_t       keep_alive_s;   /* 0 = 60s default */
    int            use_tls;
    const char*    psk_identity;   /* optional if use_tls != 0 */
    const uint8_t* psk_key;
    uint32_t       psk_key_len;

    void (*on_connected)(void* ctx);
    void (*on_disconnected)(int reason, void* ctx);
    void (*on_message)(const char* topic, const uint8_t* payload, uint32_t len, void* ctx);
    void* ctx;
} MqttConnectConfig;

typedef struct {
    uint32_t version;   /* 1 */

    /** @brief Open TCP (+ optional TLS) and send MQTT 5.0 CONNECT. Calls on_connected() on CONNACK. */
    int  (*connect)(const MqttConnectConfig* cfg);

    /** @brief Send DISCONNECT and close the socket cleanly. */
    void (*disconnect)(void);

    /** @brief 1 after CONNACK Success until disconnect. */
    int  (*connected)(void);

    /**
     * @brief Publish a message (QoS 0 or QoS 1).
     * @return 1 if written to transport, 0 on error / disconnected.
     */
    int  (*publish)(const char* topic, const uint8_t* payload, uint32_t len,
                    uint8_t qos, int retain);

    /**
     * @brief Subscribe to a topic filter (QoS 0 or QoS 1).
     * @return 1 if SUBSCRIBE was sent, 0 on error / disconnected.
     */
    int  (*subscribe)(const char* topic_filter, uint8_t qos);
} MqttApiV1;

#ifdef __cplusplus
}
#endif

#endif /* MQTT_API_H */
