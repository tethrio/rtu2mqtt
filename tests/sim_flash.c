#include "sim_flash.h"

#include <stdlib.h>
#include <string.h>

static uint32_t rnd(sim_flash_t *f)
{
    f->seed = f->seed * 1103515245u + 12345u;
    return f->seed >> 8;
}

/* Returns 0 if the operation may run fully, 1 if power is cut during it. */
static int consume(sim_flash_t *f)
{
    f->ops++;
    if (f->budget < 0) {
        return 0;
    }
    if (f->budget == 0) {
        return 1;
    }
    f->budget--;
    return f->budget == 0 ? 1 : 0;
}

static int sim_read(void *ctx, uint32_t addr, void *buf, uint32_t len)
{
    sim_flash_t *f = ctx;
    if (addr + len > f->size) {
        return -1;
    }
    memcpy(buf, f->mem + addr, len);
    return 0;
}

static int sim_prog(void *ctx, uint32_t addr, const void *buf, uint32_t len)
{
    sim_flash_t *f = ctx;
    const uint8_t *src = buf;
    if (addr + len > f->size || addr % f->prog_size || len % f->prog_size) {
        f->violations++;
        return -1;
    }
    int cut = consume(f);
    uint32_t n = cut ? rnd(f) % (len + 1u) : len;
    for (uint32_t i = 0; i < len; i++) {
        if ((uint8_t)(f->mem[addr + i] & src[i]) != src[i] && src[i] != 0xFFu) {
            f->violations++; /* NOR programming cannot set bits */
        }
    }
    for (uint32_t i = 0; i < n; i++) {
        f->mem[addr + i] &= src[i];
    }
    if (cut && n < len) {
        /* A partially programmed unit may hold any mix of old and new bits. */
        f->mem[addr + n] &= (uint8_t)(src[n] | (uint8_t)rnd(f));
    }
    return cut ? -1 : 0;
}

static int sim_erase(void *ctx, uint32_t sector)
{
    sim_flash_t *f = ctx;
    uint32_t base = sector * f->sector_size;
    if (base >= f->size) {
        return -1;
    }
    int cut = consume(f);
    uint32_t n = cut ? rnd(f) % (f->sector_size + 1u) : f->sector_size;
    memset(f->mem + base, 0xFF, n);
    return cut ? -1 : 0;
}

void sim_init(sim_flash_t *f, uint32_t sector_size, uint32_t sectors, uint32_t prog_size)
{
    memset(f, 0, sizeof *f);
    f->size = sector_size * sectors;
    f->sector_size = sector_size;
    f->prog_size = prog_size;
    f->mem = malloc(f->size);
    memset(f->mem, 0xFF, f->size);
    f->budget = -1;
    f->seed = 1u;
}

void sim_free(sim_flash_t *f)
{
    free(f->mem);
    f->mem = NULL;
}

fq_flash_t sim_iface(sim_flash_t *f)
{
    fq_flash_t i = {f->sector_size, f->size / f->sector_size, f->prog_size,
                    sim_read, sim_prog, sim_erase, f};
    return i;
}
