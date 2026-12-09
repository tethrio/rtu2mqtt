/* Modbus RTU master framing: CRC, request building, response validation, timing. */
#ifndef RTU2MQTT_MODBUS_RTU_H
#define RTU2MQTT_MODBUS_RTU_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MB_FC_READ_HOLDING 0x03u
#define MB_MAX_READ_REGS   125u
#define MB_MAX_ADU         256u

typedef enum {
    MB_OK = 0,
    MB_ERR_ARG,       /* invalid argument */
    MB_ERR_SHORT,     /* frame shorter than the minimum for its type */
    MB_ERR_CRC,       /* CRC mismatch */
    MB_ERR_ADDR,      /* response from an unexpected slave address */
    MB_ERR_FUNC,      /* unexpected function code */
    MB_ERR_LEN,       /* byte count does not match the request */
    MB_ERR_EXCEPTION  /* slave returned an exception response */
} mb_status_t;

/* CRC-16/MODBUS. The CRC is sent low byte first. */
uint16_t mb_crc16(const uint8_t *data, size_t len);

/* Builds a Read Holding Registers request (8 bytes). Returns the length, or 0 on bad arguments. */
size_t mb_build_read_holding(uint8_t slave, uint16_t start, uint16_t count, uint8_t out[8]);

/* Validates a Read Holding Registers response against the request parameters.
 * On MB_OK, writes `count` registers to `regs`. On MB_ERR_EXCEPTION, writes the
 * exception code to `*exception` when it is not NULL. */
mb_status_t mb_parse_read_holding(const uint8_t *frame, size_t len, uint8_t slave,
                                  uint16_t count, uint16_t *regs, uint8_t *exception);

/* Inter-frame (t3.5) and inter-character (t1.5) times in microseconds.
 * `bits_per_char` is start + data + parity + stop bits (11 for 8E1, 8N2 or 8O1; 10 for 8N1).
 * Above 19200 baud the fixed values recommended by the Modbus serial line guide are used:
 * 1750 us and 750 us. */
mb_status_t mb_timing_us(uint32_t baud, unsigned bits_per_char, uint32_t *t15_us, uint32_t *t35_us);

#ifdef __cplusplus
}
#endif
#endif
