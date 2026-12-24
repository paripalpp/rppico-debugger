/* ビット単位の SW-DP モックを相手に dap.c + swd.c を PC 上で検証する。 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "dap.h"
#include "led.h"
#include "probe_io.h"
#include "target_sense.h"

/* ---- 模擬ターゲット ---- */
enum phase { IDLE, TRN1, ACK, RDATA, TRN_W, WDATA, TRN_END };
static struct {
    enum phase phase;
    int bit;
    uint8_t req, ack;
    uint32_t shift;
    unsigned parity;
    int wait_count, fault, bad_parity, silent;
    uint32_t dp[4], ap[4], rdbuff;
    int transfers;
} t;

static uint32_t reg_read(uint8_t req) {
    unsigned a = (req >> 2) & 3;
    if (req & 1) { uint32_t old = t.rdbuff; t.rdbuff = t.ap[a]; return old; } /* posted */
    return a == 3 ? t.rdbuff : t.dp[a];
}

static void clock_bit(int host_drives, unsigned in, unsigned *out) {
    *out = 1; /* プルアップ */
    switch (t.phase) {
    case IDLE: {
        static unsigned sr, n;
        if (!host_drives) return;
        if (!n && !in) return;      /* start ビット待ち */
        sr |= in << n;
        if (++n == 8) {
            assert((sr & 0xc1) == 0x81);
            t.req = (sr >> 1) & 0x0f;
            assert(((sr >> 5) & 1) == (unsigned)__builtin_parity(t.req));
            sr = n = 0;
            if (!t.silent) { t.phase = TRN1; t.transfers++; }
        }
        break;
    }
    case TRN1:
        assert(!host_drives);
        t.ack = t.fault ? 4 : t.wait_count ? (t.wait_count--, 2) : 1;
        t.phase = ACK; t.bit = 0;
        break;
    case ACK:
        assert(!host_drives);
        *out = (t.ack >> t.bit) & 1;
        if (++t.bit == 3) {
            t.bit = 0;
            if (t.ack != 1) t.phase = TRN_END;
            else if (t.req & 2) { t.shift = reg_read(t.req); t.phase = RDATA; }
            else t.phase = TRN_W;
        }
        break;
    case RDATA:
        assert(!host_drives);
        if (t.bit < 32) *out = (t.shift >> t.bit) & 1;
        else *out = (unsigned)__builtin_parity(t.shift) ^ (unsigned)t.bad_parity;
        if (++t.bit == 33) t.phase = TRN_END;
        break;
    case TRN_END:
        assert(!host_drives);
        t.phase = IDLE;
        break;
    case TRN_W:
        assert(!host_drives);
        t.phase = WDATA; t.bit = 0; t.shift = 0;
        break;
    case WDATA:
        assert(host_drives);
        if (t.bit < 32) t.shift |= (uint32_t)in << t.bit;
        else {
            assert(in == (unsigned)__builtin_parity(t.shift));
            unsigned a = (t.req >> 2) & 3;
            if (t.req & 1) t.ap[a] = t.shift; else t.dp[a] = t.shift;
            t.phase = IDLE;
        }
        t.bit++;
        break;
    }
}

void io_write_bits(uint32_t d, unsigned n) {
    assert(n >= 1 && n <= 32);
    unsigned out;
    for (unsigned i = 0; i < n; i++) clock_bit(1, (d >> i) & 1, &out);
}
uint32_t io_read_bits(unsigned n) {
    assert(n >= 1 && n <= 32);
    uint32_t v = 0;
    unsigned out;
    for (unsigned i = 0; i < n; i++) { clock_bit(0, 0, &out); v |= (uint32_t)out << i; }
    return v;
}
static uint32_t clock_hz;
void io_set_clock(uint32_t hz) { clock_hz = hz; }
static bool target_present = true;
bool io_connect(void) { return target_present; }
void io_disconnect(void) {}
uint8_t io_swj_pins(uint8_t v, uint8_t s, uint32_t w) { (void)s; (void)w; return v; }
void io_delay_us(uint32_t us) { (void)us; }
void io_idle(void) {}
void io_led(uint8_t a, bool b) { (void)a; (void)b; }
const char *io_serial(void) { return "0123456789ABCDEF"; }

