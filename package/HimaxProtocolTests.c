// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests of HimaxProtocol.c and TouchBoard.h for TB-J607F (no proprietary firmware required).
// Runs against a synthetic descriptor/partition table + simulated HX83102E SPI chip by default;
// optionally pass a real Himax_firmware.bin path as argv[1] to validate a real image locally.
// Compile:
//   cc -std=c11 -Wall -Wextra -Werror -I device/package device/package/HimaxProtocolTests.c device/package/HimaxProtocol.c -o /tmp/hx_tests && /tmp/hx_tests
#include "HimaxProtocol.h"
#include "TouchBoard.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

struct sim {
    uint8_t code[0x10000 + 0x4000], data[0x10000];
    uint32_t addr, state, isr, reload, crc_from, crc_result, fw_started, overlay_requested, reads_since_start;
    uint8_t conti, incr, psw_lb, psw_ub, rst;
    unsigned resets, transfers, bad;
    uint8_t event[HX_EVENT_LEN];
};

static uint8_t *mem(struct sim *s, uint32_t a) {
    if (a >= 0x20000000u && a < 0x20000000u + sizeof s->code) return s->code + (a - 0x20000000u);
    if (a >= 0x10000000u && a < 0x10000000u + sizeof s->data) return s->data + (a - 0x10000000u);
    return NULL;
}
static uint32_t get32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static void reg_write(struct sim *s, uint32_t a, uint32_t v) {
    uint8_t *m = mem(s, a);
    if (m) {
        put32(m, v);
        if (a == 0x10007FFCu && v == 0x22222222u && s->overlay_requested) put32(mem(s, 0x100072C0u), 0x000072C0u);
        return;
    }
    switch (a) {
    case 0x9000005Cu: s->isr = v; if (v == 0xA5 && s->state == 0x05) s->isr = 0x87; break;
    case 0x90000018u: if (v == 0x55) { s->state = 0x04; s->psw_lb = s->psw_ub = 0; } break;
    case 0x90000048u: if (v == 0xEC) { s->reload = 0x01EC; s->fw_started = 1; s->state = 0x05; } break;
    case 0x80050020u: s->crc_from = v; break;
    case 0x80050028u: {
        uint32_t words = v & 0xffff;
        assert((v >> 16) == 0x99);
        s->crc_result = hx_crc_sw(mem(s, s->crc_from), words * 4);
        break;
    }
    default: break;
    }
}
static uint32_t reg_read(struct sim *s, uint32_t a) {
    uint8_t *m = mem(s, a);
    if (m) {
        if (a == 0x10007FFCu && s->fw_started && get32(m) == 0xA55A5AA5u && ++s->reads_since_start > 2) {
            put32(m, 0x11111111u);
            s->overlay_requested = 1;
        }
        return get32(m);
    }
    switch (a) {
    case 0x900000A8u: return (s->psw_lb == 0x27 && s->psw_ub == 0x95 && !s->fw_started) ? 0x0C : s->state;
    case 0x900000D0u: return 0x83102E00u;
    case 0x9000005Cu: return s->isr;
    case 0x90000048u: return s->reload;
    case 0x80050000u: return 0;
    case 0x80050018u: return s->crc_result;
    default: return 0;
    }
}

static int sim_xfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len) {
    struct sim *s = ctx;
    ++s->transfers;
    if (!s->rst || len < 2) { ++s->bad; return -1; }
    if (tx[0] == 0xF2) {
        assert(!rx);
        uint8_t cmd = tx[1];
        const uint8_t *d = tx + 2;
        size_t n = len - 2;
        if (cmd == 0x13) s->conti = d[0];
        else if (cmd == 0x0D) s->incr = d[0];
        else if (cmd == 0x31) s->psw_lb = d[0];
        else if (cmd == 0x32) s->psw_ub = d[0];
        else if (cmd == 0x0C) assert(d[0] == 0);
        else if (cmd == 0x00) {
            assert(n >= 4);
            s->addr = get32(d);
            if (n > 4) {
                assert(s->conti == 0x31);
                assert(n == 8 || (s->incr & 1));
                for (size_t i = 4; i + 4 <= n; i += 4) reg_write(s, s->addr + (uint32_t)(i - 4), get32(d + i));
            }
        } else ++s->bad;
        return 0;
    }
    if (tx[0] == 0xF3) {
        assert(rx && len >= 3 && tx[2] == 0);
        memset(rx, 0x5a, 3);
        uint8_t *out = rx + 3;
        size_t n = len - 3;
        if (tx[1] == 0x08) {
            for (size_t i = 0; i < n; i += 4) {
                uint8_t w[4]; put32(w, reg_read(s, s->addr + (uint32_t)i));
                memcpy(out + i, w, n - i < 4 ? n - i : 4);
            }
        }
        else if (tx[1] == 0x13) out[0] = s->conti;
        else if (tx[1] == 0x0D) out[0] = s->incr;
        else if (tx[1] == 0x30) memcpy(out, s->event, n < HX_EVENT_LEN ? n : HX_EVENT_LEN);
        else memset(out, 0, n);
        return 0;
    }
    ++s->bad;
    return -1;
}
static void sim_reset(void *ctx, int high) { struct sim *s = ctx; if (!high) ++s->resets; s->rst = (uint8_t)high; }
static void sim_delay(void *ctx, unsigned us) { (void)ctx; (void)us; }

