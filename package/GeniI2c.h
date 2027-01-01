// SPDX-License-Identifier: BSD-2-Clause-Patent
// Polling-FIFO QUPv3_1 GENI I2C transport for Lenovo TB-J607F (SM7225 / lagoon).
// Unlocks both:
//   - TBJ_I2C_BUS_BACKLIGHT (i2c7,  SE1 @ 0x00984000, 400 kHz, gpio27/28 qup11, clk s1)
//   - TBJ_I2C_BUS_BATTERY   (i2c10, SE4 @ 0x00990000, 100 kHz, gpio4/5  qup14, clk s4)
// No DMA / SMMU required; bounded polling timeouts on every register wait.
#ifndef TBJ607F_GENI_I2C_H
#define TBJ607F_GENI_I2C_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum tbj_i2c_bus_id {
    TBJ_I2C_BUS_BACKLIGHT = 0, // QUPv3_1 SE1 (i2c7  @ 0x00984000, 400 kHz, sgm-bl @ 0x36)
    TBJ_I2C_BUS_BATTERY   = 1, // QUPv3_1 SE4 (i2c10 @ 0x00990000, 100 kHz, bq27541 @ 0x55)
    TBJ_I2C_BUS_COUNT     = 2
};

// Initialize clocks/TLMM/GENI FIFO packing for the selected bus (idempotent).
// Returns 0 on success, negative errno on failure.
int tbj_geni_i2c_init(enum tbj_i2c_bus_id bus);

// Write `len` raw bytes (1..16) to 7-bit `addr`.
int tbj_geni_i2c_write_bytes(enum tbj_i2c_bus_id bus, uint8_t addr, const uint8_t *buf, size_t len);

// Convenience: write 1-byte register address + 1-byte value.
int tbj_geni_i2c_write_reg(enum tbj_i2c_bus_id bus, uint8_t addr, uint8_t reg, uint8_t val);

// Repeated-start transaction: write 1-byte `reg`, then read `len` bytes (1..16) from 7-bit `addr`.
int tbj_geni_i2c_read_reg(enum tbj_i2c_bus_id bus, uint8_t addr, uint8_t reg, uint8_t *out, size_t len);

// Convenience: read 16-bit little-endian register (used by TI bq27541).
int tbj_geni_i2c_read_u16_le(enum tbj_i2c_bus_id bus, uint8_t addr, uint8_t reg, uint16_t *out);

#ifdef __cplusplus
}
#endif

#endif
