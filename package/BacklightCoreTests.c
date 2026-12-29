// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure register-level host tests for BacklightCore.h (SGM37603/SGM37604 sgm-bl @ i2c7 0x984000, addr 0x36).
// Compile:
//   cc -std=c11 -Wall -Wextra -Werror -I device/package device/package/BacklightCoreTests.c -o /tmp/bl_tests && /tmp/bl_tests
#include "BacklightCore.h"
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

struct mock_sgm {
    uint8_t regs[0x20];
    unsigned writes, reads, bad_addr;
    int inject_err;
};

static int mock_write(void *ctx, uint8_t addr, uint8_t reg, uint8_t val) {
    struct mock_sgm *m = ctx;
    if (m->inject_err) return m->inject_err;
    if (addr != SGM_I2C_ADDR || reg >= 0x20) { ++m->bad_addr; return -5; }
    m->regs[reg] = val;
    ++m->writes;
    return 0;
}

static int mock_read(void *ctx, uint8_t addr, uint8_t reg, uint8_t *val) {
    struct mock_sgm *m = ctx;
    if (m->inject_err) return m->inject_err;
    if (addr != SGM_I2C_ADDR || reg >= 0x20) { ++m->bad_addr; return -5; }
    *val = m->regs[reg];
    ++m->reads;
    return 0;
}

int main(void) {
    struct mock_sgm m;
    memset(&m, 0, sizeof m);
    struct sgm_bus bus = {&m, mock_write, mock_read};

    // Constants match docs/TBJ607F-HW-SPEC.md §4.1.
    CHECK(SGM_I2C_BUS_BASE == 0x00984000ULL && SGM_I2C_ADDR == 0x36u && SGM_I2C_FREQ_HZ == 400000u);
    CHECK(SGM_REG_CTRL == 0x11u && SGM_CTRL_INIT_VAL == 0x40u);
    CHECK(SGM_REG_BRT_HIGH == 0x19u && SGM_REG_BRT_LOW == 0x1au && SGM_MAX_BRIGHTNESS == 4096);

    // Init writes 0x11 = 0x40.
    CHECK(sgm_init(&bus) == 0);
    CHECK(m.regs[SGM_REG_CTRL] == 0x40u);

    // Zero, mid, max (4095), and max_brightness (4096 -> clamped 4095).
    const struct { int in; uint16_t want; uint8_t hi, lo; } cases[] = {
        {-100, 0,    0x00, 0x00},
        {0,    0,    0x00, 0x00},
        {1,    1,    0x00, 0x01},
        {16,   16,   0x01, 0x00},
        {2048, 2048, 0x80, 0x00},
        {4095, 4095, 0xff, 0x0f},
        {4096, 4095, 0xff, 0x0f},
        {9999, 4095, 0xff, 0x0f},
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        CHECK(sgm_set_brightness(&bus, cases[i].in) == 0);
        CHECK(m.regs[SGM_REG_BRT_HIGH] == cases[i].hi);
        CHECK(m.regs[SGM_REG_BRT_LOW] == cases[i].lo);
        uint16_t got = 0xffffu;
        CHECK(sgm_get_brightness(&bus, &got) == 0 && got == cases[i].want);
    }

    // Error propagation & NULL guards.
    CHECK(sgm_init(NULL) == -22);
    CHECK(sgm_set_brightness(NULL, 100) == -22);
    CHECK(sgm_get_brightness(&bus, NULL) == -22);
    m.inject_err = -5;
    CHECK(sgm_init(&bus) == -5);
    CHECK(sgm_set_brightness(&bus, 512) == -5);
    uint16_t tmp = 0;
    CHECK(sgm_get_brightness(&bus, &tmp) == -5);
    CHECK(m.bad_addr == 0);

    printf("%s: %u writes, %u reads, %d failures\n", failures ? "FAIL" : "PASS", m.writes, m.reads, failures);
    return failures != 0;
}
