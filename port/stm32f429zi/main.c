/* rtu2mqtt gateway on the NUCLEO-F429ZI.
 *
 * Polls a Modbus RTU slave over RS-485 (USART2), stores each reading in the power-cut-safe queue
 * in internal flash, and publishes queued readings as JSON over MQTT. MQTT runs over the ST-LINK
 * virtual COM port (USART3); tools/serial_tcp_bridge.py on the PC forwards those bytes to the
 * broker. Same record format, topics and health message as port/linux/gateway.c.
 *
 * LEDs: LD1 green = MQTT session up, LD2 blue = last poll answered, LD3 red = queue error. */
#include <stdio.h>
#include <string.h>

#include "board.h"
#include "flash_f4.h"
#include "rtu2mqtt/flash_queue.h"
#include "rtu2mqtt/modbus_rtu.h"
#include "rtu2mqtt/mqtt_min.h"

#ifndef GW_SLAVE
#define GW_SLAVE 1u
#endif
#ifndef GW_START
#define GW_START 0u
#endif
#ifndef GW_COUNT
#define GW_COUNT 2u
#endif
#ifndef GW_BAUD
#define GW_BAUD 9600u
#endif
#ifndef GW_PARITY
#define GW_PARITY 'E'
#endif
#ifndef GW_INTERVAL_MS
#define GW_INTERVAL_MS 1000u
#endif
#ifndef GW_SOURCE
#define GW_SOURCE 7u
#endif
#ifndef GW_TOPIC
#define GW_TOPIC "rtu2mqtt/stm32"
#endif
#define VCP_BAUD 115200u

_Static_assert(GW_COUNT >= 1u && GW_COUNT <= 32u, "GW_COUNT must be 1 to 32");

static int io_send(void *ctx, const uint8_t *buf, size_t len)
{
    (void)ctx;
    return vcp_send(buf, len);
}

static int io_recv(void *ctx, uint8_t *buf, size_t len, int timeout_ms)
{
    (void)ctx;
    return vcp_recv(buf, len, timeout_ms);
}

/* Record payload: time (ms), time quality, register count, registers (big-endian).
 * The board has no synchronised clock, so the time is milliseconds since reset and the time
 * quality is 0; the epoch and sequence number identify each reading across resets. */
static uint32_t encode_reading(uint8_t *out, uint64_t t, uint8_t tq, const uint16_t *regs, uint16_t count)
{
    for (unsigned i = 0; i < 8u; i++) {
        out[i] = (uint8_t)(t >> (8u * i));
    }
    out[8] = tq;
    out[9] = (uint8_t)count;
    for (uint16_t i = 0; i < count; i++) {
        out[10 + 2 * i] = (uint8_t)(regs[i] >> 8);
        out[11 + 2 * i] = (uint8_t)regs[i];
    }
    return 10u + 2u * count;
}

static int format_json(char *out, size_t max, const fq_id_t *id, const uint8_t *p, uint32_t n)
{
    if (n < 10u) {
        return -1;
    }
    uint64_t t = 0;
    for (unsigned i = 0; i < 8u; i++) {
        t |= (uint64_t)p[i] << (8u * i);
    }
    int len = snprintf(out, max, "{\"src\":%u,\"epoch\":%lu,\"seq\":%lu,\"t\":%llu,\"tq\":%u,\"regs\":[",
                       (unsigned)id->source, (unsigned long)id->epoch, (unsigned long)id->seq,
                       (unsigned long long)t, (unsigned)p[8]);
    for (unsigned i = 0; i < p[9] && 10u + 2u * i + 1u < n && len > 0 && len < (int)max; i++) {
        len += snprintf(out + len, max - (size_t)len, "%s%u", i ? "," : "",
                        (unsigned)((p[10 + 2 * i] << 8) | p[11 + 2 * i]));
    }
    if (len > 0 && len < (int)max) {
        len += snprintf(out + len, max - (size_t)len, "]}");
    }
    return len > 0 && len < (int)max ? len : -1;
}

static fq_t q;
static mqtt_client_t mc;

