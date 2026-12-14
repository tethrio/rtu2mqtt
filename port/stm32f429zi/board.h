/* NUCLEO-F429ZI board support: clocks, timing, RS-485 on USART2, ST-LINK VCP on USART3. */
#ifndef RTU2MQTT_BOARD_H
#define RTU2MQTT_BOARD_H

#include <stddef.h>
#include <stdint.h>

void board_init(void);

uint32_t board_ms(void);              /* milliseconds since reset */
uint32_t board_us(void);              /* microsecond counter (DWT cycle counter), wraps */
void board_led(unsigned led, int on); /* 0 = LD1 green, 1 = LD2 blue, 2 = LD3 red */

/* RS-485 on USART2: PD5 TX, PD6 RX, PD4 driver enable (high while sending). */
void rs485_init(uint32_t baud, char parity);
void rs485_send(const uint8_t *buf, size_t len); /* returns after the last stop bit */
/* Reads one frame: waits up to `first_us` for the first byte, then ends the frame after a
 * silence of `gap_us`. Returns the number of bytes; flags overrun, framing and parity errors. */
size_t rs485_read_frame(uint8_t *buf, size_t max, uint32_t first_us, uint32_t gap_us, int *line_error);

/* ST-LINK virtual COM port on USART3 (PD8 TX, PD9 RX), interrupt-driven receive. */
void vcp_init(uint32_t baud);
int vcp_send(const uint8_t *buf, size_t len);
int vcp_recv(uint8_t *buf, size_t len, int timeout_ms);
void vcp_flush_rx(void);

#endif
