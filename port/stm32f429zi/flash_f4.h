#ifndef RTU2MQTT_FLASH_F4_H
#define RTU2MQTT_FLASH_F4_H

#include "rtu2mqtt/flash_queue.h"

/* Fills `flash` with the driver for the queue area in bank 2 (sectors 17 to 22). */
void flash_f4_get(fq_flash_t *flash);

#endif