static void make_event(uint8_t *e, int x0, int y0, int x3, int y3) {
    memset(e, 0xff, 40);
    memset(e + 40, 0, HX_EVENT_LEN - 40);
    e[0] = (uint8_t)(x0 >> 8); e[1] = (uint8_t)x0; e[2] = (uint8_t)(y0 >> 8); e[3] = (uint8_t)y0;
    e[12] = (uint8_t)(x3 >> 8); e[13] = (uint8_t)x3; e[14] = (uint8_t)(y3 >> 8); e[15] = (uint8_t)y3;
    e[40] = 7; e[43] = 9; e[52] = 2;
    unsigned sum = 0;
    for (unsigned i = 0; i < HX_EVENT_LEN - 1; ++i) sum += e[i];
    e[55] = (uint8_t)(0x100 - ((sum - e[55]) & 0xff));
}

// Compute the 4-byte suffix that drives hx_crc_sw(buf, len) == 0 (CRC-32C self-checking trailer).
static void make_zero_crc32c_trailer(uint8_t *buf, size_t len) {
    assert(len >= 4 && (len % 4) == 0);
    put32(buf + len - 4, 0);
    uint32_t c = hx_crc_sw(buf, len - 4);
    // For bit-reflected CRC-32C feeding a 32-bit word equal to the current CRC state drives it to 0.
    put32(buf + len - 4, c);
    assert(hx_crc_sw(buf, len) == 0);
}

static size_t build_synthetic_fw(uint8_t *bin, size_t cap) {
    const size_t total = 0x1D000;
    assert(cap >= total);
    memset(bin, 0, total);
    // Descriptor header: bytes 0..7 zero, byte 14 == 0x87, byte 15 checksum so sum mod 256 == 0.
    bin[14] = 0x87;
    bin[15] = (uint8_t)(0x100 - 0x87);
    // Descriptor entry 1 (offset 16): TP_CONFIG_TABLE (0xA00) -> file offset 0x10400.
    put32(bin + 16, 0x00000A00u);
    put32(bin + 20, 0x00010400u);
    {
        unsigned sum = 0;
        for (unsigned j = 0; j < 15; ++j) sum += bin[16 + j];
        bin[31] = (uint8_t)(0x100 - (sum & 0xff));
    }
    // Entry 2 is all zeros (terminator).
    // Main code: 0x10000 bytes at file offset 0x400, SRAM 0x20000000.
    for (size_t i = 0; i < 0x10000 - 4; ++i) bin[0x400 + i] = (uint8_t)(0xA5 ^ (i * 31));
    make_zero_crc32c_trailer(bin + 0x400, 0x10000);
    // Config chunk: 0x4000 bytes at file offset 0x10500, SRAM 0x10004800..0x10008800 (covers handshake/reload regs).
    for (size_t i = 0; i < 0x4000; ++i) bin[0x10500 + i] = (uint8_t)(0x3C ^ i);
    // Alg overlay: 0x3000 bytes at file offset 0x1A000, SRAM 0x2000B780.
    for (size_t i = 0; i < 0x3000 - 4; ++i) bin[0x1A000 + i] = (uint8_t)(0x5A + i);
    make_zero_crc32c_trailer(bin + 0x1A000, 0x3000);
    // Partition table @ 0x10400: 3 parts (0=main, 1=config, 2=overlay marked 0x88 0x77).
    uint8_t *t = bin + 0x10400;
    put32(t + 0, 0x20000000u); put32(t + 4, 0x10000u); put32(t + 8, 0x400u);   t[12] = 3;
    put32(t + 16, 0x10004800u); put32(t + 20, 0x4000u); put32(t + 24, 0x10500u);
    put32(t + 32, 0x2000B780u); put32(t + 36, 0x3000u); put32(t + 40, 0x1A000u); t[46] = 0x88; t[47] = 0x77;
    return total;
}

