#include "dap.h"
#include "probe_io.h"
#include "tusb.h"
#include "uart_bridge.h"
#include "usb_dap.h"
#include "usb_msc.h"

void probe_io_init(void);
void io_target_task(void);

int main(void) {
    probe_io_init();
    uart_bridge_init();
    dap_init();
    tusb_init();

    for (;;) {
        io_target_task();
        tud_task();
        usb_dap_task();
        usb_msc_task();
        uart_bridge_task();
    }
}
