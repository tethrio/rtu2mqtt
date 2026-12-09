#include "rtu2mqtt/flash_queue.h"

#include <string.h>

#define MAGIC_DATA   0x51534452u /* data sector header */
#define MAGIC_CPHDR  0x44485043u /* checkpoint sector header */
#define MAGIC_CPENT  0x544E4543u /* checkpoint entry */
#define MAGIC_REC    0x43455252u /* record header */
#define MAGIC_COMMIT 0x54494D43u /* commit word */

#define DATA_HDR_LEN 16u
#define CP_HDR_LEN   12u
#define CP_ENT_LEN   20u
#define REC_HDR_LEN  24u
#define NONE         UINT32_MAX

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, uint32_t n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (int b = 0; b < 8; b++) {
            crc = (crc & 1u) ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
        }
    }
    return ~crc;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t align_up(const fq_t *q, uint32_t n)
{
    uint32_t a = q->flash.prog_size;
    return (n + a - 1u) / a * a;
}

static uint32_t addr_of(const fq_t *q, uint32_t sector, uint32_t off)
{
    return sector * q->flash.sector_size + off;
}

static bool erased(const uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        if (p[i] != 0xFFu) {
            return false;
        }
    }
    return true;
}

static int rd(const fq_t *q, uint32_t sector, uint32_t off, void *buf, uint32_t len)
{
    return q->flash.read(q->flash.ctx, addr_of(q, sector, off), buf, len);
}

static int pg(const fq_t *q, uint32_t sector, uint32_t off, const void *buf, uint32_t len)
{
    return q->flash.prog(q->flash.ctx, addr_of(q, sector, off), buf, len);
}

static uint32_t rec_footprint(const fq_t *q, uint32_t len)
{
    return align_up(q, REC_HDR_LEN + len) + align_up(q, 4u);
}

static bool geometry_ok(const fq_flash_t *f)
{
    uint32_t p = f->prog_size;
    bool pow2 = p != 0u && (p & (p - 1u)) == 0u && p <= 32u;
    return f->read && f->prog && f->erase && pow2 && f->sector_count >= 4u &&
           f->sector_count <= FQ_MAX_SECTORS && f->sector_size >= 256u &&
           f->sector_size % p == 0u;
}

/* ---- checkpoint log (sectors 0 and 1) ---- */

static bool cp_read_entry(const fq_t *q, uint32_t s, uint32_t pos, uint32_t *through,
                          uint32_t *lost, uint32_t *epoch, bool *is_erased)
{
    uint8_t b[32];
    uint32_t slot = align_up(q, CP_ENT_LEN);
    *is_erased = false;
    if (rd(q, s, pos, b, slot) != 0) {
        return false;
    }
    if (erased(b, slot)) {
        *is_erased = true;
        return false;
    }
    if (get32(b) != MAGIC_CPENT || get32(b + 16) != crc32_update(0, b, 16)) {
        return false;
    }
    *through = get32(b + 4);
    *lost = get32(b + 8);
    *epoch = get32(b + 12);
    return true;
}

static bool cp_recover(fq_t *q)
{
    uint32_t hdr = align_up(q, CP_HDR_LEN);
    uint32_t slot = align_up(q, CP_ENT_LEN);
    bool found = false;
    for (uint32_t s = 0; s < 2u; s++) {
        uint8_t h[32];
        if (rd(q, s, 0, h, hdr) != 0 || get32(h) != MAGIC_CPHDR ||
            get32(h + 8) != crc32_update(0, h, 8)) {
            continue;
        }
        uint32_t gen = get32(h + 4);
        uint32_t pos = hdr, wpos = q->flash.sector_size;
        uint32_t t = 0, l = 0, e = 0;
        bool have = false;
        for (; pos + slot <= q->flash.sector_size; pos += slot) {
            uint32_t tt, ll, ee;
            bool er;
            if (cp_read_entry(q, s, pos, &tt, &ll, &ee, &er)) {
                t = tt;
                l = ll;
                e = ee;
                have = true;
            } else if (er) {
                wpos = pos;
                break;
            }
        }
        if (have && (!found || gen > q->cp_gen)) {
            found = true;
            q->cp_sector = s;
            q->cp_gen = gen;
            q->cp_pos = wpos;
            q->through_seq = t;
            q->lost_total = l;
            q->epoch = e;
        }
    }
    return found;
}

