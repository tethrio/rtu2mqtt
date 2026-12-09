/* Power-cut-safe store-and-forward queue on NOR-style flash.
 *
 * Layout: sectors 0 and 1 hold an append-only checkpoint log (acknowledged progress and
 * declared losses). Sectors 2..N-1 form a ring of record sectors.
 *
 * Record: header (magic, length, sequence, source, epoch, CRC-32 over header and payload),
 * payload, then a commit word programmed only after the record is fully written. On open,
 * only records with a valid header, CRC and commit word are recovered; an incomplete tail
 * is ignored and its sector is closed to further appends.
 *
 * Flash model: erased bytes read 0xFF, programming only clears bits, programs are done in
 * multiples of `prog_size`, and erase works on whole sectors. */
#ifndef RTU2MQTT_FLASH_QUEUE_H
#define RTU2MQTT_FLASH_QUEUE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FQ_MAX_SECTORS 64u
#define FQ_MAX_PAYLOAD 1024u

typedef struct {
    uint32_t sector_size;  /* bytes per erase sector */
    uint32_t sector_count; /* total sectors, including the two checkpoint sectors (>= 4) */
    uint32_t prog_size;    /* program granularity in bytes: 1, 2, 4, 8, 16 or 32 */
    int (*read)(void *ctx, uint32_t addr, void *buf, uint32_t len);
    int (*prog)(void *ctx, uint32_t addr, const void *buf, uint32_t len);
    int (*erase)(void *ctx, uint32_t sector);
    void *ctx;
} fq_flash_t;

typedef enum {
    FQ_OK = 0,
    FQ_ERR_ARG,
    FQ_ERR_IO,      /* flash driver reported an error (for example, a power cut) */
    FQ_ERR_FULL,    /* queue full and the policy is FQ_REJECT_NEW */
    FQ_ERR_EMPTY,   /* no unacknowledged record */
    FQ_ERR_ORDER,   /* acknowledgement does not match the next record */
    FQ_ERR_SMALL    /* caller's buffer is too small */
} fq_status_t;

typedef enum {
    FQ_REJECT_NEW = 0,  /* a full queue rejects new records */
    FQ_DISCARD_OLDEST   /* a full queue discards the oldest sector, recording the loss first */
} fq_policy_t;

typedef struct {
    uint16_t source;
    uint32_t epoch;
    uint32_t seq;
} fq_id_t;

typedef struct {
    bool valid;
    bool closed;        /* incomplete tail found; no further appends in this sector */
    uint32_t sector_seq;
    uint32_t write_pos;
    uint32_t first_seq;
    uint32_t last_seq;
    uint32_t records;
} fq_sector_info_t;

typedef struct {
    fq_flash_t flash;
    fq_policy_t policy;
    uint16_t source;
    uint32_t epoch;
    uint32_t next_seq;
    uint32_t through_seq;   /* all records <= through_seq are acknowledged or discarded */
    uint32_t lost_total;    /* records discarded by the overflow policy, durable */
    uint32_t cp_sector;     /* active checkpoint sector (0 or 1) */
    uint32_t cp_gen;
    uint32_t cp_pos;
    uint32_t active;        /* active data sector, or UINT32_MAX for none */
    uint32_t next_sector_seq;
    fq_sector_info_t sec[FQ_MAX_SECTORS];
} fq_t;

/* Erases everything and starts a new epoch (previous epoch + 1 if one is found). */
fq_status_t fq_format(fq_t *q, const fq_flash_t *flash, uint16_t source, fq_policy_t policy);

/* Recovers state from flash. Formats the flash if no valid checkpoint exists. */
fq_status_t fq_open(fq_t *q, const fq_flash_t *flash, uint16_t source, fq_policy_t policy);

/* Appends a record. On FQ_OK the record is committed and `*id` (if not NULL) holds its ID. */
fq_status_t fq_append(fq_t *q, const void *payload, uint32_t len, fq_id_t *id);

/* Reads the oldest unacknowledged record without removing it. */
fq_status_t fq_peek(fq_t *q, fq_id_t *id, void *buf, uint32_t buf_size, uint32_t *len);

/* Acknowledges the oldest unacknowledged record. `seq` must equal that record's sequence. */
fq_status_t fq_ack(fq_t *q, uint32_t seq);

/* Number of committed records not yet acknowledged or discarded. */
uint32_t fq_pending(const fq_t *q);

#ifdef __cplusplus
}
#endif
#endif
