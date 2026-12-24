#include "usb_dap.h"

#include "config.h"
#include "dap.h"
#include "device/usbd_pvt.h"
#include "probe_io.h"
#include "tusb.h"

/* 汎用の vendor クラスは FIFO でパケット境界が失われるため、
 * 1 パケット = 1 コマンドを保つ専用ドライバにする。 */

static struct {
    uint8_t rhport, ep_in, ep_out;
    uint32_t head, tail;              /* 単調増加 */
    uint32_t generation;
    bool out_armed;
    uint16_t len[DAP_PACKET_COUNT];
    CFG_TUSB_MEM_ALIGN uint8_t req[DAP_PACKET_COUNT][DAP_PACKET_SIZE];
    CFG_TUSB_MEM_ALIGN uint8_t resp[DAP_PACKET_SIZE];
} u;

static void arm_out(void) {
    if (u.out_armed || !u.ep_out || u.head - u.tail >= DAP_PACKET_COUNT) return;
    u.out_armed = usbd_edpt_xfer(u.rhport, u.ep_out, u.req[u.head % DAP_PACKET_COUNT],
                                 DAP_PACKET_SIZE);
}

static void drv_reset(uint8_t rhport) {
    (void)rhport;
    u.ep_in = u.ep_out = 0;
    u.head = u.tail = 0;
    u.out_armed = false;
    u.generation++;
    if (dap_is_connected()) io_disconnect();
    dap_init();
}

static void drv_init(void) { drv_reset(0); }

static uint16_t drv_open(uint8_t rhport, tusb_desc_interface_t const *itf, uint16_t max_len) {
    TU_VERIFY(itf->bInterfaceClass == TUSB_CLASS_VENDOR_SPECIFIC && itf->bNumEndpoints == 2, 0);
    uint16_t len = sizeof(tusb_desc_interface_t) + 2 * sizeof(tusb_desc_endpoint_t);
    TU_VERIFY(max_len >= len, 0);
    u.rhport = rhport;
    TU_ASSERT(usbd_open_edpt_pair(rhport, tu_desc_next(itf), 2, TUSB_XFER_BULK,
                                  &u.ep_out, &u.ep_in), 0);
    arm_out();
    return len;
}

static bool drv_control(uint8_t rhport, uint8_t stage, tusb_control_request_t const *request) {
    (void)rhport; (void)stage; (void)request;
    return false;
}

static bool drv_xfer(uint8_t rhport, uint8_t ep, xfer_result_t result, uint32_t bytes) {
    (void)rhport;
    if (ep != u.ep_out) return true;
    u.out_armed = false;
    if (result == XFER_RESULT_SUCCESS && bytes) {
        uint32_t slot = u.head % DAP_PACKET_COUNT;
        if (u.req[slot][0] == DAP_ID_TRANSFER_ABORT) {
            dap_abort();              /* 応答なし、キューにも積まない */
        } else {
            u.len[slot] = (uint16_t)bytes;
            u.head++;
        }
    }
    arm_out();
    return true;
}

static usbd_class_driver_t const driver = {
    .name = "CMSIS-DAP",
    .init = drv_init,
    .reset = drv_reset,
    .open = drv_open,
    .control_xfer_cb = drv_control,
    .xfer_cb = drv_xfer,
};

usbd_class_driver_t const *usbd_app_driver_get_cb(uint8_t *count) {
    *count = 1;
    return &driver;
}

void usb_dap_task(void) {
    if (!u.ep_in || u.head == u.tail || usbd_edpt_busy(u.rhport, u.ep_in)) return;

    uint32_t slot = u.tail % DAP_PACKET_COUNT;
    uint32_t generation = u.generation;
    uint8_t id = u.req[slot][0];
    if (id == 0x05 || id == 0x06 || id == 0x7f) io_activity();
    uint32_t n = dap_process(u.req[slot], u.len[slot], u.resp, sizeof u.resp);
    if (generation != u.generation) return; /* 処理中にバスリセット */

    usbd_edpt_xfer(u.rhport, u.ep_in, u.resp, (uint16_t)n);
    u.tail++;
    arm_out();
}
