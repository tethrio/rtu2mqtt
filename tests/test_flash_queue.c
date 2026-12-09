#include <string.h>

#include "rtu2mqtt/flash_queue.h"
#include "sim_flash.h"
#include "test_util.h"

static uint32_t make_payload(uint32_t seq, uint8_t *buf)
{
    uint32_t n = (seq * 7u) % 61u;
    for (uint32_t i = 0; i < n; i++) {
        buf[i] = (uint8_t)(seq * 31u + i);
    }
    return n;
}

static int payload_ok(uint32_t seq, const uint8_t *buf, uint32_t n)
{
    uint8_t exp[64];
    return make_payload(seq, exp) == n && memcmp(exp, buf, n) == 0;
}

static void test_basic(void)
{
    sim_flash_t f;
    sim_init(&f, 1024, 6, 4);
    fq_flash_t io = sim_iface(&f);
    fq_t q;
    uint8_t buf[64];
    uint32_t n;
    fq_id_t id;
    REQUIRE(fq_format(&q, &io, 7, FQ_REJECT_NEW) == FQ_OK);
    CHECK(fq_peek(&q, &id, buf, sizeof buf, &n) == FQ_ERR_EMPTY);
    for (uint32_t i = 1; i <= 3; i++) {
        uint32_t len = make_payload(i, buf);
        CHECK(fq_append(&q, buf, len, &id) == FQ_OK);
        CHECK(id.seq == i && id.source == 7 && id.epoch == 1);
    }
    CHECK(fq_peek(&q, &id, buf, sizeof buf, &n) == FQ_OK && id.seq == 1 && payload_ok(1, buf, n));
    CHECK(fq_ack(&q, 2) == FQ_ERR_ORDER);
    CHECK(fq_ack(&q, 1) == FQ_OK);
    CHECK(fq_pending(&q) == 2);

    REQUIRE(fq_open(&q, &io, 7, FQ_REJECT_NEW) == FQ_OK);
    CHECK(fq_pending(&q) == 2);
    CHECK(fq_peek(&q, &id, buf, sizeof buf, &n) == FQ_OK && id.seq == 2 && payload_ok(2, buf, n));
    CHECK(fq_append(&q, buf, 0, &id) == FQ_OK && id.seq == 4);

    REQUIRE(fq_format(&q, &io, 7, FQ_REJECT_NEW) == FQ_OK);
    CHECK(q.epoch == 2 && fq_pending(&q) == 0);
    CHECK(fq_append(&q, NULL, 0, &id) == FQ_OK && id.seq == 1 && id.epoch == 2);
    CHECK(f.violations == 0);
    sim_free(&f);
}

static void test_wrap(void)
{
    sim_flash_t f;
    sim_init(&f, 512, 6, 8);
    fq_flash_t io = sim_iface(&f);
    fq_t q;
    uint8_t buf[64];
    uint32_t n;
    fq_id_t id;
    REQUIRE(fq_format(&q, &io, 1, FQ_REJECT_NEW) == FQ_OK);
    for (uint32_t i = 1; i <= 2000; i++) {
        uint32_t len = make_payload(i, buf);
        REQUIRE(fq_append(&q, buf, len, &id) == FQ_OK);
        CHECK(id.seq == i);
        REQUIRE(fq_peek(&q, &id, buf, sizeof buf, &n) == FQ_OK);
        CHECK(id.seq == i && payload_ok(i, buf, n));
        REQUIRE(fq_ack(&q, id.seq) == FQ_OK);
        if (i % 250 == 0) {
            REQUIRE(fq_open(&q, &io, 1, FQ_REJECT_NEW) == FQ_OK);
        }
    }
    CHECK(fq_pending(&q) == 0);
    CHECK(f.violations == 0);
    sim_free(&f);
}