/* ---- テスト ---- */
static uint8_t resp[DAP_PACKET_SIZE];
static uint32_t len;
#define RUN(...) do { const uint8_t q[] = {__VA_ARGS__}; \
    len = dap_process(q, sizeof q, resp, sizeof resp); } while (0)
#define EXPECT(...) do { const uint8_t e[] = {__VA_ARGS__}; \
    if (len != sizeof e || memcmp(resp, e, sizeof e)) { \
        printf("FAIL line %d: len=%u:", __LINE__, (unsigned)len); \
        for (uint32_t i = 0; i < len; i++) printf(" %02x", resp[i]); \
        printf("\n"); return 1; } checks++; } while (0)
#define LE(v) (uint8_t)(v), (uint8_t)((v) >> 8), (uint8_t)((v) >> 16), (uint8_t)((v) >> 24)

static void reset_target(void) {
    memset(&t, 0, sizeof t);
    t.dp[0] = 0x0bc12477;
    t.ap[0] = 0x11111111; t.ap[1] = 0x22222222; t.ap[3] = 0x44444444;
}

int main(void) {
    int checks = 0;
    reset_target();
    dap_init();

    RUN(0x00, 0xff);             EXPECT(0x00, 2, 64, 0);
    RUN(0x00, 0xf0);             EXPECT(0x00, 1, 0x01);
    RUN(0x05, 0, 1, 0x02);       EXPECT(0x05, 0, 0);          /* 未接続 */
    RUN(0x02, 0);                EXPECT(0x02, 1);
    RUN(0x11, LE(4000000u));     EXPECT(0x11, 0);
    assert(clock_hz == 4000000u);

    RUN(0x05, 0, 1, 0x02);       EXPECT(0x05, 1, 1, LE(0x0bc12477u));
    /* AP の posted read 3 連続 */
    RUN(0x05, 0, 3, 0x03, 0x07, 0x0f);
    EXPECT(0x05, 3, 1, LE(0x11111111u), LE(0x22222222u), LE(0x44444444u));
    /* AP read の直後に DP write */
    RUN(0x05, 0, 2, 0x07, 0x08, LE(0xf0u));
    EXPECT(0x05, 2, 1, LE(0x22222222u));
    assert(t.dp[2] == 0xf0);

    RUN(0x06, 0, 3, 0, 0x07);
    EXPECT(0x06, 3, 0, 1, LE(0x22222222u), LE(0x22222222u), LE(0x22222222u));
    RUN(0x06, 0, 2, 0, 0x05, LE(0xaau), LE(0xdeadbeefu));
    EXPECT(0x06, 2, 0, 1);
    assert(t.ap[1] == 0xdeadbeefu);

    t.wait_count = 3;            /* WAIT は再試行される */
    RUN(0x05, 0, 1, 0x02);       EXPECT(0x05, 1, 1, LE(0x0bc12477u));

    RUN(0x04, 2, 2, 0, 1, 0);    EXPECT(0x04, 0);             /* idle=2 wait=2 */
    t.wait_count = 100;
    RUN(0x05, 0, 1, 0x02);       EXPECT(0x05, 0, 2);
    t.wait_count = 0;

    t.fault = 1;
    RUN(0x05, 0, 2, 0x02, 0x02); EXPECT(0x05, 0, 4);
    t.fault = 0;
    t.bad_parity = 1;
    RUN(0x05, 0, 1, 0x02);       EXPECT(0x05, 0, 8);
    t.bad_parity = 0;
    t.silent = 1;                /* ターゲット不在 */
    RUN(0x05, 0, 1, 0x02);       EXPECT(0x05, 0, 7);
    t.silent = 0;

    /* value match */
    RUN(0x05, 0, 2, 0x20, LE(0xffu), 0x12, LE(0x77u));
    EXPECT(0x05, 2, 1);
    RUN(0x05, 0, 1, 0x12, LE(0x78u));
    EXPECT(0x05, 0, 0x11);

    /* 途中で切れた要求は拒否 */
    RUN(0x05, 0, 2, 0x02);       EXPECT(0xff);
    RUN(0x06, 0, 9, 0, 0x05);    EXPECT(0xff);
    RUN(0x55);                   EXPECT(0xff);

    /* 応答に収まらない読み出し数は切り詰める */
    RUN(0x06, 0, 0xff, 0xff, 0x02);
    assert(len == 64 && resp[1] == 15 && resp[2] == 0 && resp[3] == 1);

    /* ExecuteCommands */
    RUN(0x7f, 2, 0x13, 0x00, 0x05, 0, 1, 0x02);
    EXPECT(0x7f, 2, 0x13, 0, 0x05, 1, 1, LE(0x0bc12477u));

    RUN(0x1d, 2, 0x08, 0x00, 0x88);
    EXPECT(0x1d, 0, 0xff);

    /* ターゲット喪失で切断され、再接続も拒否される */
    target_present = false;
    dap_target_lost();
    RUN(0x05, 0, 1, 0x02);       EXPECT(0x05, 0, 0);
    RUN(0x02, 0);                EXPECT(0x02, 0);
    target_present = true;
    RUN(0x05, 0, 1, 0x02);       EXPECT(0x05, 0, 0);          /* 自動復帰はしない */
    RUN(0x02, 0);                EXPECT(0x02, 1);

    /* 判定ロジック */
    target_sense_t s = {0};
    assert(!target_sense_update(&s, true, 3300, 1000));       /* 安定待ち */
    assert(!target_sense_update(&s, true, 3300, 1049));
    assert(target_sense_update(&s, true, 3300, 1050));
    assert(target_sense_update(&s, true, 2600, 1051));        /* ヒステリシス内 */
    assert(!target_sense_update(&s, true, 2599, 1052));
    assert(!target_sense_update(&s, true, 2650, 2000));       /* 復帰は 2700 以上 */
    assert(!target_sense_update(&s, true, 2650, 3000));
    assert(!target_sense_update(&s, false, 3300, 4000));      /* GND なし */
    assert(target_sense_update(&s, false, 3300, 5000) == !GNDDET_REQUIRED);
    assert(!target_sense_update(&s, true, 1800, 6000));       /* 1.8V は駆動しない */
    assert(!target_sense_update(&s, true, 1800, 7000));
    assert(!target_sense_update(&s, true, 5000, 8000));
    assert(!target_sense_update(&s, true, 5000, 9000));
    assert(!target_sense_update(&s, true, 3300, 0xfffffff0u)); /* 時刻の桁あふれ */
    assert(target_sense_update(&s, true, 3300, 0x30u));
    assert(target_sense_update(&s, false, 3300, 0x31u) == !GNDDET_REQUIRED);
    assert(!target_sense_update(&s, false, 0, 0x32u));        /* VTref 断は即停止 */

    /* LED パターン */
    led_t l = {0};
    assert(!led_state(&l, 5000, false, false));
    assert(led_state(&l, 5000, false, true));                 /* 接続中は点灯 */
    const bool two[10] = {1, 0, 1, 0, 0, 0, 0, 0, 0, 0};      /* 警告: 2 回点滅 */
    for (int i = 0; i < 10; i++) assert(led_state(&l, 6000u + 100u * i, true, true) == two[i]);
    for (uint32_t ms = 7000; ms < 9000; ms += 100) led_activity(&l, ms); /* 待機中のポーリング */
    assert(!l.busy);
    for (unsigned i = 0; i < LED_BUSY_PACKETS; i++) led_activity(&l, 10000);
    for (int i = 0; i < 5; i++)                               /* 通信中は警告より優先 */
        assert(led_state(&l, 10000u + 100u * i, true, false) == !(i & 1));
    assert(!led_state(&l, 10000u + LED_HOLD_MS, false, false));

    led_t r = {0};
    led_result(&r, 100, true);
    assert(led_state(&r, 150, true, false));                  /* 成功表示が最優先 */
    led_result(&r, 100, false);
    assert(led_state(&r, 100, false, true) && !led_state(&r, 150, false, true));
    assert(led_state(&r, 100 + LED_RESULT_MS, false, true));

    printf("OK: %d checks, %d SWD transfers\n", checks, t.transfers);
    return 0;
}
