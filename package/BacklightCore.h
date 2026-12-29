// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure register-level core for SGMICRO SGM37603/SGM37604 I2C WLED backlight ("sgm-bl") on Lenovo TB-J607F.
// Source: tbj607f-fedora/tbj607f-mainline/kernel/drivers/video/backlight/sgm_bl.c & docs/TBJ607F-HW-SPEC.md §4.1.
// Bus: QUPv3_1 SE7 (i2c7 @ 0x00984000, size 0x4000, GIC_SPI 354, 400 kHz, pins gpio27/28 qup11), 7-bit addr 0x36.
// hwen-gpio (TLMM 49) is left untouched (bootloader holds it high).
#ifndef TBJ607F_BACKLIGHT_CORE_H
#define TBJ607F_BACKLIGHT_CORE_H
#include <stdint.h>

#define SGM_I2C_BUS_BASE    0x00984000ULL
#define SGM_I2C_BUS_SIZE    0x4000u
#define SGM_I2C_GIC_SPI     354u
#define SGM_I2C_FREQ_HZ     400000u
#define SGM_I2C_ADDR        0x36u

#define SGM_REG_CTRL        0x11u
#define SGM_REG_BRT_HIGH    0x19u
#define SGM_REG_BRT_LOW     0x1au
#define SGM_CTRL_INIT_VAL   0x40u            // LED mode / dimming mode init
#define SGM_MAX_BRIGHTNESS  4096             // 12-bit linear (4096 clamped to 4095)
#define SGM_MAX_CODE        4095u

struct sgm_bus {
    void *ctx;
    int (*write_reg)(void *ctx, uint8_t addr, uint8_t reg, uint8_t val);
    int (*read_reg)(void *ctx, uint8_t addr, uint8_t reg, uint8_t *val);
};

// Clamp logical brightness [0..4096] to 12-bit hardware code [0..4095] matching sgm_bl.c.
static inline uint16_t sgm_clamp_code(int brightness) {
    if (brightness <= 0) return 0u;
    if (brightness >= SGM_MAX_BRIGHTNESS) return (uint16_t)SGM_MAX_CODE;
    return (uint16_t)brightness;
}

static inline void sgm_encode_brightness(int brightness, uint8_t *reg_high, uint8_t *reg_low) {
    uint16_t code = sgm_clamp_code(brightness);
    *reg_high = (uint8_t)((code >> 4) & 0xffu);
    *reg_low = (uint8_t)(code & 0x0fu);
}

static inline uint16_t sgm_decode_brightness(uint8_t reg_high, uint8_t reg_low) {
    return (uint16_t)(((uint16_t)reg_high << 4) | (reg_low & 0x0fu));
}

static inline int sgm_init(const struct sgm_bus *bus) {
    if (!bus || !bus->write_reg) return -22;
    return bus->write_reg(bus->ctx, SGM_I2C_ADDR, SGM_REG_CTRL, SGM_CTRL_INIT_VAL);
}

static inline int sgm_set_brightness(const struct sgm_bus *bus, int brightness) {
    if (!bus || !bus->write_reg) return -22;
    uint8_t hi = 0, lo = 0;
    sgm_encode_brightness(brightness, &hi, &lo);
    int rc = bus->write_reg(bus->ctx, SGM_I2C_ADDR, SGM_REG_BRT_HIGH, hi);
    return rc ? rc : bus->write_reg(bus->ctx, SGM_I2C_ADDR, SGM_REG_BRT_LOW, lo);
}

static inline int sgm_get_brightness(const struct sgm_bus *bus, uint16_t *out_code) {
    if (!bus || !bus->read_reg || !out_code) return -22;
    uint8_t hi = 0, lo = 0;
    int rc = bus->read_reg(bus->ctx, SGM_I2C_ADDR, SGM_REG_BRT_HIGH, &hi);
    if (rc) return rc;
    rc = bus->read_reg(bus->ctx, SGM_I2C_ADDR, SGM_REG_BRT_LOW, &lo);
    if (rc) return rc;
    *out_code = sgm_decode_brightness(hi, lo);
    return 0;
}
#endif