static fq_status_t cp_write(fq_t *q, uint32_t through, uint32_t lost)
{
    uint32_t hdr = align_up(q, CP_HDR_LEN);
    uint32_t slot = align_up(q, CP_ENT_LEN);
    uint8_t b[32];
    if (q->cp_pos + slot > q->flash.sector_size) {
        uint32_t other = q->cp_sector ^ 1u;
        if (q->flash.erase(q->flash.ctx, other) != 0) {
            return FQ_ERR_IO;
        }
        memset(b, 0xFF, sizeof b);
        put32(b, MAGIC_CPHDR);
        put32(b + 4, q->cp_gen + 1u);
        put32(b + 8, crc32_update(0, b, 8));
        if (pg(q, other, 0, b, hdr) != 0) {
            return FQ_ERR_IO;
        }
        q->cp_sector = other;
        q->cp_gen++;
        q->cp_pos = hdr;
    }
    memset(b, 0xFF, sizeof b);
    put32(b, MAGIC_CPENT);
    put32(b + 4, through);
    put32(b + 8, lost);
    put32(b + 12, q->epoch);
    put32(b + 16, crc32_update(0, b, 16));
    uint32_t pos = q->cp_pos;
    q->cp_pos += slot; /* the slot is used even if programming fails */
    if (pg(q, q->cp_sector, pos, b, slot) != 0) {
        return FQ_ERR_IO;
    }
    q->through_seq = through;
    q->lost_total = lost;
    return FQ_OK;
}

/* ---- records ---- */

typedef enum { REC_VALID, REC_END, REC_BAD } rec_scan_t;

/* Reads and validates the record at `pos`. On REC_VALID, fills id/len and the payload. */
static rec_scan_t rec_read(const fq_t *q, uint32_t s, uint32_t pos, fq_id_t *id,
                           uint8_t *payload, uint32_t *len)
{
    uint8_t h[REC_HDR_LEN];
    if (pos + REC_HDR_LEN > q->flash.sector_size) {
        return REC_END;
    }
    if (rd(q, s, pos, h, REC_HDR_LEN) != 0) {
        return REC_BAD;
    }
    if (erased(h, REC_HDR_LEN)) {
        return REC_END;
    }
    uint32_t n = get32(h + 4);
    if (get32(h) != MAGIC_REC || n > FQ_MAX_PAYLOAD ||
        pos + rec_footprint(q, n) > q->flash.sector_size) {
        return REC_BAD;
    }
    if (rd(q, s, pos + REC_HDR_LEN, payload, n) != 0) {
        return REC_BAD;
    }
    uint32_t crc = crc32_update(crc32_update(0, h, 20), payload, n);
    uint8_t c[4];
    if (crc != get32(h + 20) || rd(q, s, pos + align_up(q, REC_HDR_LEN + n), c, 4) != 0 ||
        get32(c) != MAGIC_COMMIT) {
        return REC_BAD;
    }
    id->seq = get32(h + 8);
    id->source = (uint16_t)get32(h + 12);
    id->epoch = get32(h + 16);
    *len = n;
    return REC_VALID;
}

static bool tail_erased(const fq_t *q, uint32_t s, uint32_t pos)
{
    uint8_t b[64];
    while (pos < q->flash.sector_size) {
        uint32_t n = q->flash.sector_size - pos;
        if (n > sizeof b) {
            n = sizeof b;
        }
        if (rd(q, s, pos, b, n) != 0 || !erased(b, n)) {
            return false;
        }
        pos += n;
    }
    return true;
}