int main(int argc, char **argv) {
    static uint8_t bin[HX_FW_MAX], cfg[HX_CFG_MAX];
    int synthetic = (argc < 2);
    size_t size = 0;
    if (synthetic) {
        size = build_synthetic_fw(bin, sizeof bin);
    } else {
        FILE *f = fopen(argv[1], "rb");
        if (!f) { perror(argv[1]); return 2; }
        size = fread(bin, 1, sizeof bin, f);
        fclose(f);
    }

    // Board helper tests (TB-J607F SM7225 values).
    CHECK(TB_SE_BASE == 0x00888000ULL && TB_QUP_WRAPPER_BASE == 0x008c0000ULL);
    CHECK(TB_GPIO_RESET == 21u && TB_GPIO_IRQ == 22u && TB_SPI_MODE == 3u && TB_SPI_MAX_HZ == 10000000u);
    CHECK(TBJ607F_TOUCH_CS == 0 || TBJ607F_TOUCH_CS == 1);
    CHECK(TB_WATCHDOG_MS == 2000u && TB_RESUME_DELAY_MS == 1200u);
    {
        int rx = 0, ry = 0;
        tb_apply_180_rotation(100, 250, HX_X_MAX, HX_Y_MAX, &rx, &ry);
        CHECK(rx == HX_X_MAX - 100 && ry == HX_Y_MAX - 250);
        tb_apply_180_rotation(-5, 9999, HX_X_MAX, HX_Y_MAX, &rx, &ry);
        CHECK(rx == HX_X_MAX && ry == 0);
        const uint64_t lv[] = {19200000ULL, 100000000ULL, 160000000ULL};
        struct tb_clock_choice ch = {0};
        CHECK(tb_choose_clock(lv, 3, 1, 10000000u, &ch) == 0 && ch.actual_hz == 10000000ULL);
    }

    struct hx_fw fw;
    CHECK(hx_fw_parse(&fw, bin, size, cfg, sizeof cfg) == HX_OK);
    // Reject truncated/corrupt firmware.
    CHECK(hx_fw_parse(&fw, bin, 0x100, cfg, sizeof cfg) == HX_ERR_FW);
    CHECK(hx_fw_parse(&fw, bin, size, cfg, sizeof cfg) == HX_OK);
    if (synthetic) {
        CHECK(fw.count == 3 && fw.overlay == 2 && fw.cfg_base == 0x10004800u && fw.cfg_size == 0x4000u);
        CHECK(hx_crc_sw(bin + 0x400, 0x10000) == 0);
        CHECK(hx_crc_sw(bin + 0x1A000, 0x3000) == 0);
    }

    static struct sim s;
    memset(&s, 0, sizeof s);
    s.state = 0x04; s.rst = 1;
    struct hx_bus bus = {&s, sim_xfer, sim_reset, sim_delay, sim_delay};
    static uint8_t tx[HX_XFER_MAX], rx[HX_XFER_MAX];
    struct hx_chip c;
    memset(&c, 0, sizeof c);
    c.bus = &bus; c.tx = tx; c.rx = rx;

    CHECK(hx_identify(&c) == HX_OK);
    CHECK(c.id[3] == 0x83 && c.id[2] == 0x10 && c.id[1] == 0x2E);
    CHECK((c.state & 0xff) == HX_STATE_SAFE);

    int r = hx_download(&c, &fw, cfg);
    CHECK(r == HX_OK);
    CHECK(c.stage == 22 && c.crc_main == 0 && c.crc_cfg == fw.cfg_crc && c.crc_ovl == 0);
    CHECK(c.done == 0x000072C0u && (c.reload & 0xffff) == 0x01EC && (c.state & 0xff) == HX_STATE_RUNNING);
    // Watchdog check: healthy running state passes, corrupted state fails.
    uint32_t wd_state = 0;
    CHECK(hx_watchdog_check(&c, &wd_state) == HX_OK && (wd_state & 0xff) == HX_STATE_RUNNING);
    s.state = 0x00;
    CHECK(hx_watchdog_check(&c, &wd_state) == HX_ERR_START);
    s.state = HX_STATE_RUNNING;
    // Overlay replaced the expected slice of code SRAM.
    CHECK(memcmp(s.code + (fw.part[fw.overlay].sram - 0x20000000u), bin + fw.part[fw.overlay].offset, fw.part[fw.overlay].size) == 0);
    CHECK(s.bad == 0);

    // Event stack parsing tests.
    uint8_t frame[HX_EVENT_LEN];
    struct hx_point pts[HX_MAX_PT];
    make_event(s.event, 1138, 1186, 10, 1999);
    CHECK(hx_read_event(&c, frame) == HX_OK);
    CHECK(hx_parse_event(frame, pts, HX_MAX_PT) == 2);
    CHECK(pts[0].slot == 0 && pts[0].x == 1138 && pts[0].y == 1186 && pts[0].w == 7);
    CHECK(pts[1].slot == 3 && pts[1].x == 10 && pts[1].y == 1999 && pts[1].w == 9);
    frame[5] ^= 1;
    CHECK(hx_parse_event(frame, pts, HX_MAX_PT) == HX_ERR_FRAME);
    memset(frame, 0, sizeof frame);
    CHECK(hx_parse_event(frame, pts, HX_MAX_PT) == HX_ERR_FRAME);
    memset(frame, 0xff, 52); memset(frame + 52, 0, 16); frame[52] = 0xFF;
    { unsigned sum = 0; for (unsigned i = 0; i < HX_EVENT_LEN; ++i) sum += frame[i]; frame[55] = (uint8_t)(0x100 - (sum & 0xff)); }
    CHECK(hx_parse_event(frame, pts, HX_MAX_PT) == 0);

    printf("%s (%s FW, CS=%d): %u transfers, %u resets, %d failures\n",
           failures ? "FAIL" : "PASS", synthetic ? "synthetic" : "file", TBJ607F_TOUCH_CS, s.transfers, s.resets, failures);
    return failures != 0;
}
