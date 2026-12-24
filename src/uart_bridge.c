/* USB CDC <-> UART。受信は割り込みでためるので SWD 処理中も取りこぼしにくい。 */
#include "uart_bridge.h"

#include <stdio.h>

#include "config.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/uart.h"
#include "tusb.h"

#define RX_SIZE 4096u /* 2 のべき乗 */

static uint8_t rx_buf[RX_SIZE];
static volatile uint32_t rx_head, rx_tail;
static bool enabled;
static notice_t notice, announced;
static uint32_t notice_mv;
static bool notice_gnd;

static void on_uart_rx(void) {
    while (uart_is_readable(BRIDGE_UART)) {
        uint8_t c = (uint8_t)uart_getc(BRIDGE_UART);
        if (rx_head - rx_tail < RX_SIZE) rx_buf[rx_head++ % RX_SIZE] = c;
    }
}

static void release_pin(uint pin) {
    gpio_init(pin);          /* SIO 入力 */
    gpio_disable_pulls(pin); /* 電源断のターゲットへ逆流させない */
}

void uart_bridge_set_enabled(bool on) {
    if (on == enabled) return;
    enabled = on;
    if (on) {
        gpio_set_function(PIN_UART_TX, GPIO_FUNC_UART);
        gpio_set_function(PIN_UART_RX, GPIO_FUNC_UART);
        gpio_pull_up(PIN_UART_RX);
        while (uart_is_readable(BRIDGE_UART)) (void)uart_getc(BRIDGE_UART);
        uart_set_irq_enables(BRIDGE_UART, true, false);
    } else {
        uart_set_irq_enables(BRIDGE_UART, false, false);
        release_pin(PIN_UART_TX);
        release_pin(PIN_UART_RX);
        rx_tail = rx_head;
    }
}

void uart_bridge_set_notice(notice_t n, uint32_t vtref_mv, bool gnd_present) {
    notice = n;
    notice_mv = vtref_mv;
    notice_gnd = gnd_present;
}

static void announce(void) {
    if (notice == announced) return;
    if (notice != NOTICE_NONE) {
        char msg[96];
        int n = snprintf(msg, sizeof msg, "\r\n[probe] %s (VTref=%umV, GNDDET=%s)\r\n",
                         notice == NOTICE_NOT_READY ? "ERROR: target not ready"
                                                    : "WARNING: GND detect open",
                         (unsigned)notice_mv, notice_gnd ? "low" : "open");
        if (tud_cdc_write_available() < (uint32_t)n) return; /* 次回に再送 */
        tud_cdc_write(msg, (uint32_t)n);
    }
    announced = notice;
}

void uart_bridge_init(void) {
    uart_init(BRIDGE_UART, 115200);
    release_pin(PIN_UART_TX);
    release_pin(PIN_UART_RX);

    int irq = UART_IRQ_NUM(BRIDGE_UART);
    irq_set_exclusive_handler(irq, on_uart_rx);
    irq_set_enabled(irq, true);
}

void uart_bridge_task(void) {
    if (tud_cdc_connected()) {
        announce();
        while (rx_tail != rx_head && tud_cdc_write_available()) {
            tud_cdc_write_char((char)rx_buf[rx_tail % RX_SIZE]);
            rx_tail++;
        }
        tud_cdc_write_flush();
    } else {
        rx_tail = rx_head;
        announced = NOTICE_NONE; /* 開き直されたら再表示 */
    }
    if (!enabled) {
        tud_cdc_read_flush(); /* ターゲットがいない間の送信データは捨てる */
        return;
    }
    while (tud_cdc_available() && uart_is_writable(BRIDGE_UART)) {
        uart_putc_raw(BRIDGE_UART, (char)tud_cdc_read_char());
    }
}

void tud_cdc_line_coding_cb(uint8_t itf, cdc_line_coding_t const *coding) {
    (void)itf;
    if (!coding->bit_rate) return;
    uart_parity_t parity = coding->parity == 1 ? UART_PARITY_ODD
                         : coding->parity == 2 ? UART_PARITY_EVEN
                                               : UART_PARITY_NONE;
    uint data_bits = coding->data_bits >= 5 && coding->data_bits <= 8 ? coding->data_bits : 8;
    uart_set_baudrate(BRIDGE_UART, coding->bit_rate);
    uart_set_format(BRIDGE_UART, data_bits, coding->stop_bits == 2 ? 2 : 1, parity);
}
