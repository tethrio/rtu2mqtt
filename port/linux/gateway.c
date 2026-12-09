/* Linux demo gateway: polls a Modbus RTU slave, stores readings in the flash queue
 * (backed by a file that behaves like NOR flash), and publishes them over MQTT at QoS 1.
 *
 * Usage:
 *   rtu2mqtt-gw --tty /dev/ttyUSB0 [--baud 9600] [--parity E|N|O] [--slave 1]
 *               [--start 0] [--count 2] [--interval-ms 1000] [--host 127.0.0.1]
 *               [--port 1883] [--topic tethrio/gw] [--flash gw.flash] [--source 1]
 *               [--policy reject|discard]
 */
#define _DEFAULT_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "rtu2mqtt/flash_queue.h"
#include "rtu2mqtt/modbus_rtu.h"
#include "rtu2mqtt/mqtt_min.h"

#define SECTOR_SIZE 4096u
#define SECTORS     16u
#define PROG_SIZE   4u

static volatile sig_atomic_t g_stop;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static uint64_t wall_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* ---- file-backed NOR flash ---- */

static int ff_read(void *ctx, uint32_t addr, void *buf, uint32_t len)
{
    int fd = *(int *)ctx;
    return pread(fd, buf, len, addr) == (ssize_t)len ? 0 : -1;
}

static int ff_prog(void *ctx, uint32_t addr, const void *buf, uint32_t len)
{
    int fd = *(int *)ctx;
    uint8_t cur[1100];
    const uint8_t *src = buf;
    if (len > sizeof cur || pread(fd, cur, len, addr) != (ssize_t)len) {
        return -1;
    }
    for (uint32_t i = 0; i < len; i++) {
        cur[i] &= src[i];
    }
    return (pwrite(fd, cur, len, addr) == (ssize_t)len && fdatasync(fd) == 0) ? 0 : -1;
}

static int ff_erase(void *ctx, uint32_t sector)
{
    int fd = *(int *)ctx;
    uint8_t ff[SECTOR_SIZE];
    memset(ff, 0xFF, sizeof ff);
    return (pwrite(fd, ff, sizeof ff, (off_t)sector * SECTOR_SIZE) == (ssize_t)sizeof ff &&
            fdatasync(fd) == 0) ? 0 : -1;
}

/* ---- serial ---- */

static int serial_open(const char *path, unsigned baud, char parity)
{
    int fd = open(path, O_RDWR | O_NOCTTY);
    if (fd < 0) {
        return -1;
    }
    struct termios t;
    if (tcgetattr(fd, &t) != 0) {
        close(fd);
        return -1;
    }
    cfmakeraw(&t);
    speed_t sp = baud == 19200 ? B19200 : baud == 38400 ? B38400 : baud == 115200 ? B115200 : B9600;
    cfsetispeed(&t, sp);
    cfsetospeed(&t, sp);
    t.c_cflag |= CLOCAL | CREAD;
    t.c_cflag &= ~(tcflag_t)(PARENB | PARODD | CSTOPB);
    if (parity == 'E' || parity == 'O') {
        t.c_cflag |= PARENB;
        if (parity == 'O') {
            t.c_cflag |= PARODD;
        }
    } else {
        t.c_cflag |= CSTOPB; /* no parity: two stop bits, as the Modbus serial guide recommends */
    }
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    if (tcsetattr(fd, TCSANOW, &t) != 0) {
        /* Pseudo-terminals (used by the simulator) may refuse parity changes; real UARTs
         * should not. Fall back to raw mode with the existing line settings. */
        struct termios r;
        if (tcgetattr(fd, &r) != 0) {
            close(fd);
            return -1;
        }
        cfmakeraw(&r);
        r.c_cc[VMIN] = 0;
        r.c_cc[VTIME] = 0;
        if (tcsetattr(fd, TCSANOW, &r) != 0) {
            close(fd);
            return -1;
        }
        fprintf(stderr, "serial: line settings refused, using raw mode only\n");
    }
    /* For RS-485 adapters, enable kernel direction control with TIOCSRS485 where supported. */
    return fd;
}

/* Reads one response. Waits up to `first_ms` for the first byte, then uses the expected
 * length and an inter-byte gap timeout to find the end of the frame. */
static size_t serial_read_frame(int fd, uint8_t *buf, size_t max, int first_ms, int gap_ms)
{
    size_t n = 0, want = 5;
    int timeout = first_ms;
    while (n < want && n < max) {
        struct pollfd p = {fd, POLLIN, 0};
        if (poll(&p, 1, timeout) <= 0) {
            break;
        }
        ssize_t r = read(fd, buf + n, max - n);
        if (r <= 0) {
            break;
        }
        n += (size_t)r;
        if (n >= 3 && !(buf[1] & 0x80u)) {
            want = 3u + buf[2] + 2u;
        }
        timeout = gap_ms;
    }
    return n;
}

/* ---- TCP ---- */

static int tcp_send(void *ctx, const uint8_t *buf, size_t len)
{
    int fd = *(int *)ctx;
    while (len) {
        ssize_t w = send(fd, buf, len, MSG_NOSIGNAL);
        if (w <= 0) {
            return -1;
        }
        buf += w;
        len -= (size_t)w;
    }
    return 0;
}

