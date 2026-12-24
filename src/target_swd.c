#include "target_swd.h"

#include <stddef.h>

#include "probe_io.h"
#include "swd.h"

/* request 値 (APnDP, RnW, A[3:2]) */
#define DP_IDCODE_R  0x02u
#define DP_ABORT_W   0x00u
#define DP_CTRL_W    0x04u
#define DP_CTRL_R    0x06u
#define DP_SELECT_W  0x08u
#define AP_CSW_W     0x01u
#define AP_TAR_W     0x05u
#define AP_DRW_W     0x0du
#define AP_DRW_R     0x0fu

#define CTRL_PWRUP_REQ 0x50000000u
#define CTRL_PWRUP_ACK 0xa0000000u
#define CSW_WORD_INC   0x23000012u /* 32bit、アドレス自動加算 */
#define WAIT_RETRY     10000u

static const swd_config_t cfg = {.turnaround = 1, .data_phase = false, .idle_cycles = 2};

static bool xfer(uint8_t req, uint32_t *data) {
    uint8_t ack;
    uint32_t retry = WAIT_RETRY;
    do {
        ack = swd_transfer(&cfg, req, data);
    } while (ack == SWD_ACK_WAIT && retry--);
    if (ack == SWD_ACK_OK) return true;
    uint32_t clear = 0x1e; /* sticky エラーを解除して次に備える */
    swd_transfer(&cfg, DP_ABORT_W, &clear);
    return false;
}

static bool write_reg(uint8_t req, uint32_t value) { return xfer(req, &value); }

static void line_reset(void) {
    io_write_bits(0xffffffffu, 32);
    io_write_bits(0xffffffffu, 32);
}

bool target_attach(void) {
    uint32_t v;
    line_reset();
    io_write_bits(0xe79eu, 16); /* JTAG -> SWD */
    line_reset();
    io_write_bits(0, 8);
    if (!xfer(DP_IDCODE_R, &v)) return false;
    if (!write_reg(DP_ABORT_W, 0x1e) || !write_reg(DP_SELECT_W, 0) ||
        !write_reg(DP_CTRL_W, CTRL_PWRUP_REQ)) return false;
    for (unsigned i = 0; i < 1000; i++) {
        if (!xfer(DP_CTRL_R, &v)) return false;
        if ((v & CTRL_PWRUP_ACK) == CTRL_PWRUP_ACK) return write_reg(AP_CSW_W, CSW_WORD_INC);
    }
    return false;
}

void target_detach(void) { write_reg(DP_CTRL_W, 0); }

bool target_write32(uint32_t addr, uint32_t value) {
    return write_reg(AP_TAR_W, addr) && write_reg(AP_DRW_W, value) && xfer(SWD_DP_RDBUFF, NULL);
}

bool target_write64(uint32_t addr, uint32_t lo, uint32_t hi) {
    return write_reg(AP_TAR_W, addr) && write_reg(AP_DRW_W, lo) && write_reg(AP_DRW_W, hi) &&
           xfer(SWD_DP_RDBUFF, NULL);
}

bool target_read32(uint32_t addr, uint32_t *value) {
    return write_reg(AP_TAR_W, addr) && xfer(AP_DRW_R, NULL) && xfer(SWD_DP_RDBUFF, value);
}

bool target_read64(uint32_t addr, uint32_t *lo, uint32_t *hi) {
    return write_reg(AP_TAR_W, addr) && xfer(AP_DRW_R, NULL) && xfer(AP_DRW_R, lo) &&
           xfer(SWD_DP_RDBUFF, hi);
}
