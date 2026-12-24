#include "probe_io.h"

#include "config.h"
#include "dap.h"
#include "hardware/adc.h"
#include "hardware/clocks.h"
#include "hardware/flash.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/sync.h"
#include "led.h"
#include "pico/stdlib.h"
#include "pico/unique_id.h"
#include "swd.pio.h"
#include "target_sense.h"
#include "tusb.h"
#include "uart_bridge.h"

#define SWD_PIO pio0

_Static_assert(STORE_DATA_OFFSET + 0x80000u <= PICO_FLASH_SIZE_BYTES, "image store does not fit");

static uint sm, offset;
static bool connected;
static bool pins_on_pio;
static target_sense_t target;
static led_t led;
static bool host_led; /* ホストが指定した接続 LED の状態 */

/* SM がコマンド待ちになる(= 送信がすべて終わる)まで待つ */
static void wait_idle(void) {
    uint32_t stall = 1u << (PIO_FDEBUG_TXSTALL_LSB + sm);
    SWD_PIO->fdebug = stall;
    while (!(SWD_PIO->fdebug & stall)) tight_loop_contents();
}

static void claim_pins(void) {
    if (pins_on_pio) return;
    pio_gpio_init(SWD_PIO, PIN_SWCLK);
    pio_gpio_init(SWD_PIO, PIN_SWDIO);
    pins_on_pio = true;
}

static uint32_t command(unsigned n, bool output, uint target) {
    return (n - 1u) | ((uint32_t)output << 8) | ((uint32_t)(offset + target) << 9);
}

void io_write_bits(uint32_t data, unsigned n) {
    if (!connected) return;
    claim_pins();
    pio_sm_put_blocking(SWD_PIO, sm, command(n, true, swd_offset_write_cmd));
    pio_sm_put_blocking(SWD_PIO, sm, data);
}

uint32_t io_read_bits(unsigned n) {
    if (!connected) return 0xffffffffu >> (32u - n);
    claim_pins();
    pio_sm_put_blocking(SWD_PIO, sm, command(n, false, swd_offset_read_cmd));
    return pio_sm_get_blocking(SWD_PIO, sm) >> (32u - n);
}

void io_set_clock(uint32_t hz) {
    float div = (float)clock_get_hz(clk_sys) / (4.0f * (float)hz);
    if (div < 1.0f) div = 1.0f;
    if (div > 65535.0f) div = 65535.0f;
    wait_idle();
    pio_sm_set_clkdiv(SWD_PIO, sm, div);
}

bool io_connect(void) {
    if (!target.ready) return false;
    claim_pins();
    uint32_t mask = (1u << PIN_SWCLK) | (1u << PIN_SWDIO);
    pio_sm_set_pins_with_mask(SWD_PIO, sm, 1u << PIN_SWDIO, mask);
    pio_sm_set_pindirs_with_mask(SWD_PIO, sm, mask, mask);
    connected = true;
    return true;
}

void io_disconnect(void) {
    wait_idle();
    claim_pins(); /* SWJ_Pins で SIO 駆動したままにしない */
    pio_sm_set_pindirs_with_mask(SWD_PIO, sm, 0, (1u << PIN_SWCLK) | (1u << PIN_SWDIO));
    gpio_set_dir(PIN_NRESET, GPIO_IN);
    connected = false;
}

static uint8_t read_pins(void) {
    return (uint8_t)((gpio_get(PIN_SWCLK) << 0) | (gpio_get(PIN_SWDIO) << 1) |
                     (gpio_get(PIN_NRESET) << 7));
}

uint8_t io_swj_pins(uint8_t value, uint8_t select, uint32_t wait_us) {
    if (connected && (select & 0x03)) {
        wait_idle();
        /* SIO に切り替えて直接操作する。次の SWD 転送で PIO に戻る。 */
        const uint pin[2] = {PIN_SWCLK, PIN_SWDIO};
        for (int i = 0; i < 2; i++) {
            if (!(select & (1u << i))) continue;
            gpio_put(pin[i], (value >> i) & 1u);
            gpio_set_dir(pin[i], GPIO_OUT);
            gpio_set_function(pin[i], GPIO_FUNC_SIO);
            pins_on_pio = false;
        }
    }
    if ((select & 0x80) && target.ready) {
        /* 出力値は 0 固定。High は入力にして開放する。 */
        gpio_set_dir(PIN_NRESET, (value & 0x80) ? GPIO_IN : GPIO_OUT);
    }
    if (wait_us > 3000000u) wait_us = 3000000u;
    absolute_time_t end = make_timeout_time_us(wait_us);
    uint8_t mask = select & 0x83;
    while (wait_us && (read_pins() & mask) != (value & mask) && !time_reached(end)) {
        io_idle();
    }
    return read_pins();
}

