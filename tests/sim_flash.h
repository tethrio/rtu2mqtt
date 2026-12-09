/* Simulated NOR flash with power-cut injection, for host tests. */
#ifndef SIM_FLASH_H
#define SIM_FLASH_H

#include <stdint.h>
#include "rtu2mqtt/flash_queue.h"

typedef struct {
    uint8_t *mem;
    uint32_t size;
    uint32_t sector_size;
    uint32_t prog_size;
    long budget;       /* flash operations left before a power cut; negative means unlimited */
    uint32_t seed;     /* drives how much of an interrupted operation completes */
    unsigned long ops; /* program and erase operations performed */
    int violations;    /* programs that tried to set bits or were misaligned */
} sim_flash_t;

void sim_init(sim_flash_t *f, uint32_t sector_size, uint32_t sectors, uint32_t prog_size);
void sim_free(sim_flash_t *f);
fq_flash_t sim_iface(sim_flash_t *f);

#endif
