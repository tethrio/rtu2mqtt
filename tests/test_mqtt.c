#include <string.h>

#include "rtu2mqtt/mqtt_min.h"
#include "test_util.h"

/* Fake transport: records what is sent and replays a scripted reply. */
typedef struct {
    uint8_t sent[4096];
    size_t sent_len;
    const uint8_t *reply;
    size_t reply_len, reply_pos;
} fake_t;

static int f_send(void *ctx, const uint8_t *b, size_t n)
{
    fake_t *f = ctx;
    memcpy(f->sent + f->sent_len, b, n);
    f->sent_len += n;
    return 0;
}

static int f_recv(void *ctx, uint8_t *b, size_t n, int t)
{
    fake_t *f = ctx;
    (void)t;
    if (f->reply_pos >= f->reply_len) {
        return 0;
    }
    if (n > f->reply_len - f->reply_pos) {
        n = f->reply_len - f->reply_pos;
    }
    memcpy(b, f->reply + f->reply_pos, n);
    f->reply_pos += n;
    return (int)n;
}

int main(void)
{
    uint8_t e[4];
    CHECK(mqtt_encode_len(0, e) == 1 && e[0] == 0);
    CHECK(mqtt_encode_len(127, e) == 1 && e[0] == 0x7F);
    CHECK(mqtt_encode_len(128, e) == 2 && e[0] == 0x80 && e[1] == 0x01);
    CHECK(mqtt_encode_len(16383, e) == 2 && e[0] == 0xFF && e[1] == 0x7F);
    CHECK(mqtt_encode_len(2097152, e) == 4);
    CHECK(mqtt_encode_len(268435456u, e) == 0);

    static fake_t f;
    mqtt_io_t io = {f_send, f_recv, &f};
    mqtt_client_t c;

    const uint8_t connack_ok[] = {0x20, 0x02, 0x00, 0x00};
    memset(&f, 0, sizeof f);
    f.reply = connack_ok;
    f.reply_len = sizeof connack_ok;
    mqtt_init(&c, &io);
    CHECK(mqtt_connect(&c, "gw1", 30, 100) == MQTT_OK);
    const uint8_t want_connect[] = {0x10, 15, 0, 4, 'M', 'Q', 'T', 'T', 4, 0x02, 0, 30, 0, 3, 'g', 'w', '1'};
    CHECK(f.sent_len == sizeof want_connect && memcmp(f.sent, want_connect, sizeof want_connect) == 0);

    const uint8_t connack_refused[] = {0x20, 0x02, 0x00, 0x05};
    memset(&f, 0, sizeof f);
    f.reply = connack_refused;
    f.reply_len = sizeof connack_refused;
    CHECK(mqtt_connect(&c, "gw1", 30, 100) == MQTT_ERR_REFUSED);

    /* Publish: a PUBACK for a different packet ID is ignored; the matching one completes it. */
    mqtt_init(&c, &io);
    const uint8_t pubacks[] = {0xD0, 0x00, 0x40, 0x02, 0x00, 0x09, 0x40, 0x02, 0x00, 0x01};
    memset(&f, 0, sizeof f);
    f.reply = pubacks;
    f.reply_len = sizeof pubacks;
    CHECK(mqtt_publish_qos1(&c, "a/b", (const uint8_t *)"hi", 2, 100) == MQTT_OK);
    const uint8_t want_pub[] = {0x32, 9, 0, 3, 'a', '/', 'b', 0, 1, 'h', 'i'};
    CHECK(f.sent_len == sizeof want_pub && memcmp(f.sent, want_pub, sizeof want_pub) == 0);

    memset(&f, 0, sizeof f); /* no reply: timeout */
    CHECK(mqtt_publish_qos1(&c, "a/b", (const uint8_t *)"hi", 2, 10) == MQTT_ERR_TIMEOUT);
    TEST_DONE();
}
