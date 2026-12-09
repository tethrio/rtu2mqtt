#include <string.h>

#include "rtu2mqtt/modbus_rtu.h"
#include "test_util.h"

static void append_crc(uint8_t *f, size_t n)
{
    uint16_t c = mb_crc16(f, n);
    f[n] = (uint8_t)c;
    f[n + 1] = (uint8_t)(c >> 8);
}

int main(void)
{
    /* Reference request: read 10 registers from address 0 of slave 1. */
    const uint8_t ref[8] = {0x01, 0x03, 0x00, 0x00, 0x00, 0x0A, 0xC5, 0xCD};
    uint8_t req[8];
    CHECK(mb_build_read_holding(1, 0, 10, req) == 8);
    CHECK(memcmp(req, ref, 8) == 0);
    CHECK(mb_build_read_holding(0, 0, 1, req) == 0);   /* broadcast not valid for reads */
    CHECK(mb_build_read_holding(1, 0, 126, req) == 0); /* above the 125-register limit */

    uint8_t resp[16] = {0x01, 0x03, 0x04, 0x00, 0x0A, 0x01, 0x02};
    append_crc(resp, 7);
    uint16_t regs[2] = {0};
    uint8_t exc = 0;
    CHECK(mb_parse_read_holding(resp, 9, 1, 2, regs, &exc) == MB_OK);
    CHECK(regs[0] == 0x000A && regs[1] == 0x0102);

    uint8_t bad[16];
    memcpy(bad, resp, 9);
    bad[4] ^= 0x01;
    CHECK(mb_parse_read_holding(bad, 9, 1, 2, regs, &exc) == MB_ERR_CRC);
    CHECK(mb_parse_read_holding(resp, 9, 2, 2, regs, &exc) == MB_ERR_ADDR);
    CHECK(mb_parse_read_holding(resp, 9, 1, 3, regs, &exc) == MB_ERR_LEN);
    CHECK(mb_parse_read_holding(resp, 4, 1, 2, regs, &exc) == MB_ERR_SHORT);

    uint8_t ex[5] = {0x01, 0x83, 0x02};
    append_crc(ex, 3);
    CHECK(mb_parse_read_holding(ex, 5, 1, 2, regs, &exc) == MB_ERR_EXCEPTION);
    CHECK(exc == 0x02);

    uint8_t other[8] = {0x01, 0x04, 0x02, 0x00, 0x01};
    append_crc(other, 5);
    CHECK(mb_parse_read_holding(other, 7, 1, 1, regs, &exc) == MB_ERR_FUNC);

    uint32_t t15, t35;
    CHECK(mb_timing_us(9600, 11, &t15, &t35) == MB_OK);
    CHECK(t15 == 1719 && t35 == 4011);
    CHECK(mb_timing_us(19200, 11, &t15, &t35) == MB_OK);
    CHECK(t15 == 860 && t35 == 2006);
    CHECK(mb_timing_us(38400, 11, &t15, &t35) == MB_OK);
    CHECK(t15 == 750 && t35 == 1750);
    CHECK(mb_timing_us(9600, 9, &t15, &t35) == MB_ERR_ARG);
    TEST_DONE();
}