static void sector_recover(fq_t *q, uint32_t s)
{
    fq_sector_info_t *si = &q->sec[s];
    uint8_t h[32];
    uint32_t hdr = align_up(q, DATA_HDR_LEN);
    memset(si, 0, sizeof *si);
    if (rd(q, s, 0, h, hdr) != 0 || get32(h) != MAGIC_DATA ||
        get32(h + 12) != crc32_update(0, h, 12) || get32(h + 8) != q->epoch) {
        return; /* free, or from an older epoch: treated as free */
    }
    si->valid = true;
    si->sector_seq = get32(h + 4);
    uint32_t pos = hdr;
    static uint8_t payload[FQ_MAX_PAYLOAD];
    for (;;) {
        fq_id_t id;
        uint32_t n;
        rec_scan_t r = rec_read(q, s, pos, &id, payload, &n);
        if (r == REC_END) {
            if (!tail_erased(q, s, pos)) {
                si->closed = true;
            }
            break;
        }
        if (r == REC_BAD) {
            si->closed = true;
            break;
        }
        if (si->records == 0u) {
            si->first_seq = id.seq;
        }
        si->last_seq = id.seq;
        si->records++;
        pos += rec_footprint(q, n);
    }
    si->write_pos = pos;
}

/* Sector indices of valid data sectors in ascending sector_seq order. */
static uint32_t sorted_sectors(const fq_t *q, uint32_t out[FQ_MAX_SECTORS])
{
    uint32_t n = 0;
    for (uint32_t s = 2; s < q->flash.sector_count; s++) {
        if (q->sec[s].valid) {
            uint32_t i = n++;
            while (i > 0u && q->sec[out[i - 1u]].sector_seq > q->sec[s].sector_seq) {
                out[i] = out[i - 1u];
                i--;
            }
            out[i] = s;
        }
    }
    return n;
}

fq_status_t fq_format(fq_t *q, const fq_flash_t *flash, uint16_t source, fq_policy_t policy)
{
    if (q == NULL || flash == NULL || !geometry_ok(flash)) {
        return FQ_ERR_ARG;
    }
    memset(q, 0, sizeof *q);
    q->flash = *flash;
    q->policy = policy;
    q->source = source;
    uint32_t old_epoch = cp_recover(q) ? q->epoch : 0u;
    for (uint32_t s = 0; s < flash->sector_count; s++) {
        if (flash->erase(flash->ctx, s) != 0) {
            return FQ_ERR_IO;
        }
    }
    memset(q->sec, 0, sizeof q->sec);
    q->epoch = old_epoch + 1u;
    q->cp_sector = 1u; /* cp_write switches to sector 0 with generation 1 */
    q->cp_gen = 0u;
    q->cp_pos = flash->sector_size;
    q->active = NONE;
    q->next_seq = 1u;
    q->next_sector_seq = 1u;
    return cp_write(q, 0u, 0u);
}

fq_status_t fq_open(fq_t *q, const fq_flash_t *flash, uint16_t source, fq_policy_t policy)
{
    if (q == NULL || flash == NULL || !geometry_ok(flash)) {
        return FQ_ERR_ARG;
    }
    memset(q, 0, sizeof *q);
    q->flash = *flash;
    q->policy = policy;
    q->source = source;
    if (!cp_recover(q)) {
        return fq_format(q, flash, source, policy);
    }
    uint32_t max_seq = q->through_seq, max_sseq = 0;
    q->active = NONE;
    for (uint32_t s = 2; s < flash->sector_count; s++) {
        sector_recover(q, s);
        if (q->sec[s].valid) {
            if (q->sec[s].records && q->sec[s].last_seq > max_seq) {
                max_seq = q->sec[s].last_seq;
            }
            if (q->sec[s].sector_seq >= max_sseq) {
                max_sseq = q->sec[s].sector_seq;
                q->active = s;
            }
        }
    }
    if (q->active != NONE && q->sec[q->active].closed) {
        q->active = NONE;
    }
    q->next_seq = max_seq + 1u;
    q->next_sector_seq = max_sseq + 1u;
    return FQ_OK;
}

