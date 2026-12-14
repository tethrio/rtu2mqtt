# Builds the NUCLEO-F429ZI gateway with arm-none-eabi-gcc.
#   make                 build build/rtu2mqtt-f429zi.elf, .bin and .hex
#   make flash           program the board through the on-board ST-LINK (needs st-flash)
# Override the Modbus settings on the command line, for example: make GW_SLAVE=3 GW_COUNT=4

ROOT := ../..
BUILD := build
TARGET := $(BUILD)/rtu2mqtt-f429zi

CC := arm-none-eabi-gcc
OBJCOPY := arm-none-eabi-objcopy
SIZE := arm-none-eabi-size

CPU := -mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard
GW_DEFS := $(foreach v,GW_SLAVE GW_START GW_COUNT GW_BAUD GW_INTERVAL_MS GW_SOURCE,$(if $($(v)),-D$(v)=$($(v))u))
CFLAGS := $(CPU) -std=c99 -O2 -g -ffunction-sections -fdata-sections \
          -Wall -Wextra -Werror -Wconversion -Wno-sign-conversion \
          -DSTM32F429xx $(GW_DEFS) \
          -I. -I$(ROOT)/include -isystem cmsis/core -isystem cmsis/device
LDFLAGS := $(CPU) -T stm32f429zi.ld --specs=nano.specs --specs=nosys.specs \
           -Wl,--gc-sections -Wl,-Map=$(TARGET).map

SRCS := startup.c syscalls.c board.c flash_f4.c main.c \
        $(ROOT)/src/modbus_rtu.c $(ROOT)/src/flash_queue.c $(ROOT)/src/mqtt_min.c
OBJS := $(addprefix $(BUILD)/,$(notdir $(SRCS:.c=.o)))
vpath %.c . $(ROOT)/src

all: $(TARGET).bin $(TARGET).hex

$(BUILD)/%.o: %.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(TARGET).elf: $(OBJS) stm32f429zi.ld
	$(CC) $(LDFLAGS) $(OBJS) -o $@
	$(SIZE) $@

$(TARGET).bin: $(TARGET).elf
	$(OBJCOPY) -O binary $< $@

$(TARGET).hex: $(TARGET).elf
	$(OBJCOPY) -O ihex $< $@

$(BUILD):
	mkdir -p $@

flash: $(TARGET).bin
	st-flash --reset write $< 0x08000000

clean:
	rm -rf $(BUILD)

.PHONY: all flash clean
