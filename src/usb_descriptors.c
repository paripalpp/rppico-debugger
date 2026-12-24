#include <string.h>

#include "probe_io.h"
#include "tusb.h"

/* 0x1209:0x0001 は pid.codes のテスト用 ID。配布する場合は自分の ID に変えること。 */
#define USB_VID 0x1209
#define USB_PID 0x0001

enum { ITF_DAP, ITF_CDC, ITF_CDC_DATA, ITF_MSC, ITF_COUNT };
enum { STR_LANG, STR_VENDOR, STR_PRODUCT, STR_SERIAL, STR_DAP, STR_CDC, STR_MSC };

#define VENDOR_REQUEST_MS_OS 0x01
#define MS_OS_20_LEN 0xb2

static tusb_desc_device_t const device_descriptor = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0210, /* BOS を読ませる */
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = USB_VID,
    .idProduct = USB_PID,
    .bcdDevice = 0x0110,
    .iManufacturer = STR_VENDOR,
    .iProduct = STR_PRODUCT,
    .iSerialNumber = STR_SERIAL,
    .bNumConfigurations = 1,
};

#define CONFIG_LEN (TUD_CONFIG_DESC_LEN + TUD_VENDOR_DESC_LEN + TUD_CDC_DESC_LEN + TUD_MSC_DESC_LEN)

static uint8_t const config_descriptor[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_COUNT, 0, CONFIG_LEN, 0, 100),
    TUD_VENDOR_DESCRIPTOR(ITF_DAP, STR_DAP, 0x01, 0x81, 64),
    TUD_CDC_DESCRIPTOR(ITF_CDC, STR_CDC, 0x82, 8, 0x03, 0x83, 64),
    TUD_MSC_DESCRIPTOR(ITF_MSC, STR_MSC, 0x04, 0x84, 64),
};

static uint8_t const bos_descriptor[] = {
    TUD_BOS_DESCRIPTOR(TUD_BOS_DESC_LEN + TUD_BOS_MICROSOFT_OS_DESC_LEN, 1),
    TUD_BOS_MS_OS_20_DESCRIPTOR(MS_OS_20_LEN, VENDOR_REQUEST_MS_OS),
};

/* Windows に WinUSB を自動で割り当てさせる */
static uint8_t const ms_os_20_descriptor[] = {
    /* set header */
    U16_TO_U8S_LE(10), U16_TO_U8S_LE(MS_OS_20_SET_HEADER_DESCRIPTOR),
    U32_TO_U8S_LE(0x06030000), U16_TO_U8S_LE(MS_OS_20_LEN),
    /* configuration subset */
    U16_TO_U8S_LE(8), U16_TO_U8S_LE(MS_OS_20_SUBSET_HEADER_CONFIGURATION),
    0, 0, U16_TO_U8S_LE(MS_OS_20_LEN - 10),
    /* function subset */
    U16_TO_U8S_LE(8), U16_TO_U8S_LE(MS_OS_20_SUBSET_HEADER_FUNCTION),
    ITF_DAP, 0, U16_TO_U8S_LE(MS_OS_20_LEN - 10 - 8),
    /* compatible ID */
    U16_TO_U8S_LE(20), U16_TO_U8S_LE(MS_OS_20_FEATURE_COMPATBLE_ID),
    'W', 'I', 'N', 'U', 'S', 'B', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    /* DeviceInterfaceGUIDs: CMSIS-DAP v2 の規定 GUID */
    U16_TO_U8S_LE(132), U16_TO_U8S_LE(MS_OS_20_FEATURE_REG_PROPERTY),
    U16_TO_U8S_LE(7), U16_TO_U8S_LE(42),
    'D',0,'e',0,'v',0,'i',0,'c',0,'e',0,'I',0,'n',0,'t',0,'e',0,'r',0,'f',0,'a',0,'c',0,
    'e',0,'G',0,'U',0,'I',0,'D',0,'s',0,0,0,
    U16_TO_U8S_LE(80),
    '{',0,'C',0,'D',0,'B',0,'3',0,'B',0,'5',0,'A',0,'D',0,'-',0,'2',0,'9',0,'3',0,'B',0,
    '-',0,'4',0,'6',0,'6',0,'3',0,'-',0,'A',0,'A',0,'3',0,'6',0,'-',0,'1',0,'A',0,'A',0,
    'E',0,'4',0,'6',0,'4',0,'6',0,'3',0,'7',0,'7',0,'6',0,'}',0,0,0,0,0,
};
TU_VERIFY_STATIC(sizeof(ms_os_20_descriptor) == MS_OS_20_LEN, "MS OS 2.0 size");

uint8_t const *tud_descriptor_device_cb(void) { return (uint8_t const *)&device_descriptor; }

uint8_t const *tud_descriptor_configuration_cb(uint8_t index) {
    (void)index;
    return config_descriptor;
}

uint8_t const *tud_descriptor_bos_cb(void) { return bos_descriptor; }

bool tud_vendor_control_xfer_cb(uint8_t rhport, uint8_t stage,
                                tusb_control_request_t const *request) {
    if (stage != CONTROL_STAGE_SETUP) return true;
    if (request->bmRequestType_bit.type == TUSB_REQ_TYPE_VENDOR &&
        request->bRequest == VENDOR_REQUEST_MS_OS && request->wIndex == 7) {
        return tud_control_xfer(rhport, request, (void *)(uintptr_t)ms_os_20_descriptor,
                                sizeof ms_os_20_descriptor);
    }
    return false;
}

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    static uint16_t buf[33];
    (void)langid;
    const char *s;
    unsigned n;
    switch (index) {
    case STR_LANG:
        buf[1] = 0x0409;
        buf[0] = (uint16_t)((TUSB_DESC_STRING << 8) | 4);
        return buf;
    case STR_VENDOR:  s = "DIY"; break;
    /* ホストツールは名前に "CMSIS-DAP" が含まれることで認識する */
    case STR_PRODUCT: s = "RP2040 CMSIS-DAP"; break;
    case STR_SERIAL:  s = io_serial(); break;
    case STR_DAP:     s = "RP2040 CMSIS-DAP v2"; break;
    case STR_CDC:     s = "RP2040 Probe UART"; break;
    case STR_MSC:     s = "RP2040 Probe Drive"; break;
    default: return NULL;
    }
    n = (unsigned)strlen(s);
    if (n > 32) n = 32;
    for (unsigned i = 0; i < n; i++) buf[1 + i] = (uint8_t)s[i];
    buf[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * n + 2));
    return buf;
}