/* Number of committed records in sector `s` with seq > `through`. */
static uint32_t count_after(const fq_t *q, uint32_t s, uint32_t through)
{
    static uint8_t payload[FQ_MAX_PAYLOAD];
    uint32_t count = 0, pos = align_up(q, DATA_HDR_LEN);
    while (pos < q->sec[s].write_pos) {
        fq_id_t id;
        uint32_t len;
        if (rec_read(q, s, pos, &id, payload, &len) != REC_VALID) {
            break;
        }
        if (id.seq > through) {
            count++;
        }
        pos += rec_footprint(q, len);
    }
    return count;
}

static fq_status_t new_sector(fq_t *q)
{
    uint32_t target = NONE;
    for (uint32_t s = 2; s < q->flash.sector_count; s++) {
        if (!q->sec[s].valid) {
            target = s;
            break;
        }
    }
    if (target == NONE) {
        uint32_t order[FQ_MAX_SECTORS];
        uint32_t n = sorted_sectors(q, order);
        if (n == 0u || order[0] == q->active) {
            return FQ_ERR_FULL;
        }
        uint32_t oldest = order[0];
        fq_sector_info_t *o = &q->sec[oldest];
        if (o->records != 0u && o->last_seq > q->through_seq) {
            if (q->policy == FQ_REJECT_NEW) {
                return FQ_ERR_FULL;
            }
            /* Discard: record the loss durably before erasing the only copy. */
            uint32_t lost = q->lost_total + count_after(q, oldest, q->through_seq);
            fq_status_t st = cp_write(q, o->last_seq, lost);
            if (st != FQ_OK) {
                return st;
            }
        }
        target = oldest;
    }
    q->sec[target].valid = false;
    if (q->active == target) {
        q->active = NONE;
    }
    if (q->flash.erase(q->flash.ctx, target) != 0) {
        return FQ_ERR_IO;
    }
    uint8_t h[32];
    uint32_t hdr = align_up(q, DATA_HDR_LEN);
    memset(h, 0xFF, sizeof h);
    put32(h, MAGIC_DATA);
    put32(h + 4, q->next_sector_seq);
    put32(h + 8, q->epoch);
    put32(h + 12, crc32_update(0, h, 12));
    if (pg(q, target, 0, h, hdr) != 0) {
        return FQ_ERR_IO;
    }
    fq_sector_info_t *si = &q->sec[target];
    memset(si, 0, sizeof *si);
    si->valid = true;
    si->sector_seq = q->next_sector_seq++;
    si->write_pos = hdr;
    q->active = target;
    return FQ_OK;
}

