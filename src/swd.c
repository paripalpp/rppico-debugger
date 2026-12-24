#include "swd.h"

#include "probe_io.h"

static unsigned parity32(uint32_t v) { return (unsigned)__builtin_parity(v); }

static void write_zeros(unsigned n) {
    while (n) {
        unsigned chunk = n > 32 ? 32 : n;
        io_write_bits(0, chunk);
        n -= chunk;
    }
}

uint8_t swd_transfer(const swd_config_t *cfg, uint8_t request, uint32_t *data) {
    bool read = request & SWD_REQ_RNW;
    uint32_t header = 0x81u                        /* start, park */
                    | ((uint32_t)(request & 0x0f) << 1)
                    | (parity32(request & 0x0f) << 5);
    io_write_bits(header, 8);
    io_read_bits(cfg->turnaround);
    uint8_t ack = (uint8_t)io_read_bits(3);

    if (ack == SWD_ACK_OK) {
        if (read) {
            uint32_t value = io_read_bits(32);
            unsigned parity = io_read_bits(1);
            io_read_bits(cfg->turnaround);
            if (parity != parity32(value)) ack = SWD_ERROR;
            if (data) *data = value;
        } else {
            uint32_t value = data ? *data : 0;
            io_read_bits(cfg->turnaround);
            io_write_bits(value, 32);
            io_write_bits(parity32(value), 1);
        }
        write_zeros(cfg->idle_cycles);
    } else if (ack == SWD_ACK_WAIT || ack == SWD_ACK_FAULT) {
        if (cfg->data_phase && read) {
            io_read_bits(32);
            io_read_bits(1);
        }
        io_read_bits(cfg->turnaround);
        if (cfg->data_phase && !read) write_zeros(33);
    } else {
        /* 応答なし・化け: データ位相分を空クロックして線を取り戻す */
        io_read_bits(cfg->turnaround);
        io_read_bits(32);
        io_read_bits(1);
    }
    return ack;
}