static void test_overflow(fq_policy_t policy)
{
    sim_flash_t f;
    sim_init(&f, 512, 5, 4);
    fq_flash_t io = sim_iface(&f);
    fq_t q;
    uint8_t buf[64];
    uint32_t n, ok = 0, rejected = 0, acked = 0;
    fq_id_t id;
    REQUIRE(fq_format(&q, &io, 1, policy) == FQ_OK);
    for (uint32_t i = 1; i <= 200; i++) {
        uint32_t len = make_payload(q.next_seq, buf);
        fq_status_t st = fq_append(&q, buf, len, &id);
        if (st == FQ_OK) {
            ok++;
        } else {
            CHECK(st == FQ_ERR_FULL);
            rejected++;
        }
        if (i == 5) {
            REQUIRE(fq_peek(&q, &id, buf, sizeof buf, &n) == FQ_OK);
            REQUIRE(fq_ack(&q, id.seq) == FQ_OK);
            acked++;
        }
    }
    REQUIRE(fq_open(&q, &io, 1, policy) == FQ_OK);
    uint32_t pending = fq_pending(&q), last = 0, drained = 0;
    while (fq_peek(&q, &id, buf, sizeof buf, &n) == FQ_OK) {
        CHECK(id.seq > last && payload_ok(id.seq, buf, n));
        last = id.seq;
        REQUIRE(fq_ack(&q, id.seq) == FQ_OK);
        drained++;
    }
    CHECK(drained == pending);
    if (policy == FQ_REJECT_NEW) {
        CHECK(rejected > 0 && q.lost_total == 0);
        CHECK(acked + drained == ok);
    } else {
        CHECK(rejected == 0 && q.lost_total > 0);
        CHECK(acked + drained + q.lost_total == ok);
        CHECK(last == ok); /* the newest records survive */
    }
    CHECK(f.violations == 0);
    sim_free(&f);
}

/* Runs a workload with power cut after `budget` flash operations, then reopens and checks
 * that every committed, unacknowledged record is recovered intact and in order. */
static unsigned long power_cut_run(uint32_t prog, long budget, uint32_t seed)
{
    enum { N = 120, MAXSEQ = 512 };
    static uint8_t state[MAXSEQ]; /* 0 unknown, 1 appended OK, 2 in flight when power was cut */
    sim_flash_t f;
    sim_init(&f, 512, 6, prog);
    f.seed = seed;
    fq_flash_t io = sim_iface(&f);
    fq_t q;
    uint8_t buf[64];
    uint32_t n, last_ack_ok = 0, ack_in_flight = 0;
    fq_id_t id;
    memset(state, 0, sizeof state);
    REQUIRE(fq_format(&q, &io, 3, FQ_REJECT_NEW) == FQ_OK);
    unsigned long base_ops = f.ops;
    f.budget = budget;
    for (uint32_t i = 0; i < N; i++) {
        uint32_t seq = q.next_seq;
        uint32_t len = make_payload(seq, buf);
        fq_status_t st = fq_append(&q, buf, len, &id);
        if (st != FQ_OK) {
            REQUIRE(st == FQ_ERR_IO);
            state[seq] = 2;
            break;
        }
        state[seq] = 1;
        if (fq_pending(&q) > 5) {
            REQUIRE(fq_peek(&q, &id, buf, sizeof buf, &n) == FQ_OK);
            if (fq_ack(&q, id.seq) != FQ_OK) {
                ack_in_flight = id.seq; /* the checkpoint may or may not have been written */
                break;
            }
            last_ack_ok = id.seq;
        }
    }
    unsigned long used = f.ops - base_ops;
    f.budget = -1;
    REQUIRE(fq_open(&q, &io, 3, FQ_REJECT_NEW) == FQ_OK);
    uint32_t prev = 0, max_seen = 0;
    while (fq_peek(&q, &id, buf, sizeof buf, &n) == FQ_OK) {
        CHECK(id.seq > prev && id.seq > last_ack_ok && id.seq < MAXSEQ);
        CHECK(state[id.seq] == 1 || state[id.seq] == 2);
        CHECK(payload_ok(id.seq, buf, n));
        state[id.seq] = 3; /* recovered */
        prev = max_seen = id.seq;
        REQUIRE(fq_ack(&q, id.seq) == FQ_OK);
    }
    for (uint32_t s = last_ack_ok + 1; s < MAXSEQ; s++) {
        /* Every record appended OK and not acknowledged was recovered. */
        CHECK(state[s] != 1 || s == ack_in_flight);
    }
    CHECK(fq_append(&q, buf, 3, &id) == FQ_OK && id.seq > max_seen);
    CHECK(f.violations == 0);
    sim_free(&f);
    return used;
}

static void test_power_cuts(void)
{
    const uint32_t progs[] = {1, 4, 16};
    unsigned long runs = 0;
    for (unsigned p = 0; p < 3; p++) {
        unsigned long full = power_cut_run(progs[p], -1, 1);
        for (uint32_t seed = 1; seed <= 3; seed++) {
            for (long b = 1; b <= (long)full + 1; b++) {
                power_cut_run(progs[p], b, seed * 7919u + (uint32_t)b);
                runs++;
            }
        }
    }
    printf("power-cut runs: %lu\n", runs);
}

int main(void)
{
    test_basic();
    test_wrap();
    test_overflow(FQ_REJECT_NEW);
    test_overflow(FQ_DISCARD_OLDEST);
    test_power_cuts();
    TEST_DONE();
}
