// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host side of the Himax HX83102E touch controller (TDDI, zero flash: host loads firmware into SRAM after every reset/resume)
// over SPI. Ported from UniXNU-tb128fu/package/HimaxProtocol.h for Lenovo TB-J607F (SM7225, 1200x2000, spi2@888000).
// Pure C over the callbacks below; TouchProbe.cpp owns the hardware. No proprietary firmware is embedded here.
#ifndef HIMAX_PROTOCOL_H
#define HIMAX_PROTOCOL_H
#include <stdint.h>
#include <stddef.h>

#define HX_CHUNK          4096                 // bytes per AHB write
#define HX_XFER_MAX       (HX_CHUNK + 8)       // F2 00 a0..a3 + chunk, F3 cmd 00 + read
#define HX_EVENT_LEN      68                   // 10 x (X, Y) + 10 widths + 2 + point count + 3 + 12 stylus
#define HX_MAX_PT         10
#define HX_X_MAX          1199                 // 1200 x 2000 panel
#define HX_Y_MAX          1999
#define HX_PARTS_MAX      16
#define HX_CFG_MAX        0x8000               // DSRAM_SIZE
#define HX_FW_MAX         0x40000              // docs/TBJ607F-HW-SPEC.md §4.2
#define HX_STATE_RUNNING  0x05u
#define HX_STATE_SAFE     0x0Cu

enum {
    HX_OK = 0, HX_ERR_BUS = -5, HX_ERR_PARAM = -22, HX_ERR_SAFE = -60, HX_ERR_CHIP = -61, HX_ERR_FW = -62, HX_ERR_CRC = -63,
    HX_ERR_HANDSHAKE = -64, HX_ERR_START = -65, HX_ERR_OVERLAY = -66, HX_ERR_RELOAD = -67, HX_ERR_FRAME = -68,
};

struct hx_bus {
    void *ctx;
    int (*xfer)(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len);
    void (*reset)(void *ctx, int high);        // TP_RST (TB-J607F TLMM gpio21, ACTIVE_LOW) level
    void (*delay_us)(void *ctx, unsigned us);
    void (*sleep_ms)(void *ctx, unsigned ms);
};

struct hx_part { uint32_t sram, size, offset; int overlay; };
struct hx_fw {
    const uint8_t *bin;
    size_t size;
    uint32_t table;
    unsigned count, overlay;
    struct hx_part part[HX_PARTS_MAX];
    uint32_t cfg_base, cfg_size, cfg_crc;
};

struct hx_chip {
    struct hx_bus *bus;
    uint8_t *tx, *rx;                          // HX_XFER_MAX bytes each
    uint8_t id[4];                             // 0x900000D0: [3] [2] [1] = 83 10 2E
    uint32_t state;                            // 0x900000A8 central state (04 idle, 05 running, 0C safe)
    unsigned safe_tries, stage;
    int rc;
    uint32_t crc_main, crc_cfg, crc_ovl, handshake, reload, done, fw_ver, panel_info;
};

uint32_t hx_crc_sw(const uint8_t *p, size_t len);
int hx_fw_parse(struct hx_fw *fw, const uint8_t *bin, size_t size, uint8_t *cfg, size_t cfg_cap);

int hx_bus_read(struct hx_chip *c, uint8_t cmd, uint8_t *buf, size_t len);
int hx_bus_write(struct hx_chip *c, uint8_t cmd, const uint8_t *data, size_t len);
int hx_reg_read(struct hx_chip *c, uint32_t addr, uint8_t *buf, size_t len);
int hx_reg_write(struct hx_chip *c, uint32_t addr, const uint8_t *data, size_t len);
int hx_reg_read32(struct hx_chip *c, uint32_t addr, uint32_t *value);
int hx_reg_write32(struct hx_chip *c, uint32_t addr, uint32_t value);

int hx_identify(struct hx_chip *c);
int hx_download(struct hx_chip *c, const struct hx_fw *fw, const uint8_t *cfg);
// Check central state register 0x900000A8 == HX_STATE_RUNNING (used by patch 0033 2s ESD watchdog).
int hx_watchdog_check(struct hx_chip *c, uint32_t *state_out);

struct hx_point { int slot, x, y, w; };
int hx_read_event(struct hx_chip *c, uint8_t *frame);
int hx_parse_event(const uint8_t *frame, struct hx_point *pts, unsigned max);
#endif