void io_delay_us(uint32_t us) { busy_wait_us_32(us); }

void io_target_task(void);

static uint32_t read_vtref_mv(void) {
    uint32_t sum = 0;
    for (int i = 0; i < 8; i++) sum += adc_read();
    return sum / 8u * 3300u * VTREF_DIVIDER / 4095u;
}

/* ターゲットに向くピンのプル抵抗。未検出の間はすべて外す。 */
static void set_target_pulls(bool on) {
    gpio_disable_pulls(PIN_SWCLK);
    gpio_disable_pulls(PIN_SWDIO);
    gpio_disable_pulls(PIN_NRESET);
    if (on) {
        gpio_pull_up(PIN_SWDIO);
        gpio_pull_up(PIN_NRESET);
    }
}

void io_target_task(void) {
    static uint32_t last_ms;
    uint32_t now = to_ms_since_boot(get_absolute_time());
    if (now == last_ms) return; /* 1ms ごと */
    last_ms = now;

    bool was = target.ready;
    bool gnd = !gpio_get(PIN_GNDDET);
    uint32_t mv = read_vtref_mv();
    bool ready = target_sense_update(&target, gnd, mv, now);

    if (ready != was) {
        if (ready) {
            set_target_pulls(true);
        } else {
            io_disconnect();
            dap_target_lost();
            set_target_pulls(false);
            host_led = false;
        }
        uart_bridge_set_enabled(ready);
    }

    bool warn = ready && !gnd;
    uart_bridge_set_notice(!ready ? NOTICE_NOT_READY : warn ? NOTICE_NO_GNDDET : NOTICE_NONE,
                           mv, gnd);
    gpio_put(PIN_LED, led_state(&led, now, warn, host_led));
}

void io_activity(void) { led_activity(&led, to_ms_since_boot(get_absolute_time())); }

void io_busy(void) {
    led.busy = true;
    led.busy_ms = to_ms_since_boot(get_absolute_time());
    io_target_task(); /* tud_task は呼ばない (MSC コールバック内から使うため) */
}

void io_result(bool ok) {
    led.busy = false;
    led_result(&led, to_ms_since_boot(get_absolute_time()), ok);
}

bool io_button(void) { return !gpio_get(PIN_BUTTON); }

const uint8_t *io_store_ptr(uint32_t offset) { return (const uint8_t *)(XIP_BASE + offset); }

/* 消去・書き込み中はフラッシュから実行できないので割り込みを止める */
void io_store_erase(uint32_t offset, uint32_t len) {
    io_busy();
    uint32_t irq = save_and_disable_interrupts();
    flash_range_erase(offset, len);
    restore_interrupts(irq);
}

void io_store_program(uint32_t offset, const uint8_t *data, uint32_t len) {
    uint32_t irq = save_and_disable_interrupts();
    flash_range_program(offset, data, len);
    restore_interrupts(irq);
}

void io_idle(void) {
    io_target_task();
    tud_task();
    uart_bridge_task();
}

void io_led(uint8_t type, bool on) {
    if (type == 0) host_led = on; /* 反映は io_target_task */
}

const char *io_serial(void) {
    static char serial[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
    if (!serial[0]) pico_get_unique_board_id_string(serial, sizeof serial);
    return serial;
}

void probe_io_init(void) {
    gpio_init(PIN_LED);
    gpio_set_dir(PIN_LED, GPIO_OUT);

    gpio_init(PIN_NRESET);
    gpio_put(PIN_NRESET, 0);

    gpio_init(PIN_SWCLK);
    gpio_init(PIN_SWDIO);
    set_target_pulls(false);

    gpio_init(PIN_BUTTON);
    gpio_pull_up(PIN_BUTTON);

    gpio_init(PIN_GNDDET);
    gpio_pull_up(PIN_GNDDET);
    adc_init();
    adc_gpio_init(PIN_VTREF);
    adc_select_input(VTREF_ADC_CH);

    offset = pio_add_program(SWD_PIO, &swd_program);
    sm = (uint)pio_claim_unused_sm(SWD_PIO, true);

    pio_sm_config c = swd_program_get_default_config(offset);
    sm_config_set_sideset_pins(&c, PIN_SWCLK);
    sm_config_set_out_pins(&c, PIN_SWDIO, 1);
    sm_config_set_in_pins(&c, PIN_SWDIO);
    sm_config_set_out_shift(&c, true, false, 32);
    sm_config_set_in_shift(&c, true, false, 32);
    pio_sm_init(SWD_PIO, sm, offset + swd_offset_next_cmd, &c);
    pio_sm_set_enabled(SWD_PIO, sm, true);
    io_set_clock(SWD_DEFAULT_HZ);
}