int main(void)
{
    board_init();
    vcp_init(VCP_BAUD);
    rs485_init(GW_BAUD, GW_PARITY);

    fq_flash_t flash;
    flash_f4_get(&flash);
    if (fq_open(&q, &flash, (uint16_t)GW_SOURCE, FQ_DISCARD_OLDEST) != FQ_OK &&
        fq_format(&q, &flash, (uint16_t)GW_SOURCE, FQ_DISCARD_OLDEST) != FQ_OK) {
        board_led(2, 1);
        for (;;) {
        }
    }

    uint32_t t15, t35;
    mb_timing_us(GW_BAUD, 11, &t15, &t35);
    (void)t15;

    unsigned long timeouts = 0, crc_errors = 0, exceptions = 0, line_errors = 0, reconnects = 0;
    int connected = 0;
    mqtt_io_t mio = {io_send, io_recv, NULL};
    uint32_t next_poll = board_ms(), next_connect = 0, last_tx = 0, next_health = 0;
    uint32_t backoff = 500;
    static char json[512];
    const char *data_topic = GW_TOPIC "/data";
    const char *health_topic = GW_TOPIC "/health";

    for (;;) {
        uint32_t now = board_ms();
        if ((int32_t)(now - next_poll) >= 0) {
            uint8_t req[8], resp[MB_MAX_ADU];
            uint16_t regs[32];
            uint8_t exc = 0;
            int line_error;
            mb_build_read_holding((uint8_t)GW_SLAVE, (uint16_t)GW_START, (uint16_t)GW_COUNT, req);
            rs485_send(req, sizeof req);
            size_t n = rs485_read_frame(resp, sizeof resp, 500000u, t35, &line_error);
            mb_status_t s = n ? mb_parse_read_holding(resp, n, (uint8_t)GW_SLAVE, (uint16_t)GW_COUNT, regs, &exc)
                              : MB_ERR_SHORT;
            board_led(1, s == MB_OK);
            if (line_error) {
                line_errors++;
            }
            if (s == MB_OK) {
                uint8_t rec[80];
                uint32_t len = encode_reading(rec, board_ms(), 0, regs, (uint16_t)GW_COUNT);
                board_led(2, fq_append(&q, rec, len, NULL) != FQ_OK);
            } else if (n == 0) {
                timeouts++;
            } else if (s == MB_ERR_CRC) {
                crc_errors++;
            } else if (s == MB_ERR_EXCEPTION) {
                exceptions++;
            }
            next_poll += GW_INTERVAL_MS;
            if ((int32_t)(board_ms() - next_poll) > 0) {
                next_poll = board_ms() + GW_INTERVAL_MS;
            }
        }
        if (!connected && (int32_t)(now - next_connect) >= 0) {
            vcp_flush_rx();
            mqtt_init(&mc, &mio);
            char cid[24];
            snprintf(cid, sizeof cid, "rtu2mqtt-%u", (unsigned)GW_SOURCE);
            if (mqtt_connect(&mc, cid, 30, 3000) == MQTT_OK) {
                connected = 1;
                backoff = 500;
                reconnects++;
                last_tx = board_ms();
            } else {
                next_connect = board_ms() + backoff;
                backoff = backoff < 8000u ? backoff * 2u : 8000u;
            }
            board_led(0, connected);
        }
        if (connected) {
            int ok = 1;
            /* Drain a bounded batch per cycle so polling keeps its schedule. */
            for (int i = 0; i < 20 && ok && (int32_t)(board_ms() - next_poll) < 0; i++) {
                fq_id_t id;
                static uint8_t p[FQ_MAX_PAYLOAD];
                uint32_t n;
                if (fq_peek(&q, &id, p, sizeof p, &n) != FQ_OK) {
                    break;
                }
                int jl = format_json(json, sizeof json, &id, p, n);
                if (jl < 0) {
                    fq_ack(&q, id.seq); /* malformed record: skip it */
                    continue;
                }
                if (mqtt_publish_qos1(&mc, data_topic, (const uint8_t *)json, (size_t)jl, 5000) == MQTT_OK) {
                    fq_ack(&q, id.seq);
                    last_tx = board_ms();
                } else {
                    ok = 0;
                }
            }
            if (ok && (int32_t)(board_ms() - next_health) >= 0) {
                int jl = snprintf(json, sizeof json,
                                  "{\"pending\":%lu,\"lost\":%lu,\"timeouts\":%lu,\"crc_errors\":%lu,"
                                  "\"exceptions\":%lu,\"line_errors\":%lu,\"reconnects\":%lu}",
                                  (unsigned long)fq_pending(&q), (unsigned long)q.lost_total, timeouts,
                                  crc_errors, exceptions, line_errors, reconnects);
                ok = jl > 0 && mqtt_publish_qos1(&mc, health_topic, (const uint8_t *)json, (size_t)jl, 5000) == MQTT_OK;
                next_health = board_ms() + 5000u;
                last_tx = board_ms();
            }
            if (ok && board_ms() - last_tx > 15000u) {
                ok = mqtt_ping(&mc, 5000) == MQTT_OK;
                last_tx = board_ms();
            }
            if (!ok) {
                connected = 0;
                board_led(0, 0);
                next_connect = board_ms() + backoff;
            }
        }
    }
}
