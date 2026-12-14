/* fq_flash_t on the STM32F429 internal flash: sectors 17 to 22 of bank 2, 128 KB each.
 *
 * The queue never reprograms a word that is already programmed, so the internal flash can stand
 * in for NOR: erased bytes read 0xFF, word programs clear bits, erase works per sector.
 * The flash caches stay disabled (their reset state), so reads after a program or erase see
 * the new contents without a cache flush. */
#include "flash_f4.h"

#include <string.h>

#include "stm32f4xx.h"

#define QUEUE_BASE 0x08120000u
#define QUEUE_FIRST_SECTOR 17u
#define QUEUE_SECTOR_SIZE (128u * 1024u)
#define QUEUE_SECTORS 6u

#define FLASH_ERRORS (FLASH_SR_PGSERR | FLASH_SR_PGPERR | FLASH_SR_PGAERR | FLASH_SR_WRPERR | FLASH_SR_OPERR)

static void flash_unlock(void)
{
    if (FLASH->CR & FLASH_CR_LOCK) {
        FLASH->KEYR = 0x45670123u;
        FLASH->KEYR = 0xCDEF89ABu;
    }
}

static int flash_wait(void)
{
    while (FLASH->SR & FLASH_SR_BSY) {
    }
    uint32_t err = FLASH->SR & FLASH_ERRORS;
    FLASH->SR = err; /* write 1 to clear */
    return err ? -1 : 0;
}

static int f4_read(void *ctx, uint32_t addr, void *buf, uint32_t len)
{
    (void)ctx;
    if (addr + len > QUEUE_SECTOR_SIZE * QUEUE_SECTORS || addr + len < addr) {
        return -1;
    }
    memcpy(buf, (const void *)(QUEUE_BASE + addr), len);
    return 0;
}

static int f4_prog(void *ctx, uint32_t addr, const void *buf, uint32_t len)
{
    (void)ctx;
    if ((addr | len) & 3u || addr + len > QUEUE_SECTOR_SIZE * QUEUE_SECTORS || addr + len < addr) {
        return -1;
    }
    const uint8_t *src = buf;
    int rc = 0;
    flash_unlock();
    FLASH->SR = FLASH_ERRORS;
    FLASH->CR = (FLASH->CR & ~FLASH_CR_PSIZE) | FLASH_CR_PSIZE_1; /* 32-bit parallelism */
    FLASH->CR |= FLASH_CR_PG;
    for (uint32_t i = 0; i < len && rc == 0; i += 4) {
        uint32_t word;
        memcpy(&word, src + i, 4);
        *(volatile uint32_t *)(QUEUE_BASE + addr + i) = word;
        __DSB();
        rc = flash_wait();
        if (rc == 0 && *(volatile uint32_t *)(QUEUE_BASE + addr + i) != word) {
            rc = -1;
        }
    }
    FLASH->CR &= ~FLASH_CR_PG;
    FLASH->CR |= FLASH_CR_LOCK;
    return rc;
}

static int f4_erase(void *ctx, uint32_t sector)
{
    (void)ctx;
    if (sector >= QUEUE_SECTORS) {
        return -1;
    }
    uint32_t n = QUEUE_FIRST_SECTOR + sector;
    uint32_t snb = n < 12u ? n : (0x10u | (n - 12u)); /* bank 2 sectors are coded 0x10 + (n - 12) */
    flash_unlock();
    FLASH->SR = FLASH_ERRORS;
    FLASH->CR = (FLASH->CR & ~(FLASH_CR_PSIZE | FLASH_CR_SNB)) | FLASH_CR_PSIZE_1 | FLASH_CR_SER |
                (snb << FLASH_CR_SNB_Pos);
    FLASH->CR |= FLASH_CR_STRT;
    int rc = flash_wait();
    FLASH->CR &= ~(FLASH_CR_SER | FLASH_CR_SNB);
    FLASH->CR |= FLASH_CR_LOCK;
    return rc;
}

void flash_f4_get(fq_flash_t *flash)
{
    flash->sector_size = QUEUE_SECTOR_SIZE;
    flash->sector_count = QUEUE_SECTORS;
    flash->prog_size = 4;
    flash->read = f4_read;
    flash->prog = f4_prog;
    flash->erase = f4_erase;
    flash->ctx = NULL;
}
