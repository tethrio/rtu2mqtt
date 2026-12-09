#include "rtu2mqtt/mqtt_min.h"

#include <string.h>

void mqtt_init(mqtt_client_t *c, const mqtt_io_t *io)
{
    memset(c, 0, sizeof *c);
    c->io = *io;
    c->next_packet_id = 1;
}

size_t mqtt_encode_len(uint32_t value, uint8_t out[4])
{
    size_t n = 0;
    if (value > 268435455u) {
        return 0;
    }
    do {
        uint8_t b = (uint8_t)(value % 128u);
        value /= 128u;
        if (value) {
            b |= 0x80u;
        }
        out[n++] = b;
    } while (value);
    return n;
}

static int recv_exact(mqtt_client_t *c, uint8_t *buf, size_t len, int timeout_ms)
{
    size_t got = 0;
    while (got < len) {
        int r = c->io.recv(c->io.ctx, buf + got, len - got, timeout_ms);
        if (r <= 0) {
            return r; /* 0 timeout, -1 error */
        }
        got += (size_t)r;
    }
    return 1;
}

/* Reads one packet into c->buf. Returns the packet type byte, or a negative status. */
static int read_packet(mqtt_client_t *c, uint32_t *rem_len, int timeout_ms)
{
    uint8_t h;
    int r = recv_exact(c, &h, 1, timeout_ms);
    if (r <= 0) {
        return r == 0 ? -(int)MQTT_ERR_TIMEOUT : -(int)MQTT_ERR_IO;
    }
    uint32_t len = 0, mult = 1;
    for (int i = 0; i < 4; i++) {
        uint8_t b;
        if (recv_exact(c, &b, 1, timeout_ms) <= 0) {
            return -(int)MQTT_ERR_IO;
        }
        len += (uint32_t)(b & 0x7Fu) * mult;
        mult *= 128u;
        if (!(b & 0x80u)) {
            break;
        }
        if (i == 3) {
            return -(int)MQTT_ERR_PROTOCOL;
        }
    }
    if (len > sizeof c->buf) {
        return -(int)MQTT_ERR_PROTOCOL;
    }
    if (len && recv_exact(c, c->buf, len, timeout_ms) <= 0) {
        return -(int)MQTT_ERR_IO;
    }
    *rem_len = len;
    return h;
}

static size_t put_str(uint8_t *p, const char *s, size_t n)
{
    p[0] = (uint8_t)(n >> 8);
    p[1] = (uint8_t)n;
    memcpy(p + 2, s, n);
    return n + 2u;
}

static mqtt_status_t send_packet(mqtt_client_t *c, uint8_t type, const uint8_t *body, size_t len)
{
    uint8_t hdr[5];
    size_t n = mqtt_encode_len((uint32_t)len, hdr + 1);
    hdr[0] = type;
    if (n == 0u || c->io.send(c->io.ctx, hdr, n + 1u) != 0 ||
        (len && c->io.send(c->io.ctx, body, len) != 0)) {
        return MQTT_ERR_IO;
    }
    return MQTT_OK;
}

mqtt_status_t mqtt_connect(mqtt_client_t *c, const char *client_id, uint16_t keepalive_s,
                           int timeout_ms)
{
    size_t idlen = client_id ? strlen(client_id) : 0u;
    if (idlen > 200u) {
        return MQTT_ERR_ARG;
    }
    uint8_t body[256];
    size_t n = put_str(body, "MQTT", 4);
    body[n++] = 4;    /* protocol level 3.1.1 */
    body[n++] = 0x02; /* clean session */
    body[n++] = (uint8_t)(keepalive_s >> 8);
    body[n++] = (uint8_t)keepalive_s;
    n += put_str(body + n, client_id ? client_id : "", idlen);
    mqtt_status_t st = send_packet(c, 0x10, body, n);
    if (st != MQTT_OK) {
        return st;
    }
    uint32_t len;
    int t = read_packet(c, &len, timeout_ms);
    if (t < 0) {
        return (mqtt_status_t)(-t);
    }
    if ((t & 0xF0) != 0x20 || len != 2u) {
        return MQTT_ERR_PROTOCOL;
    }
    return c->buf[1] == 0u ? MQTT_OK : MQTT_ERR_REFUSED;
}

mqtt_status_t mqtt_publish_qos1(mqtt_client_t *c, const char *topic, const uint8_t *payload,
                                size_t len, int timeout_ms)
{
    size_t tlen = topic ? strlen(topic) : 0u;
    if (tlen == 0u || tlen > 256u || len > sizeof c->buf - tlen - 4u) {
        return MQTT_ERR_ARG;
    }
    uint16_t id = c->next_packet_id++;
    if (c->next_packet_id == 0u) {
        c->next_packet_id = 1u;
    }
    size_t n = put_str(c->buf, topic, tlen);
    c->buf[n++] = (uint8_t)(id >> 8);
    c->buf[n++] = (uint8_t)id;
    if (len) {
        memcpy(c->buf + n, payload, len);
    }
    mqtt_status_t st = send_packet(c, 0x32, c->buf, n + len);
    if (st != MQTT_OK) {
        return st;
    }
    for (;;) {
        uint32_t rl;
        int t = read_packet(c, &rl, timeout_ms);
        if (t < 0) {
            return (mqtt_status_t)(-t);
        }
        if ((t & 0xF0) == 0x40 && rl == 2u && (((uint16_t)c->buf[0] << 8) | c->buf[1]) == id) {
            return MQTT_OK;
        }
        if ((t & 0xF0) == 0xD0 || (t & 0xF0) == 0x40) {
            continue; /* PINGRESP, or a PUBACK for an earlier attempt */
        }
        return MQTT_ERR_PROTOCOL;
    }
}

mqtt_status_t mqtt_ping(mqtt_client_t *c, int timeout_ms)
{
    mqtt_status_t st = send_packet(c, 0xC0, NULL, 0);
    if (st != MQTT_OK) {
        return st;
    }
    uint32_t rl;
    int t = read_packet(c, &rl, timeout_ms);
    if (t < 0) {
        return (mqtt_status_t)(-t);
    }
    return (t & 0xF0) == 0xD0 ? MQTT_OK : MQTT_ERR_PROTOCOL;
}

mqtt_status_t mqtt_disconnect(mqtt_client_t *c)
{
    return send_packet(c, 0xE0, NULL, 0);
}