static int tcp_recv(void *ctx, uint8_t *buf, size_t len, int timeout_ms)
{
    int fd = *(int *)ctx;
    struct pollfd p = {fd, POLLIN, 0};
    int r = poll(&p, 1, timeout_ms);
    if (r == 0) {
        return 0;
    }
    if (r < 0) {
        return -1;
    }
    ssize_t n = recv(fd, buf, len, 0);
    return n > 0 ? (int)n : -1;
}

static int tcp_connect(const char *host, const char *port)
{
    struct addrinfo hints = {0}, *res, *ai;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &res) != 0) {
        return -1;
    }
    int fd = -1;
    for (ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd >= 0 && connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) {
            break;
        }
        if (fd >= 0) {
            close(fd);
        }
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

/* ---- record payload: wall time (ms), time quality, register count, registers ---- */

static uint32_t encode_reading(uint8_t *out, uint64_t t, uint8_t tq, const uint16_t *regs,
                               uint16_t count)
{
    for (int i = 0; i < 8; i++) {
        out[i] = (uint8_t)(t >> (8 * i));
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
    if (n < 10) {
        return -1;
    }
    uint64_t t = 0;
    for (int i = 0; i < 8; i++) {
        t |= (uint64_t)p[i] << (8 * i);
    }
    int len = snprintf(out, max, "{\"src\":%u,\"epoch\":%u,\"seq\":%u,\"t\":%llu,\"tq\":%u,\"regs\":[",
                       id->source, id->epoch, id->seq, (unsigned long long)t, p[8]);
    for (unsigned i = 0; i < p[9] && 10u + 2u * i + 1u < n && len < (int)max; i++) {
        len += snprintf(out + len, max - (size_t)len, "%s%u", i ? "," : "",
                        (unsigned)((p[10 + 2 * i] << 8) | p[11 + 2 * i]));
    }
    if (len < (int)max) {
        len += snprintf(out + len, max - (size_t)len, "]}");
    }
    return len < (int)max ? len : -1;
}

int main(int argc, char **argv)
{
    const char *tty = NULL, *host = "127.0.0.1", *port = "1883", *topic = "tethrio/gw";
    const char *flash_path = "gw.flash";
    unsigned baud = 9600, slave = 1, start = 0, count = 2, interval = 1000, source = 1;
    char parity = 'E';
    fq_policy_t policy = FQ_DISCARD_OLDEST;
    for (int i = 1; i + 1 < argc; i += 2) {
        const char *k = argv[i], *v = argv[i + 1];
        if (!strcmp(k, "--tty")) tty = v;
        else if (!strcmp(k, "--baud")) baud = (unsigned)atoi(v);
        else if (!strcmp(k, "--parity")) parity = v[0];
        else if (!strcmp(k, "--slave")) slave = (unsigned)atoi(v);
        else if (!strcmp(k, "--start")) start = (unsigned)atoi(v);
        else if (!strcmp(k, "--count")) count = (unsigned)atoi(v);
        else if (!strcmp(k, "--interval-ms")) interval = (unsigned)atoi(v);
        else if (!strcmp(k, "--host")) host = v;
        else if (!strcmp(k, "--port")) port = v;
        else if (!strcmp(k, "--topic")) topic = v;
        else if (!strcmp(k, "--flash")) flash_path = v;
        else if (!strcmp(k, "--source")) source = (unsigned)atoi(v);
        else if (!strcmp(k, "--policy")) policy = !strcmp(v, "reject") ? FQ_REJECT_NEW : FQ_DISCARD_OLDEST;
    }
    if (!tty || count == 0 || count > 32) {
        fprintf(stderr, "usage: %s --tty <device> [options]; see the source header\n", argv[0]);
        return 2;
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    int ffd = open(flash_path, O_RDWR | O_CREAT, 0644);
    struct stat st;
    if (ffd < 0 || fstat(ffd, &st) != 0) {
        perror("flash");
        return 1;
    }
    if ((uint64_t)st.st_size < (uint64_t)SECTOR_SIZE * SECTORS) {
        for (uint32_t s = 0; s < SECTORS; s++) {
            ff_erase(&ffd, s);
        }
    }
    fq_flash_t io = {SECTOR_SIZE, SECTORS, PROG_SIZE, ff_read, ff_prog, ff_erase, &ffd};
    fq_t q;
    if (fq_open(&q, &io, (uint16_t)source, policy) != FQ_OK) {
        fprintf(stderr, "flash queue open failed\n");
        return 1;
    }
    int sfd = serial_open(tty, baud, parity);
    if (sfd < 0) {
        perror("serial");
        return 1;
    }
    uint32_t t15, t35;
    mb_timing_us(baud, 11, &t15, &t35);
    int gap_ms = (int)(t35 / 1000u) + 5; /* user space cannot time microseconds reliably */
    fprintf(stderr, "gateway: epoch %u, next seq %u, pending %u, lost %u\n", q.epoch,
            q.next_seq, fq_pending(&q), q.lost_total);

    unsigned long timeouts = 0, crc_errors = 0, exceptions = 0, reconnects = 0;
    int sock = -1;
    mqtt_client_t mc;
    mqtt_io_t mio = {tcp_send, tcp_recv, &sock};
    uint64_t next_poll = now_ms(), next_connect = 0, last_tx = 0, next_health = 0;
    unsigned backoff = 500;
    char data_topic[200], health_topic[200], json[512];
    snprintf(data_topic, sizeof data_topic, "%s/data", topic);
    snprintf(health_topic, sizeof health_topic, "%s/health", topic);

    while (!g_stop) {
        uint64_t now = now_ms();
        if (now >= next_poll) {
            uint8_t req[8], resp[MB_MAX_ADU];
            uint16_t regs[32];
            uint8_t exc = 0;
            mb_build_read_holding((uint8_t)slave, (uint16_t)start, (uint16_t)count, req);
            tcflush(sfd, TCIOFLUSH);
            if (write(sfd, req, 8) == 8 && tcdrain(sfd) == 0) {
                size_t n = serial_read_frame(sfd, resp, sizeof resp, 500, gap_ms);
                mb_status_t s = n ? mb_parse_read_holding(resp, n, (uint8_t)slave, (uint16_t)count, regs, &exc)
                                  : MB_ERR_SHORT;
                if (s == MB_OK) {
                    uint8_t rec[80];
                    uint32_t len = encode_reading(rec, wall_ms(), 1, regs, (uint16_t)count);
                    fq_status_t a = fq_append(&q, rec, len, NULL);
                    if (a != FQ_OK) {
                        fprintf(stderr, "append failed: %d\n", (int)a);
                    }
                } else if (n == 0) {
                    timeouts++;
                } else if (s == MB_ERR_CRC) {
                    crc_errors++;
                } else if (s == MB_ERR_EXCEPTION) {
                    exceptions++;
                }
            }
            next_poll += interval;
            if (next_poll < now) {
                next_poll = now + interval;
            }
        }
        if (sock < 0 && now >= next_connect) {
            sock = tcp_connect(host, port);
            if (sock >= 0) {
                mqtt_init(&mc, &mio);
                char cid[40];
                snprintf(cid, sizeof cid, "rtu2mqtt-%u", source);
                if (mqtt_connect(&mc, cid, 30, 3000) == MQTT_OK) {
                    fprintf(stderr, "mqtt connected\n");
                    backoff = 500;
                    reconnects++;
                    last_tx = now;
                } else {
                    close(sock);
                    sock = -1;
                }
            }
            if (sock < 0) {
                next_connect = now + backoff;
                backoff = backoff < 8000 ? backoff * 2 : 8000;
            }
        }
        if (sock >= 0) {
            int ok = 1;
            /* Drain a bounded batch per cycle so polling keeps its schedule. */
            for (int i = 0; i < 20 && ok && now_ms() < next_poll; i++) {
                fq_id_t id;
                uint8_t p[FQ_MAX_PAYLOAD];
                uint32_t n;
                if (fq_peek(&q, &id, p, sizeof p, &n) != FQ_OK) {
                    break;
                }
                int jl = format_json(json, sizeof json, &id, p, n);
                if (jl < 0) {
                    fq_ack(&q, id.seq); /* malformed record: skip it */
                    continue;
                }
                if (mqtt_publish_qos1(&mc, data_topic, (uint8_t *)json, (size_t)jl, 5000) == MQTT_OK) {
                    fq_ack(&q, id.seq);
                    last_tx = now_ms();
                } else {
                    ok = 0;
                }
            }
            if (ok && now_ms() >= next_health) {
                int jl = snprintf(json, sizeof json,
                                  "{\"pending\":%u,\"lost\":%u,\"timeouts\":%lu,\"crc_errors\":%lu,"
                                  "\"exceptions\":%lu,\"reconnects\":%lu}",
                                  fq_pending(&q), q.lost_total, timeouts, crc_errors, exceptions, reconnects);
                ok = mqtt_publish_qos1(&mc, health_topic, (uint8_t *)json, (size_t)jl, 5000) == MQTT_OK;
                next_health = now_ms() + 5000;
                last_tx = now_ms();
            }
            if (ok && now_ms() - last_tx > 15000) {
                ok = mqtt_ping(&mc, 5000) == MQTT_OK;
                last_tx = now_ms();
            }
            if (!ok) {
                fprintf(stderr, "mqtt link lost\n");
                close(sock);
                sock = -1;
                next_connect = now_ms() + backoff;
            }
        }
        uint64_t t = now_ms();
        if (next_poll > t) {
            uint64_t wait = next_poll - t;
            usleep((useconds_t)((wait > 50 ? 50 : wait) * 1000u));
        }
    }
    if (sock >= 0) {
        mqtt_disconnect(&mc);
        close(sock);
    }
    fprintf(stderr, "gateway: stopped, pending %u, lost %u\n", fq_pending(&q), q.lost_total);
    close(sfd);
    close(ffd);
    return 0;
}
