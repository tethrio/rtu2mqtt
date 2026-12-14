#include "board.h"

#include "stm32f4xx.h"

/* The core runs from the 16 MHz HSI with no PLL, so APB1 (USART2 and USART3) is also 16 MHz. */
#define PCLK1_HZ 16000000u
#define CYCLES_PER_US (PCLK1_HZ / 1000000u)

static volatile uint32_t g_ms;

void SysTick_Handler(void)
{
    g_ms++;
}

uint32_t board_ms(void)
{
    return g_ms;
}

uint32_t board_us(void)
{
    return DWT->CYCCNT / CYCLES_PER_US;
}

static void gpio_mode(GPIO_TypeDef *port, unsigned pin, uint32_t mode, uint32_t af)
{
    port->MODER = (port->MODER & ~(3uL << (2 * pin))) | (mode << (2 * pin));
    port->OSPEEDR |= 2uL << (2 * pin);
    if (mode == 2u) {
        volatile uint32_t *afr = &port->AFR[pin / 8];
        *afr = (*afr & ~(0xFuL << (4 * (pin % 8)))) | (af << (4 * (pin % 8)));
    }
}

void board_init(void)
{
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOBEN | RCC_AHB1ENR_GPIODEN;
    RCC->APB1ENR |= RCC_APB1ENR_USART2EN | RCC_APB1ENR_USART3EN;
    __DSB();

    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

    SysTick_Config(SystemCoreClock / 1000u);

    gpio_mode(GPIOB, 0, 1, 0);  /* LD1 */
    gpio_mode(GPIOB, 7, 1, 0);  /* LD2 */
    gpio_mode(GPIOB, 14, 1, 0); /* LD3 */
}

void board_led(unsigned led, int on)
{
    static const uint8_t pins[3] = {0, 7, 14};
    if (led < 3u) {
        GPIOB->BSRR = on ? (1uL << pins[led]) : (1uL << (pins[led] + 16u));
    }
}

/* ---- RS-485 on USART2 ---- */

void rs485_init(uint32_t baud, char parity)
{
    gpio_mode(GPIOD, 4, 1, 0); /* DE */
    GPIOD->BSRR = 1uL << (4 + 16);
    gpio_mode(GPIOD, 5, 2, 7);
    gpio_mode(GPIOD, 6, 2, 7);

    USART2->CR1 = 0;
    USART2->BRR = (PCLK1_HZ + baud / 2u) / baud;
    uint32_t cr1 = USART_CR1_TE | USART_CR1_RE;
    if (parity == 'E' || parity == 'O') {
        cr1 |= USART_CR1_M | USART_CR1_PCE; /* 8 data bits plus parity */
        if (parity == 'O') {
            cr1 |= USART_CR1_PS;
        }
    }
    USART2->CR2 = 0; /* one stop bit */
    USART2->CR1 = cr1 | USART_CR1_UE;
}

static void rs485_clear_rx(void)
{
    while (USART2->SR & (USART_SR_RXNE | USART_SR_ORE | USART_SR_FE | USART_SR_PE | USART_SR_NE)) {
        (void)USART2->DR; /* reading SR then DR clears the error flags */
    }
}

void rs485_send(const uint8_t *buf, size_t len)
{
    rs485_clear_rx();
    GPIOD->BSRR = 1uL << 4;
    for (size_t i = 0; i < len; i++) {
        while (!(USART2->SR & USART_SR_TXE)) {
        }
        USART2->DR = buf[i];
    }
    while (!(USART2->SR & USART_SR_TC)) {
    }
    GPIOD->BSRR = 1uL << (4 + 16);
    rs485_clear_rx(); /* drop any echo from the transceiver */
}

size_t rs485_read_frame(uint8_t *buf, size_t max, uint32_t first_us, uint32_t gap_us, int *line_error)
{
    size_t n = 0;
    uint32_t last = board_us();
    *line_error = 0;
    for (;;) {
        uint32_t sr = USART2->SR;
        if (sr & USART_SR_RXNE) {
            uint8_t b = (uint8_t)USART2->DR;
            if (sr & (USART_SR_ORE | USART_SR_FE | USART_SR_PE | USART_SR_NE)) {
                *line_error = 1;
            }
            if (n < max) {
                buf[n++] = b;
            } else {
                *line_error = 1;
            }
            last = board_us();
        } else if (board_us() - last >= (n ? gap_us : first_us)) {
            return n;
        }
    }
}

/* ---- ST-LINK virtual COM port on USART3 ---- */

#define VCP_RX_SIZE 1024u
static volatile uint8_t vcp_rx[VCP_RX_SIZE];
static volatile uint32_t vcp_head, vcp_tail;

void USART3_IRQHandler(void)
{
    uint32_t sr = USART3->SR;
    if (sr & (USART_SR_RXNE | USART_SR_ORE)) {
        uint8_t b = (uint8_t)USART3->DR;
        uint32_t next = (vcp_head + 1u) % VCP_RX_SIZE;
        if (next != vcp_tail) {
            vcp_rx[vcp_head] = b;
            vcp_head = next;
        }
    }
}

void vcp_init(uint32_t baud)
{
    gpio_mode(GPIOD, 8, 2, 7);
    gpio_mode(GPIOD, 9, 2, 7);
    USART3->CR1 = 0;
    USART3->BRR = (PCLK1_HZ + baud / 2u) / baud;
    USART3->CR1 = USART_CR1_TE | USART_CR1_RE | USART_CR1_RXNEIE | USART_CR1_UE;
    NVIC_EnableIRQ(USART3_IRQn);
}

int vcp_send(const uint8_t *buf, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        while (!(USART3->SR & USART_SR_TXE)) {
        }
        USART3->DR = buf[i];
    }
    while (!(USART3->SR & USART_SR_TC)) {
    }
    return 0;
}

int vcp_recv(uint8_t *buf, size_t len, int timeout_ms)
{
    uint32_t start = board_ms();
    size_t n = 0;
    while (n == 0) {
        while (n < len && vcp_tail != vcp_head) {
            buf[n++] = vcp_rx[vcp_tail];
            vcp_tail = (vcp_tail + 1u) % VCP_RX_SIZE;
        }
        if (n == 0 && board_ms() - start >= (uint32_t)timeout_ms) {
            return 0;
        }
    }
    return (int)n;
}

void vcp_flush_rx(void)
{
    vcp_tail = vcp_head;
}
