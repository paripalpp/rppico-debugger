#pragma once

#define PIN_NRESET    7   /* ターゲット RUN/nRESET (オープンドレイン駆動) */
#define PIN_SWCLK     6
#define PIN_SWDIO     5
#define PIN_UART_TX   8   /* -> ターゲット RX */
#define PIN_UART_RX   9   /* <- ターゲット TX */
#define PIN_GNDDET    27   /* GND detect: Low = 接続あり (内部プルアップ) */
#define PIN_VTREF     29  /* VTref を 1/2 に分圧して入力 (GP26..29) */
#define VTREF_ADC_CH  (PIN_VTREF - 26)
#define PIN_LED       25  /* Pico の基板 LED */
/* 保存したイメージを書き込むボタン (押すと Low)。WeAct RP2040 の KEY は GP23。
 * 無印の Pico の GP23 は電源回路につながっているので、別のピンに外付けすること。 */
#define PIN_BUTTON    23
#define BRIDGE_UART   uart1

/* 信号は 3.3V 固定なので、この範囲外の VTref では駆動しない */
#define VTREF_DIVIDER       2u
#define VTREF_MIN_MV        2700u
#define VTREF_MAX_MV        3600u
#define VTREF_HYSTERESIS_MV 100u
#define TARGET_SETTLE_MS    50u
/* 0: GND detect が無くても警告 (LED 点滅 + シリアル表示) だけで動く。1: 必須 */
#ifndef GNDDET_REQUIRED
#define GNDDET_REQUIRED     0
#endif

/* LED: この時間内にこの数以上の転送パケットが来たら「通信中」 */
#define LED_WINDOW_MS    100u
#define LED_BUSY_PACKETS 16u
#define LED_HOLD_MS      500u

/* USB ドライブへのドラッグ&ドロップ書き込み */
#define MSC_SWD_HZ           4000000u
#define MSC_HEX_TIMEOUT_MS   5000u
#define MSC_BIN_TIMEOUT_MS   2000u
#define MSC_REMOUNT_QUIET_MS 2000u

#define BUTTON_DEBOUNCE_MS   30u
#define LED_RESULT_MS        2000u
/* イメージ保存領域: 2MB フラッシュの後ろ 512KB と、その手前のヘッダ 1 セクタ */
#define STORE_HEADER_OFFSET  0x17f000u
#define STORE_DATA_OFFSET    0x180000u

#define SWD_DEFAULT_HZ   1000000u

#define DAP_PACKET_SIZE  64u
#define DAP_PACKET_COUNT 4u
#define FW_VERSION       "1.0.0"
