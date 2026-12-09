/* Minimal MQTT 3.1.1 client: CONNECT, PUBLISH at QoS 1 with PUBACK, PINGREQ.
 * Transport-agnostic: the caller supplies send and receive functions. Persistence and
 * retransmission across reconnects are handled by the caller's queue, so the client uses
 * a clean session. */
#ifndef RTU2MQTT_MQTT_MIN_H
#define RTU2MQTT_MQTT_MIN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* Sends all `len` bytes. Returns 0 on success, -1 on error. */
    int (*send)(void *ctx, const uint8_t *buf, size_t len);
    /* Receives up to `len` bytes, waiting at most `timeout_ms`.
     * Returns the number of bytes read, 0 on timeout, -1 on error or closed connection. */
    int (*recv)(void *ctx, uint8_t *buf, size_t len, int timeout_ms);
    void *ctx;
} mqtt_io_t;

typedef enum {
    MQTT_OK = 0,
    MQTT_ERR_ARG,
    MQTT_ERR_IO,
    MQTT_ERR_TIMEOUT,
    MQTT_ERR_PROTOCOL,
    MQTT_ERR_REFUSED
} mqtt_status_t;

typedef struct {
    mqtt_io_t io;
    uint16_t next_packet_id;
    uint8_t buf[2048];
} mqtt_client_t;

void mqtt_init(mqtt_client_t *c, const mqtt_io_t *io);

mqtt_status_t mqtt_connect(mqtt_client_t *c, const char *client_id, uint16_t keepalive_s,
                           int timeout_ms);

/* Publishes at QoS 1 and waits for the matching PUBACK. A successful return means the
 * broker accepted the message; it does not confirm delivery to any subscriber. */
mqtt_status_t mqtt_publish_qos1(mqtt_client_t *c, const char *topic, const uint8_t *payload,
                                size_t len, int timeout_ms);

mqtt_status_t mqtt_ping(mqtt_client_t *c, int timeout_ms);

mqtt_status_t mqtt_disconnect(mqtt_client_t *c);

/* Encodes an MQTT remaining-length field. Returns the number of bytes (1 to 4), or 0. */
size_t mqtt_encode_len(uint32_t value, uint8_t out[4]);

#ifdef __cplusplus
}
#endif
#endif