fq_status_t fq_append(fq_t *q, const void *payload, uint32_t len, fq_id_t *id)
{
    if (q == NULL || (payload == NULL && len != 0u) || len > FQ_MAX_PAYLOAD) {
        return FQ_ERR_ARG;
    }
    uint32_t fp = rec_footprint(q, len);
    if (fp > q->flash.sector_size - align_up(q, DATA_HDR_LEN)) {
        return FQ_ERR_ARG;
    }
    if (q->active == NONE || q->sec[q->active].closed ||
        q->sec[q->active].write_pos + fp > q->flash.sector_size) {
        fq_status_t st = new_sector(q);
        if (st != FQ_OK) {
            return st;
        }
    }
    uint32_t s = q->active;
    fq_sector_info_t *si = &q->sec[s];
    /* Consume the sequence number first, so a record that may be on flash is never reused. */
    uint32_t seq = q->next_seq++;
    static uint8_t buf[REC_HDR_LEN + FQ_MAX_PAYLOAD + 32u];
    uint32_t body = align_up(q, REC_HDR_LEN + len);
    memset(buf, 0xFF, body);
    put32(buf, MAGIC_REC);
    put32(buf + 4, len);
    put32(buf + 8, seq);
    put32(buf + 12, q->source);
    put32(buf + 16, q->epoch);
    if (len) {
        memcpy(buf + REC_HDR_LEN, payload, len);
    }
    put32(buf + 20, crc32_update(crc32_update(0, buf, 20), buf + REC_HDR_LEN, len));
    uint32_t pos = si->write_pos;
    if (pg(q, s, pos, buf, body) != 0) {
        si->closed = true;
        q->active = NONE;
        return FQ_ERR_IO;
    }
    uint8_t c[32];
    memset(c, 0xFF, sizeof c);
    put32(c, MAGIC_COMMIT);
    if (pg(q, s, pos + body, c, align_up(q, 4u)) != 0) {
        si->closed = true;
        q->active = NONE;
        return FQ_ERR_IO;
    }
    si->write_pos = pos + fp;
    if (si->records == 0u) {
        si->first_seq = seq;
    }
    si->last_seq = seq;
    si->records++;
    if (id) {
        id->source = q->source;
        id->epoch = q->epoch;
        id->seq = seq;
    }
    return FQ_OK;
}

/* Finds the oldest committed record with seq > through_seq. */
static fq_status_t find_next(const fq_t *q, fq_id_t *id, uint8_t *payload, uint32_t *len)
{
    uint32_t order[FQ_MAX_SECTORS];
    uint32_t n = sorted_sectors(q, order);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t s = order[i];
        const fq_sector_info_t *si = &q->sec[s];
        if (si->records == 0u || si->last_seq <= q->through_seq) {
            continue;
        }
        uint32_t pos = align_up(q, DATA_HDR_LEN);
        while (pos < si->write_pos) {
            if (rec_read(q, s, pos, id, payload, len) != REC_VALID) {
                break;
            }
            if (id->seq > q->through_seq) {
                return FQ_OK;
            }
            pos += rec_footprint(q, *len);
        }
    }
    return FQ_ERR_EMPTY;
}

fq_status_t fq_peek(fq_t *q, fq_id_t *id, void *buf, uint32_t buf_size, uint32_t *len)
{
    static uint8_t payload[FQ_MAX_PAYLOAD];
    fq_id_t rid;
    uint32_t n;
    if (q == NULL || len == NULL) {
        return FQ_ERR_ARG;
    }
    fq_status_t st = find_next(q, &rid, payload, &n);
    if (st != FQ_OK) {
        return st;
    }
    *len = n;
    if (id) {
        *id = rid;
    }
    if (n > buf_size || (buf == NULL && n != 0u)) {
        return FQ_ERR_SMALL;
    }
    if (n) {
        memcpy(buf, payload, n);
    }
    return FQ_OK;
}

fq_status_t fq_ack(fq_t *q, uint32_t seq)
{
    static uint8_t payload[FQ_MAX_PAYLOAD];
    fq_id_t id;
    uint32_t n;
    if (q == NULL) {
        return FQ_ERR_ARG;
    }
    fq_status_t st = find_next(q, &id, payload, &n);
    if (st != FQ_OK) {
        return st;
    }
    if (id.seq != seq) {
        return FQ_ERR_ORDER;
    }
    return cp_write(q, seq, q->lost_total);
}

uint32_t fq_pending(const fq_t *q)
{
    uint32_t order[FQ_MAX_SECTORS];
    uint32_t count = 0;
    if (q == NULL) {
        return 0;
    }
    uint32_t n = sorted_sectors(q, order);
    for (uint32_t i = 0; i < n; i++) {
        count += count_after(q, order[i], q->through_seq);
    }
    return count;
}
