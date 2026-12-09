#include "rtu2mqtt/modbus_rtu.h"

uint16_t mb_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 1u) ? (uint16_t)((crc >> 1) ^ 0xA001u) : (uint16_t)(crc >> 1);
        }
    }
    return crc;
}

size_t mb_build_read_holding(uint8_t slave, uint16_t start, uint16_t count, uint8_t out[8])
{
    if (out == NULL || slave == 0u || slave > 247u || count == 0u || count > MB_MAX_READ_REGS) {
        return 0;
    }
    out[0] = slave;
    out[1] = MB_FC_READ_HOLDING;
    out[2] = (uint8_t)(start >> 8);
    out[3] = (uint8_t)start;
    out[4] = (uint8_t)(count >> 8);
    out[5] = (uint8_t)count;
    uint16_t crc = mb_crc16(out, 6);
    out[6] = (uint8_t)crc;
    out[7] = (uint8_t)(crc >> 8);
    return 8;
}

mb_status_t mb_parse_read_holding(const uint8_t *frame, size_t len, uint8_t slave,
                                  uint16_t count, uint16_t *regs, uint8_t *exception)
{
    if (frame == NULL || regs == NULL || count == 0u || count > MB_MAX_READ_REGS) {
        return MB_ERR_ARG;
    }
    if (len < 5u) {
        return MB_ERR_SHORT;
    }
    uint16_t crc = mb_crc16(frame, len - 2u);
    if (frame[len - 2u] != (uint8_t)crc || frame[len - 1u] != (uint8_t)(crc >> 8)) {
        return MB_ERR_CRC;
    }
    if (frame[0] != slave) {
        return MB_ERR_ADDR;
    }
    if (frame[1] == (MB_FC_READ_HOLDING | 0x80u)) {
        if (len != 5u) {
            return MB_ERR_LEN;
        }
        if (exception != NULL) {
            *exception = frame[2];
        }
        return MB_ERR_EXCEPTION;
    }
    if (frame[1] != MB_FC_READ_HOLDING) {
        return MB_ERR_FUNC;
    }
    size_t bytes = (size_t)count * 2u;
    if (frame[2] != bytes || len != 3u + bytes + 2u) {
        return MB_ERR_LEN;
    }
    for (uint16_t i = 0; i < count; i++) {
        regs[i] = (uint16_t)(((uint16_t)frame[3u + 2u * i] << 8) | frame[4u + 2u * i]);
    }
    return MB_OK;
}

mb_status_t mb_timing_us(uint32_t baud, unsigned bits_per_char, uint32_t *t15_us, uint32_t *t35_us)
{
    if (baud == 0u || bits_per_char < 10u || bits_per_char > 12u || t15_us == NULL || t35_us == NULL) {
        return MB_ERR_ARG;
    }
    if (baud > 19200u) {
        *t15_us = 750u;
        *t35_us = 1750u;
        return MB_OK;
    }
    /* Character time in microseconds is bits * 1e6 / baud; round the results up. */
    uint64_t num15 = (uint64_t)bits_per_char * 1000000u * 3u;
    uint64_t num35 = (uint64_t)bits_per_char * 1000000u * 7u;
    uint64_t den = (uint64_t)baud * 2u;
    *t15_us = (uint32_t)((num15 + den - 1u) / den);
    *t35_us = (uint32_t)((num35 + den - 1u) / den);
    return MB_OK;
}
